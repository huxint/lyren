#include "audio/decoder.hpp"

#include <array>
#include <string_view>

#include "audio/spool.hpp"

namespace lyren::audio {

    std::unique_ptr<Decoder> open_decoder(Spool &spool, std::string &error, std::optional<crypto::Aes128Key> key) {
        std::array<char, 12> h;
        uint64_t at = 0;
        if (!spool.read_exact(0, h.data(), h.size())) {
            error = spool.error().empty() ? "file too short" : spool.error();
            return nullptr;
        }
        std::string_view header(h.data(), h.size());
        if (header.starts_with("ID3")) {
            // Skip the tag to see what follows; FLAC files from some CDNs carry one too.
            at = 10 + (static_cast<uint64_t>(h[6] & 0x7f) << 21 | static_cast<uint64_t>(h[7] & 0x7f) << 14 | static_cast<uint64_t>(h[8] & 0x7f) << 7 | (h[9] & 0x7f));
            if (h[5] & 0x10) {
                at += 10;
            }
            if (!spool.read_exact(at, h.data(), h.size())) {
                error = spool.error().empty() ? "file too short" : spool.error();
                return nullptr;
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
        std::unique_ptr<Decoder> d;
        if (header.starts_with("fLaC")) {
            d = open_flac(spool);
        } else if (at == 0 && header.starts_with("OggS")) {
            d = is_ogg_opus(at) ? open_opus(spool) : open_vorbis(spool);
        } else if (at == 0 && (header.starts_with("RIFF") || header.starts_with("RF64")) && header.substr(8, 4) == "WAVE") {
            d = open_wav(spool);
        } else if (at == 0 && header.substr(4).starts_with("ftyp")) {
            d = open_mp4(spool, error, key);
        } else if (at || (static_cast<uint8_t>(h[0]) == 0xff && (h[1] & 0xe0) == 0xe0 && (h[1] & 0x06))) {
            d = open_mp3(spool);
        } else {
            error = "unsupported format";
        }
        if (!d && error.empty()) {
            error = spool.error().empty() ? "cannot decode" : spool.error();
        }
        return d;
    }

} // namespace lyren::audio
