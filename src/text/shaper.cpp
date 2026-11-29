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

    const Shaped &Shaper::shape(std::string_view text, uint8_t features) {
        const CacheKey::View key{text, features};
        if (auto it = cache_.find(key); it != cache_.end()) {
            it->second.used[surface_] = generation_;
            return it->second.shaped;
        }
        auto &entry = cache_.emplace(CacheKey(key), Entry{}).first->second;
        entry.used[surface_] = generation_;
        Shaped &out = entry.shaped;

        std::array<hb_feature_t, 1> feats;
        unsigned nfeats = 0;
        if (features & tabular_nums) {
            hb_feature_from_string("tnum", -1, &feats[nfeats++]);
        }

        // Split into runs by the face that covers each character, then shape each run with its face.
        const int weight = features & semibold ? 2 : features & medium ? 1 : 0;
        const bool want_mono = (features & mono) != 0;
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
                    uint16_t f = fonts_.face_for(cp, emoji, weight, want_mono);
                    if (chosen && f != face) {
                        break;
                    }
                    face = f, chosen = true;
                }
                j = k;
            }
            Face &fc = fonts_.face(face);
            hb_buffer_clear_contents(buf_);
            hb_buffer_add_utf8(buf_, text.data(), static_cast<int>(text.size()), static_cast<unsigned>(start), static_cast<int>(j - start));
            hb_buffer_guess_segment_properties(buf_);
            hb_shape(fc.hb, buf_, feats.data(), nfeats);
            unsigned n;
            hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf_, &n);
            hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf_, &n);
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
        if (glyphs_ < next_sweep_) {
            return;
        }
        // Age on cache growth. Redrawing the same lyrics never ages the resting window's text.
        std::erase_if(cache_, [this](auto &kv) {
            if (std::ranges::contains(kv.second.used, generation_)) {
                return false;
            }
            glyphs_ -= kv.second.shaped.glyphs.size();
            return true;
        });
        ++generation_;
        next_sweep_ = std::max(glyph_budget, glyphs_ + glyph_budget / 4);
    }

    void Shaper::release_surface(Surface surface) {
        const auto index = static_cast<size_t>(surface);
        for (auto it = cache_.begin(); it != cache_.end();) {
            it->second.used[index] = 0;
            if (it->second.used[1 - index]) {
                ++it;
            } else {
                glyphs_ -= it->second.shaped.glyphs.size();
                it = cache_.erase(it);
            }
        }
        next_sweep_ = glyph_budget;
    }

} // namespace lyren::text
