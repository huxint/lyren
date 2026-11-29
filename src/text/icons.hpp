#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace lyren::text {

    // Bespoke rounded SVGs embedded from assets/icons (see CMakeLists.txt).
    struct IconSource {
        const char *name;
        const char *svg;
    };
    extern const IconSource icon_sources[];
    extern const std::size_t icon_source_count;

    // Rasterizes an icon to a size×size coverage bitmap; false if no icon has that name. A "-fill" suffix uses a
    // dedicated filled variant when present, or fills the base outline.
    bool rasterize_icon(std::string_view name, int size, std::vector<uint8_t> &coverage);

    // Rasterizes a full-color SVG into big-endian ARGB32 (StatusNotifierItem IconPixmap format).
    bool rasterize_svg_argb(std::string_view svg, int size, std::vector<uint8_t> &argb);

    // Embedded Lyren application icon SVG (assets/lyren.svg).
    std::string_view app_icon_svg();

} // namespace lyren::text
