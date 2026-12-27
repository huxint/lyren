#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

#include "core/i18n.hpp"
#include "media/types.hpp"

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

    struct QualityInfo {
        Quality value;
        std::string_view key, name, spec;
    };

    inline constexpr std::array<QualityInfo, 6> quality_tiers{{
        {Quality::standard, "standard", "Standard", "128 kbps"},
        {Quality::higher, "higher", "High", "192 kbps"},
        {Quality::exhigh, "exhigh", "Very high", "320 kbps"},
        {Quality::lossless, "lossless", "Lossless", "FLAC 16-bit"},
        {Quality::hires, "hires", "Hi-Res", "FLAC 24-bit"},
        {Quality::master, "master", "Master", "24-bit / 192 kHz"},
    }};

    inline constexpr const QualityInfo &quality_info(Quality q) {
        const auto i = static_cast<size_t>(q);
        return quality_tiers[i < quality_tiers.size() ? i : 0];
    }

    inline constexpr uint8_t quality_bit(Quality q) {
        return static_cast<uint8_t>(1u << static_cast<uint8_t>(q));
    }

    inline constexpr std::optional<Quality> parse_quality_level(std::string_view l) {
        for (const auto &t : quality_tiers) {
            if (l == t.key) {
                return t.value;
            }
        }
        return (l == "aac96" || l == "lower" || l == "medium") ? std::optional{Quality::standard}
               : l == "highest"                                ? std::optional{Quality::exhigh}
               : l == "hi_res"                                 ? std::optional{Quality::hires}
               : l == "jymaster"                               ? std::optional{Quality::master}
                                                               : std::nullopt;
    }

    // Quality tiers that a platform's streaming API supports.
    inline constexpr uint8_t platform_qualities(Source source) {
        constexpr uint8_t all = (1u << quality_tiers.size()) - 1u;
        switch (source) {
            case Source::netease:
            case Source::qq:
                return all;
            case Source::kugou:
                return all & ~quality_bit(Quality::higher);
            case Source::qishui:
            case Source::bodian:
            case Source::subsonic:
                return all & ~quality_bit(Quality::master);
            case Source::local:
                return 0;
        }
        return 0;
    }

    inline constexpr Quality clamp_quality(Quality q, uint8_t mask) {
        if (!mask || (mask & quality_bit(q)) != 0) {
            return q;
        }
        for (int i = static_cast<int>(q) - 1; i >= 0; --i) {
            if ((mask & quality_bit(static_cast<Quality>(i))) != 0) {
                return static_cast<Quality>(i);
            }
        }
        for (size_t i = static_cast<size_t>(q) + 1; i < quality_tiers.size(); ++i) {
            if ((mask & quality_bit(static_cast<Quality>(i))) != 0) {
                return static_cast<Quality>(i);
            }
        }
        return q;
    }

    // Human-readable name for a service-reported stream quality tier.
    inline std::string_view quality_name(std::string_view level) {
        if (level == "aac96") {
            return "AAC 96 kbps";
        }
        if (const auto q = parse_quality_level(level)) {
            return tr(quality_info(*q).name);
        }
        return level;
    }

} // namespace lyren
