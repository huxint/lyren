#include "audio/decoder.hpp"

#include <array>
#include <string_view>

#include "audio/spool.hpp"

namespace lyren::audio {

    Result<std::unique_ptr<Decoder>> open_decoder(Spool &spool, std::optional<crypto::Aes128Key> key) {
        std::array<char, 12> h;
        uint64_t at = 0;
        if (!spool.read_exact(0, h.data(), h.size())) {
            return std::unexpected(spool.error().empty() ? "file too short" : spool.error());
        }
        std::string_view header(h.data(), h.size());
        if (header.starts_with("ID3")) {
            // Skip the tag to see what follows; FLAC files from some CDNs carry one too.
            at = 10 + (static_cast<uint64_t>(h[6] & 0x7f) << 21 | static_cast<uint64_t>(h[7] & 0x7f) << 14 | static_cast<uint64_t>(h[8] & 0x7f) << 7 | (h[9] & 0x7f));
            if (h[5] & 0x10) {
                at += 10;
            }
            if (!spool.read_exact(at, h.data(), h.size())) {
                return std::unexpected(spool.error().empty() ? "file too short" : spool.error());
            }
        }
        auto is_ogg_opus = [&](uint64_t base) {
            std::array<uint8_t, 28> page{};
            if (!spool.read_exact(base, page.data(), 27)) {
                return false;
            }
            const uint64_t payload = base + 27 + page[26];
            std::array<char, 8> magic{};
            return spool.read_exact(payload, magic.data(), magic.size()) && std::string_view(magic.data(), magic.size()) == "OpusHead";
        };
        auto finish = [&](std::unique_ptr<Decoder> d) -> Result<std::unique_ptr<Decoder>> {
            if (!d) {
                return std::unexpected(spool.error().empty() ? "cannot decode" : spool.error());
            }
            return d;
        };
        if (header.starts_with("fLaC")) {
            return finish(detail::open_flac(spool));
        }
        if (at == 0 && header.starts_with("OggS")) {
            return finish(is_ogg_opus(at) ? detail::open_opus(spool) : detail::open_vorbis(spool));
        }
        if (at == 0 && (header.starts_with("RIFF") || header.starts_with("RF64")) && header.substr(8, 4) == "WAVE") {
            return finish(detail::open_wav(spool));
        }
        if (at == 0 && header.substr(4).starts_with("ftyp")) {
            auto r = detail::open_mp4(spool, key);
            if (!r && r.error().empty()) {
                return std::unexpected(spool.error().empty() ? "cannot decode" : spool.error());
            }
            return r;
        }
        if (at || (static_cast<uint8_t>(h[0]) == 0xff && (h[1] & 0xe0) == 0xe0 && (h[1] & 0x06))) {
            return finish(detail::open_mp3(spool));
        }
        return std::unexpected("unsupported format");
    }

} // namespace lyren::audio
