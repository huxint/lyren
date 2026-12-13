#include "text/fonts.hpp"

#include <fcntl.h>
#include <fontconfig/fontconfig.h>
#include <malloc.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <ranges>
#include <string_view>

#include "core/log.hpp"
#include "core/string_map.hpp"

namespace lyren::text {

    namespace {
        constexpr std::string_view default_mono = "SF Mono,IBM Plex Mono,Roboto Mono,Noto Sans Mono,JetBrains Mono,Adwaita Mono,monospace";

        bool is_generic(std::string_view fam) {
            constexpr std::array<std::string_view, 6> names{"sans-serif", "serif", "monospace", "system-ui", "sans", "ui-sans-serif"};
            const std::string_view t = lyren::trim(fam);
            return t.empty() || std::ranges::any_of(names, [&](std::string_view n) {
                       return t.size() == n.size() && contains_ci(t, n);
                   });
        }

        bool is_numeric_glyph(char32_t cp) {
            return (cp >= U'0' && cp <= U'9') || cp == U':' || cp == U'.' || cp == U'%' || cp == U'+' || cp == U'-' || cp == U'/' || cp == 0x2013;
        }

        bool is_cjk_glyph(char32_t cp) {
            return (cp >= 0x2e80 && cp <= 0x2fdf) || (cp >= 0x3000 && cp <= 0x30ff) || (cp >= 0x3400 && cp <= 0x4dbf) || (cp >= 0x4e00 && cp <= 0x9fff) ||
                   (cp >= 0xf900 && cp <= 0xfaff) || (cp >= 0xfe30 && cp <= 0xfe4f) || (cp >= 0xff00 && cp <= 0xffef) || (cp >= 0x20000 && cp <= 0x2fa1f);
        }

        bool looks_serif(std::string_view fam) {
            if (contains_ci(fam, "sans")) {
                return false;
            }
            constexpr std::array<std::string_view, 13> hints{"serif", "song", "ming", "kai", "garamond", "georgia", "times", "palatino", "baskerville", "wenkai", "宋", "楷", "明"};
            return std::ranges::any_of(hints, [&](std::string_view h) {
                return contains_ci(fam, h);
            });
        }

        using Pattern = std::unique_ptr<FcPattern, decltype([](FcPattern *p) {
                                            FcPatternDestroy(p);
                                        })>;

        // Builds a Fontconfig pattern directly so '-' or ':' in family names cannot be misparsed by FcNameParse.
        Pattern make_pattern(FcConfig *cfg, std::string_view families, const char *lang, int weight, bool color = false) {
            Pattern pat{FcPatternCreate()};
            bool added = false;
            for (auto part : std::views::split(families, ',')) {
                if (const auto name = lyren::trimmed({part.begin(), part.end()}); !name.empty()) {
                    FcPatternAddString(pat.get(), FC_FAMILY, reinterpret_cast<const FcChar8 *>(name.c_str()));
                    added = true;
                }
            }
            if (!added) {
                FcPatternAddString(pat.get(), FC_FAMILY, reinterpret_cast<const FcChar8 *>("sans-serif"));
            }
            if (lang) {
                FcPatternAddString(pat.get(), FC_LANG, reinterpret_cast<const FcChar8 *>(lang));
            }
            if (weight > 0) {
                FcPatternAddInteger(pat.get(), FC_WEIGHT, weight);
            }
            if (color) {
                FcPatternAddBool(pat.get(), FC_COLOR, FcTrue);
            }
            FcConfigSubstitute(cfg, pat.get(), FcMatchPattern);
            FcDefaultSubstitute(pat.get());
            return pat;
        }

        // Single Fontconfig match path shared between live previews and applied role fonts.
        Pattern match_font(FcConfig *cfg, std::string_view families, const char *lang, int weight, bool color = false) {
            const auto pat = make_pattern(cfg, families, lang, weight, color);
            FcResult res;
            return Pattern{FcFontMatch(cfg, pat.get(), &res)};
        }

        // Serializes FcInitLoadConfigAndFonts()/FcFini() across background font enumeration and main-thread reloads.
        std::mutex fc_mutex;
    } // namespace

    bool Coverage::has(char32_t cp) const {
        auto it = std::ranges::lower_bound(pages, static_cast<uint32_t>(cp >> 8));
        if (it == pages.end() || *it != cp >> 8) {
            return false;
        }
        return bits[static_cast<size_t>(it - pages.begin())][(cp & 0xff) >> 5] & (1u << (cp & 31));
    }

    static Coverage copy_coverage(FcCharSet *cs) {
        Coverage c;
        std::array<FcChar32, FC_CHARSET_MAP_SIZE> map;
        FcChar32 next;
        for (FcChar32 base = FcCharSetFirstPage(cs, map.data(), &next); base != FC_CHARSET_DONE; base = FcCharSetNextPage(cs, map.data(), &next)) {
            c.pages.push_back(base >> 8);
            c.bits.push_back(map);
        }
        return c;
    }

    std::vector<FontInfo> list_system_fonts() {
        std::vector<FontInfo> out;
        {
            std::lock_guard lock(fc_mutex);
            FcConfig *cfg = FcInitLoadConfigAndFonts();
            if (!cfg) {
                return out;
            }
            FcPattern *pat = FcPatternCreate();
            FcObjectSet *os = FcObjectSetBuild(FC_FAMILY, FC_FILE, FC_INDEX, FC_WEIGHT, FC_SLANT, FC_WIDTH, FC_COLOR, FC_SYMBOL, FC_SPACING, FC_LANG, FC_CHARSET, nullptr);
            FcFontSet *set = FcFontList(cfg, pat, os);

            struct Candidate {
                FontInfo info;
                int score = INT32_MAX;
            };
            StringHashMap<Candidate> by_family;
            for (int i = 0; set && i < set->nfont; ++i) {
                FcPattern *font = set->fonts[i];
                FcBool color = FcFalse, symbol = FcFalse;
                FcPatternGetBool(font, FC_COLOR, 0, &color);
                FcPatternGetBool(font, FC_SYMBOL, 0, &symbol);
                FcChar8 *fam = nullptr;
                FcChar8 *file = nullptr;
                FcCharSet *cs = nullptr;
                if (color || symbol || FcPatternGetString(font, FC_FAMILY, 0, &fam) != FcResultMatch || !fam || !*fam ||
                    FcPatternGetString(font, FC_FILE, 0, &file) != FcResultMatch || !file || !*file || FcPatternGetCharSet(font, FC_CHARSET, 0, &cs) != FcResultMatch || !cs) {
                    continue;
                }
                const bool has_latin = FcCharSetHasChar(cs, 'A') && FcCharSetHasChar(cs, 'a') && FcCharSetHasChar(cs, '0') && FcCharSetHasChar(cs, '9');
                FcLangSet *ls = nullptr;
                const bool has_cjk =
                    (FcCharSetHasChar(cs, 0x4e2d) && FcCharSetHasChar(cs, 0x7684) && FcCharSetHasChar(cs, 0x97f3)) ||
                    (FcPatternGetLangSet(font, FC_LANG, 0, &ls) == FcResultMatch && ls && FcLangSetHasLang(ls, reinterpret_cast<const FcChar8 *>("zh-cn")) != FcLangDifferentLang);
                if (!has_latin && !has_cjk) {
                    continue;
                }
                int spacing = FC_PROPORTIONAL, weight = FC_WEIGHT_REGULAR, slant = FC_SLANT_ROMAN, width = FC_WIDTH_NORMAL, index = 0;
                FcPatternGetInteger(font, FC_SPACING, 0, &spacing);
                FcPatternGetInteger(font, FC_WEIGHT, 0, &weight);
                FcPatternGetInteger(font, FC_SLANT, 0, &slant);
                FcPatternGetInteger(font, FC_WIDTH, 0, &width);
                FcPatternGetInteger(font, FC_INDEX, 0, &index);
                const int score = (slant == FC_SLANT_ROMAN ? 0 : 1000) + std::abs(weight - FC_WEIGHT_REGULAR) * 2 + std::abs(width - FC_WIDTH_NORMAL);

                const std::string_view fam_view(reinterpret_cast<const char *>(fam));
                auto it = by_family.find(fam_view);
                if (it == by_family.end()) {
                    it = by_family.emplace(std::string(fam_view), Candidate{}).first;
                    it->second.info.family = it->first;
                    it->second.info.serif = looks_serif(fam_view);
                }
                auto &cand = it->second;
                cand.info.cjk |= has_cjk;
                cand.info.mono |= spacing >= FC_MONO || contains_ci(fam_view, "mono");
                if (score < cand.score) {
                    cand.score = score;
                    cand.info.path.assign(reinterpret_cast<const char *>(file));
                    cand.info.index = index;
                }
            }

            if (set) {
                FcFontSetDestroy(set);
            }
            FcObjectSetDestroy(os);
            FcPatternDestroy(pat);

            out.reserve(by_family.size());
            for (auto &[_, cand] : by_family) {
                if (!cand.info.path.empty()) {
                    out.push_back(std::move(cand.info));
                }
            }
            FcConfigDestroy(cfg);
            FcFini();
            malloc_trim(0);
        }

        std::ranges::sort(out, [](const FontInfo &a, const FontInfo &b) {
            return std::ranges::lexicographical_compare(a.family, b.family, {}, ascii_fold, ascii_fold);
        });
        return out;
    }

    Fonts::Fonts(const FontSpec &spec) {
        FT_Init_FreeType(&ft_);
        {
            std::lock_guard lock(fc_mutex);
            FcConfig *cfg = FcInitLoadConfigAndFonts();
            const auto latin_fam = lyren::trim(spec.latin), cjk_fam = lyren::trim(spec.cjk), numeric_fam = lyren::trim(spec.numeric), lyrics_fam = lyren::trim(spec.lyrics);

            StringHashMap<int> face_by_key;
            std::string key_buf;
            auto intern = [&](FcPattern *p, bool want_color = false) -> int {
                FcChar8 *file = nullptr;
                FcBool color = FcFalse;
                int index = 0;
                FcPatternGetBool(p, FC_COLOR, 0, &color);
                if (static_cast<bool>(color) != want_color || FcPatternGetString(p, FC_FILE, 0, &file) != FcResultMatch || !file) {
                    return -1;
                }
                FcPatternGetInteger(p, FC_INDEX, 0, &index);
                const std::string_view path(reinterpret_cast<const char *>(file));
                key_buf.clear();
                key_buf.append(path);
                key_buf.push_back('\0');
                key_buf.append(std::to_string(index));
                if (auto it = face_by_key.find(key_buf); it != face_by_key.end()) {
                    return it->second;
                }
                FcCharSet *cs = nullptr;
                FcPatternGetCharSet(p, FC_CHARSET, 0, &cs);
                const int idx = static_cast<int>(faces_.size());
                faces_.push_back({.path = std::string(path), .index = index, .coverage = cs ? copy_coverage(cs) : Coverage{}, .color = want_color});
                face_by_key.emplace(key_buf, idx);
                return idx;
            };

            auto match_one = [&](std::string_view fam, const char *lang, int wt, bool color = false) {
                const auto m = match_font(cfg, fam, lang, wt, color);
                return m ? intern(m.get(), color) : -1;
            };

            auto append_sort = [&](std::vector<uint16_t> &chain, std::string_view fam, const char *lang, int wt) {
                const auto pat = make_pattern(cfg, fam, lang, wt);
                FcResult res;
                if (FcFontSet *set = FcFontSort(cfg, pat.get(), FcTrue, nullptr, &res)) {
                    for (int i = 0; i < set->nfont && chain.size() < 256; ++i) {
                        if (int at = intern(set->fonts[i]); at >= 0 && !std::ranges::contains(chain, static_cast<uint16_t>(at))) {
                            chain.push_back(static_cast<uint16_t>(at));
                        }
                    }
                    FcFontSetDestroy(set);
                }
            };

            constexpr std::array<int, weights> wanted{0, FC_WEIGHT_MEDIUM, FC_WEIGHT_DEMIBOLD};
            for (size_t w = 0; w < chains_.size(); ++w) {
                const int wt = wanted[w];
                latin_[w] = match_one(latin_fam, is_generic(latin_fam) ? "en" : nullptr, wt);
                cjk_[w] = match_one(cjk_fam, is_generic(cjk_fam) ? "zh-cn" : nullptr, wt);
                auto &chain = chains_[w];
                for (int idx : {latin_[w], cjk_[w]}) {
                    if (idx >= 0 && !std::ranges::contains(chain, static_cast<uint16_t>(idx))) {
                        chain.push_back(static_cast<uint16_t>(idx));
                    }
                }
                if (w == 0) {
                    // Only run expensive FcFontSort for the regular weight; medium/semibold resolve their
                    // primary faces via FcFontMatch and share the regular fallback tail for rare glyphs.
                    append_sort(chain, cjk_fam, "zh-cn", wt);
                    if (latin_fam != cjk_fam) {
                        append_sort(chain, latin_fam, "en", wt);
                    }
                } else {
                    chain.reserve(chain.size() + chains_[0].size());
                    for (uint16_t idx : chains_[0]) {
                        if (chain.size() < 256 && !std::ranges::contains(chain, idx)) {
                            chain.push_back(idx);
                        }
                    }
                }
                if (!numeric_fam.empty()) {
                    numeric_[w] = mono_[w] = match_one(numeric_fam, is_generic(numeric_fam) ? "en" : nullptr, wt);
                } else {
                    mono_[w] = match_one(default_mono, "en", wt);
                }
                if (!lyrics_fam.empty()) {
                    lyrics_[w] = match_one(lyrics_fam, is_generic(lyrics_fam) ? "zh-cn" : nullptr, wt);
                }
            }

            color_ = match_one("emoji", nullptr, 0, true);
            FcConfigDestroy(cfg);
            FcFini();
            malloc_trim(0);
        }
        if (chains_[0].empty()) {
            log::error("fontconfig found no font for '{}'", lyren::trim(spec.latin));
            std::exit(1);
        }
        for (size_t w = 1; w < weights; ++w) {
            if (chains_[w].empty()) {
                chains_[w] = chains_[0];
            }
            for (auto *slot : {&latin_, &cjk_, &numeric_, &mono_, &lyrics_}) {
                if ((*slot)[w] < 0) {
                    (*slot)[w] = (*slot)[0];
                }
            }
        }
        open(faces_[0]);
        log::info("font: {} (+{} fallbacks)", faces_[0].path, chains_[0].size() - 1);
    }

    Fonts::~Fonts() {
        for (auto &f : faces_) {
            close(f);
        }
        FT_Done_FreeType(ft_);
    }

    void Fonts::close(Face &f) {
        if (f.hb && f.hb != hb_font_get_empty()) {
            hb_font_destroy(f.hb);
        }
        if (f.ft) {
            FT_Done_Face(f.ft);
        }
        if (f.size && f.data) {
            if (auto it = mappings_.find(f.path); it != mappings_.end()) {
                if (--it->second.refs == 0) {
                    munmap(const_cast<uint8_t *>(it->second.data), it->second.size);
                    mappings_.erase(it);
                }
            } else {
                munmap(const_cast<uint8_t *>(f.data), f.size);
            }
        }
        f.hb = nullptr, f.ft = nullptr, f.data = nullptr, f.size = 0, f.last_q = 0;
    }

    size_t Fonts::open_preview_count() const {
        return static_cast<size_t>(std::ranges::count_if(faces_, [](const Face &f) {
            return f.preview && f.size > 0;
        }));
    }

    void Fonts::open(Face &f) {
        static const uint8_t failed_sentinel = 0;
        if (f.preview) {
            size_t open_count = 0;
            Face *victim = nullptr;
            for (auto &g : faces_) {
                if (g.preview && g.size > 0) {
                    ++open_count;
                    if (!victim || g.last_used < victim->last_used) {
                        victim = &g;
                    }
                }
            }
            if (open_count >= max_open_previews && victim) {
                close(*victim);
            }
        }
        if (auto it = mappings_.find(f.path); it != mappings_.end()) {
            ++it->second.refs;
            f.data = it->second.data;
            f.size = it->second.size;
        } else {
            int fd = ::open(f.path.c_str(), O_RDONLY | O_CLOEXEC);
            struct stat st{};
            if (fd < 0 || fstat(fd, &st) < 0 || st.st_size <= 0) {
                log::warn("cannot open font {}", f.path);
                if (fd >= 0) {
                    ::close(fd);
                }
                f.size = 0, f.data = &failed_sentinel, f.hb = hb_font_get_empty(), f.upem = 1000;
                return;
            }
            const auto len = static_cast<size_t>(st.st_size);
            void *mapped = mmap(nullptr, len, PROT_READ, MAP_PRIVATE, fd, 0);
            ::close(fd);
            if (mapped == MAP_FAILED) {
                log::warn("cannot map font {}", f.path);
                f.size = 0, f.data = &failed_sentinel, f.hb = hb_font_get_empty(), f.upem = 1000;
                return;
            }
            const auto *ptr = static_cast<const uint8_t *>(mapped);
            mappings_.emplace(f.path, MappedFile{ptr, len, 1});
            f.size = len, f.data = ptr;
        }
        if (FT_New_Memory_Face(ft_, f.data, FT_Long(f.size), f.index, &f.ft) != 0) {
            log::warn("invalid font {}", f.path);
            f.ft = nullptr;
        }
        hb_blob_t *blob = hb_blob_create(reinterpret_cast<const char *>(f.data), static_cast<unsigned>(f.size), HB_MEMORY_MODE_READONLY, nullptr, nullptr);
        const unsigned instance = static_cast<unsigned>(f.index) >> 16;
        hb_face_t *face = hb_face_create(blob, static_cast<unsigned>(f.index) & 0xffff);
        f.hb = hb_font_create(face);
        const unsigned upem = hb_face_get_upem(face);
        f.upem = static_cast<float>(upem > 0 ? upem : 1000u);
        hb_font_set_scale(f.hb, static_cast<int>(f.upem), static_cast<int>(f.upem));
        if (instance > 0 && instance < 0x8000) {
            hb_font_set_var_named_instance(f.hb, instance - 1);
        }
        hb_face_destroy(face);
        hb_blob_destroy(blob);
        if (f.ft && f.upem > 0) {
            f.ascender = static_cast<float>(f.ft->ascender) / f.upem;
            f.descender = -static_cast<float>(f.ft->descender) / f.upem;
        }
    }

    uint16_t Fonts::preview_face(const std::string &path, int index) {
        if (path.empty()) {
            return no_face;
        }
        auto it = std::ranges::find_if(faces_, [&](const Face &f) {
            return f.path == path && f.index == index;
        });
        if (it != faces_.end()) {
            return static_cast<uint16_t>(it - faces_.begin());
        }
        if (faces_.size() >= 16000) {
            return no_face;
        }
        faces_.push_back({.path = path, .index = index, .preview = true});
        return static_cast<uint16_t>(faces_.size() - 1);
    }

    Face &Fonts::face(uint16_t i) {
        Face &f = faces_[i];
        if (f.preview) {
            f.last_used = ++use_clock_;
        }
        if (!f.data) {
            open(f);
        }
        return f;
    }

    uint16_t Fonts::face_for(char32_t cp, uint8_t features, bool emoji) const {
        static_assert(lookup_cache_.size() == 1024);
        const uint32_t key = (static_cast<uint32_t>(cp) << 9) | (static_cast<uint32_t>(features) << 1) | emoji;
        const size_t slot = (key * 2654435761u) >> 22;
        const uint64_t tag = (static_cast<uint64_t>(key) + 1) << 16;
        const uint64_t cached = lookup_cache_[slot];
        if ((cached & ~uint64_t{0xffff}) == tag) {
            return static_cast<uint16_t>(cached);
        }
        const size_t w = features & semibold ? 2 : features & medium ? 1 : 0;
        auto store = [&](uint16_t res) {
            lookup_cache_[slot] = tag | res;
            return res;
        };
        auto covers = [&](int idx) {
            return idx >= 0 && faces_[static_cast<size_t>(idx)].coverage.has(cp);
        };
        if (emoji && covers(color_)) {
            return store(static_cast<uint16_t>(color_));
        }
        if ((features & mono) && covers(mono_[w])) {
            return store(static_cast<uint16_t>(mono_[w]));
        }
        if ((features & tabular_nums) && numeric_[w] >= 0 && is_numeric_glyph(cp) && covers(numeric_[w])) {
            return store(static_cast<uint16_t>(numeric_[w]));
        }
        if ((features & lyrics) && covers(lyrics_[w])) {
            return store(static_cast<uint16_t>(lyrics_[w]));
        }
        if (const int role = is_cjk_glyph(cp) ? cjk_[w] : latin_[w]; covers(role)) {
            return store(static_cast<uint16_t>(role));
        }
        const auto &chain = chains_[w];
        for (uint16_t i : chain) {
            if (faces_[i].coverage.has(cp)) {
                return store(i);
            }
        }
        return store(covers(color_) ? static_cast<uint16_t>(color_) : chain.front());
    }

    void Fonts::trim() {
        for (auto &f : faces_) {
            if (f.preview && f.size) {
                close(f);
            }
        }
        for (const auto &[_, map] : mappings_) {
            if (map.size && map.data) {
                madvise(const_cast<uint8_t *>(map.data), map.size, MADV_DONTNEED);
            }
        }
    }

} // namespace lyren::text
