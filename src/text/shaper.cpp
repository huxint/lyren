#include "text/shaper.hpp"

#include <algorithm>
#include <array>

#include "core/utf8.hpp"

namespace lyren::text {

    Shaper::Shaper(Fonts &fonts)
    : fonts_(fonts),
      buf_(hb_buffer_create()) {}
    Shaper::~Shaper() {
        hb_buffer_destroy(buf_);
    }

    // Characters that should stay in the surrounding run whatever font covers them: spaces, joiners, variation
    // selectors, combining marks, the keycap and emoji tags.
    static bool joins_run(char32_t cp) {
        return cp == ' ' || cp == '\t' || cp == 0x200d || cp == 0x20e3 || (cp >= 0xfe00 && cp <= 0xfe0f) || (cp >= 0x300 && cp <= 0x36f) || (cp >= 0xe0020 && cp <= 0xe007f);
    }

    const Shaped &Shaper::shape(std::string_view text, uint8_t features, uint16_t override_face) {
        const uint32_t variant = static_cast<uint32_t>(features) | (override_face == no_face ? 0u : (static_cast<uint32_t>(override_face) + 1u) << 8);
        const CacheKey::View key{text, variant};
        const uint32_t cur_frame = std::max<uint32_t>(frame_[surface_], 1);
        if (auto it = cache_.find(key); it != cache_.end()) {
            it->second.used[surface_] = cur_frame;
            return it->second.shaped;
        }
        auto &entry = cache_.emplace(CacheKey(key), Entry{}).first->second;
        entry.used[surface_] = cur_frame;
        Shaped &out = entry.shaped;

        constexpr hb_feature_t tnum{HB_TAG('t', 'n', 'u', 'm'), 1, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END};

        // Split into runs by the face that covers each character, then shape each run with its face.
        hb_font_t *override_hb = override_face == no_face ? nullptr : fonts_.face(override_face).hb;
        float pen = 0;
        size_t i = 0;
        while (i < text.size()) {
            size_t start = i, j = i;
            uint16_t face = 0;
            bool chosen = false;
            while (j < text.size()) {
                size_t k = j;
                char32_t cp = utf8::decode(text, k);
                if (!joins_run(cp)) {
                    // Shown as an emoji: anything from the emoji blocks of plane 1, or a character followed by VS16.
                    size_t after = k;
                    bool emoji = (cp >= 0x1f000 && cp < 0x20000) || (after < text.size() && utf8::decode(text, after) == 0xfe0f);
                    hb_codepoint_t gid = 0;
                    const uint16_t f = !emoji && override_hb && hb_font_get_nominal_glyph(override_hb, cp, &gid) ? override_face : fonts_.face_for(cp, features, emoji);
                    if (chosen && f != face) {
                        break;
                    }
                    face = f, chosen = true;
                }
                j = k;
            }
            if (!chosen) {
                face = override_face != no_face ? override_face : fonts_.face_for(' ', features, false);
            }
            Face &fc = fonts_.face(face);
            hb_buffer_clear_contents(buf_);
            hb_buffer_add_utf8(buf_, text.data(), static_cast<int>(text.size()), static_cast<unsigned>(start), static_cast<int>(j - start));
            hb_buffer_guess_segment_properties(buf_);
            hb_shape(fc.hb, buf_, &tnum, (features & tabular_nums) != 0);
            unsigned n;
            hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf_, &n);
            hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf_, &n);
            out.glyphs.reserve(out.glyphs.size() + n);
            for (unsigned g = 0; g < n; ++g) {
                out.glyphs.push_back({pen + pos[g].x_offset / fc.upem, pos[g].y_offset / fc.upem, info[g].cluster, static_cast<uint16_t>(info[g].codepoint), face});
                pen += pos[g].x_advance / fc.upem;
            }
            i = j;
        }
        out.width = pen;
        glyphs_ += out.glyphs.size();
        return out;
    }

    void Shaper::begin_frame(Surface surface) {
        surface_ = static_cast<size_t>(surface);
        if (glyphs_ >= next_sweep_) {
            // Keep only what each surface shaped on its most recent completed frame; evict all older strings.
            std::erase_if(cache_, [this](auto &kv) {
                for (size_t s = 0; s < frame_.size(); ++s) {
                    if (frame_[s] != 0 && kv.second.used[s] == frame_[s]) {
                        return false;
                    }
                }
                glyphs_ -= kv.second.shaped.glyphs.size();
                return true;
            });
            next_sweep_ = std::max(glyph_budget, glyphs_ + glyph_budget / 4);
        }
        if (++frame_[surface_] == 0) {
            frame_[surface_] = 1;
            for (auto &[_, entry] : cache_) {
                entry.used[surface_] = 0;
            }
        }
    }

    void Shaper::release_surface(Surface surface) {
        const auto index = static_cast<size_t>(surface);
        frame_[index] = 0;
        for (auto it = cache_.begin(); it != cache_.end();) {
            it->second.used[index] = 0;
            if (std::ranges::any_of(it->second.used, [](uint32_t g) {
                    return g != 0;
                })) {
                ++it;
            } else {
                glyphs_ -= it->second.shaped.glyphs.size();
                it = cache_.erase(it);
            }
        }
        next_sweep_ = glyph_budget;
    }

} // namespace lyren::text
