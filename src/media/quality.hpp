#pragma once
#include <cstdint>
#include <string_view>

#include "core/i18n.hpp"

namespace lyren {

    // Ordered from the lowest to highest requested quality; adapters map these to service-specific formats.
    enum class Quality : uint8_t {
        standard,
        higher,
        exhigh,
        lossless,
        hires,
        master
    };

    // Human-readable name for a service-reported stream quality tier.
    inline std::string_view quality_name(std::string_view level) {
        return level == "standard"                        ? tr("Standard")
               : level == "higher"                        ? tr("High")
               : level == "exhigh"                        ? tr("Very high")
               : level == "lossless"                      ? tr("Lossless")
               : level == "hires"                         ? "Hi-Res"
               : level == "master" || level == "jymaster" ? tr("Master")
               : level == "aac96"                         ? "AAC 96 kbps"
                                                          : level;
    }

} // namespace lyren
