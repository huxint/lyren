#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "core/crypto.hpp"
#include "core/result.hpp"

namespace lyren::audio {

    class Spool;

    struct Format {
        uint32_t rate = 0, channels = 0;
        // WAVE/SMPTE speaker bitmask; 0 means canonical speaker order for `channels`.
        uint32_t channel_mask = 0;
        bool operator==(const Format &) const = default;
    };

    constexpr uint32_t canonical_channel_mask(uint32_t channels) {
        switch (channels) {
            case 1:
                return 0x0004u; // FC / mono
            case 2:
                return 0x0003u; // FL, FR
            case 3:
                return 0x0007u; // FL, FR, FC
            case 4:
                return 0x0033u; // FL, FR, RL, RR
            case 5:
                return 0x0037u; // FL, FR, FC, RL, RR
            case 6:
                return 0x003fu; // FL, FR, FC, LFE, RL, RR
            case 7:
                return 0x070fu; // FL, FR, FC, LFE, RC, SL, SR
            case 8:
                return 0x063fu; // FL, FR, FC, LFE, RL, RR, SL, SR
            default:
                return 0u;
        }
    }

    class Decoder {
    public:
        virtual ~Decoder() = default;
        // Interleaved float frames; 0 at the end of the stream or on a broken stream.
        virtual size_t read(float *out, size_t frames) = 0;
        virtual bool seek(uint64_t frame) = 0;

        Format format;
        uint64_t length = 0; // frames, 0 if unknown
        std::string_view codec;
        std::string error; // non-empty when read() stopped on a broken or truncated stream
    };

    // Picks the decoder by the file's magic bytes. Blocks while the header downloads.
    Result<std::unique_ptr<Decoder>> open_decoder(Spool &spool, std::optional<crypto::Aes128Key> key = {});

    namespace detail {
        std::unique_ptr<Decoder> open_mp3(Spool &spool);
        std::unique_ptr<Decoder> open_flac(Spool &spool);
        std::unique_ptr<Decoder> open_vorbis(Spool &spool);
        std::unique_ptr<Decoder> open_opus(Spool &spool);
        std::unique_ptr<Decoder> open_wav(Spool &spool);
        Result<std::unique_ptr<Decoder>> open_mp4(Spool &spool, std::optional<crypto::Aes128Key> key = {});
    } // namespace detail

} // namespace lyren::audio
