#pragma once
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include <harfbuzz/hb.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "core/string_map.hpp"
#include "text/style.hpp"

namespace lyren::text {

    // Summary of an installed system font family returned by list_system_fonts().
    struct FontInfo {
        std::string family;
        std::string path; // representative regular face for live WYSIWYG previews
        int index = 0;
        bool cjk = false, mono = false, serif = false;
    };

    // Enumerates usable installed font families via Fontconfig, excluding symbol-only and colour emoji fonts.
    std::vector<FontInfo> list_system_fonts();

    // One font file mapped once; FreeType and HarfBuzz both read the mapping, so font data stays in clean,
    // shared page-cache pages instead of the heap.
    struct Coverage {
        std::vector<uint32_t> pages; // cp >> 8, sorted
        std::vector<std::array<uint32_t, 8>> bits;
        bool has(char32_t cp) const;
    };

    struct Face {
        std::string path;
        int index = 0;
        Coverage coverage;
        const uint8_t *data = nullptr;
        size_t size = 0;
        FT_Face ft = nullptr;
        hb_font_t *hb = nullptr;
        float upem = 1000;
        float ascender = 0.8f, descender = 0.2f; // in em
        uint32_t last_q = 0;                     // last FreeType quarter-pixel size set via FT_Set_Char_Size
        bool color = false;                      // colour bitmaps (emoji), which have their own atlas
        bool preview = false;                    // on-demand picker preview; closed on LRU pressure and trim()
        uint64_t last_used = 0;
    };

    class Fonts {
    public:
        // Regular, medium and semibold. A family that lacks a weight falls back to the nearest it has.
        static constexpr int weights = 3;
        static constexpr size_t max_open_previews = 24;

        // Resolves the family's fallback chains for each weight with fontconfig, then shuts fontconfig down.
        explicit Fonts(const FontSpec &spec = {});
        ~Fonts();
        Fonts(const Fonts &) = delete;
        Fonts &operator=(const Fonts &) = delete;

        uint16_t face_for(char32_t cp, uint8_t features = 0, bool emoji = false) const;
        // Registers an on-demand face (e.g. for live font-picker previews), lazily opened on first draw.
        uint16_t preview_face(const std::string &path, int index);
        bool is_color(uint16_t i) const {
            return faces_[i].color;
        }
        size_t open_preview_count() const;
        Face &face(uint16_t i);
        // Closes open preview faces and drops remaining mapped font pages from RSS; they stay in the page cache.
        void trim();

    private:
        struct MappedFile {
            const uint8_t *data = nullptr;
            size_t size = 0;
            uint32_t refs = 0;
        };

        void open(Face &f);
        void close(Face &f);
        FT_Library ft_ = nullptr;
        StringHashMap<MappedFile> mappings_;
        std::vector<Face> faces_;                           // every face once; stable indices for shaper/atlas caches
        std::array<std::vector<uint16_t>, weights> chains_; // full fallback order per weight
        std::array<int, weights> latin_{-1, -1, -1}, cjk_{-1, -1, -1}, numeric_{-1, -1, -1}, mono_{-1, -1, -1}, lyrics_{-1, -1, -1};
        int color_ = -1; // the colour emoji face
        uint64_t use_clock_ = 0;
        mutable std::array<uint64_t, 1024> lookup_cache_{}; // direct-mapped (cp, weight, flags) -> face index
    };

} // namespace lyren::text
