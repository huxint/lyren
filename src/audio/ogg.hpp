#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace lyren::audio {

    // Source channel for each WAVE output slot. Vorbis and Opus mapping family 1 share this speaker order.
    constexpr size_t vorbis_channel(size_t channels, size_t slot) {
        static constexpr std::array<std::array<uint8_t, 8>, 9> order{{
            {},
            {0},
            {0, 1},
            {0, 2, 1},
            {0, 1, 2, 3},
            {0, 2, 1, 3, 4},
            {0, 2, 1, 5, 3, 4},
            {0, 2, 1, 6, 5, 3, 4},
            {0, 2, 1, 7, 5, 6, 3, 4},
        }};
        return channels < order.size() ? order[channels][slot] : slot;
    }

} // namespace lyren::audio
