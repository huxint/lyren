#pragma once
#include <cstdint>
#include <string>

namespace lyren::text {

    struct FontSpec {
        std::string latin, cjk, numeric, lyrics;
        bool operator==(const FontSpec &) const = default;
    };

    inline constexpr uint16_t no_face = 0xffff;

    enum Feature : uint8_t {
        tabular_nums = 1, // OpenType tnum and the configured numeric face for digits
        medium = 2,
        semibold = 4,
        mono = 8, // dedicated face for clocks and countdowns
        lyrics = 16
    };

} // namespace lyren::text
