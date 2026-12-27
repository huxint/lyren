#include "qishui/media.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <tuple>

#include "core/encoding.hpp"

namespace lyren::qishui {

    std::vector<LyricLine> parse_lyrics(std::string_view text, std::string_view format, std::string_view translation, std::string_view romanization) {
        auto lines = format == "krc" ? lyren::parse_krc(text) : lyren::parse_timed_lrc(text);
        if (!translation.empty() && !lines.empty() && !lyren::has_translation(lines)) {
            auto trans = lyren::parse_timed_lrc(translation);
            for (auto &line : trans) {
                line.translation = std::move(line.text);
            }
            lyren::merge_lyric_aux(lines, trans);
        }
        if (!romanization.empty() && !lines.empty() && !lyren::has_romanization(lines)) {
            auto roma = lyren::parse_timed_lrc(romanization);
            for (auto &line : roma) {
                line.romanization = std::move(line.text);
            }
            lyren::merge_lyric_aux(lines, roma);
        }
        return lines;
    }

    Result<crypto::Aes128Key> stream_key(std::string_view play_auth) {
        const auto bytes = encoding::unbase64(play_auth);
        constexpr auto invalid = "Qishui Music returned an invalid audio key";
        if (bytes.size() < 3) {
            return std::unexpected(invalid);
        }
        const int padding = (static_cast<unsigned char>(bytes[0]) ^ static_cast<unsigned char>(bytes[1]) ^ static_cast<unsigned char>(bytes[2])) - 48;
        if (padding < 0 || static_cast<size_t>(padding) >= bytes.size() - 1) {
            return std::unexpected(invalid);
        }
        const auto input = std::string_view(bytes).substr(1, bytes.size() - padding - 1);
        std::string decoded;
        decoded.reserve(input.size());
        for (size_t i = 0; i < input.size(); ++i) {
            const unsigned char previous = i < 2 ? (i == 0 ? 0xfa : 0x55) : static_cast<unsigned char>(input[i - 2]);
            int value = (static_cast<unsigned char>(input[i]) ^ previous) - std::popcount(i) - 21;
            if (value < 0) {
                value += 255;
            }
            decoded += static_cast<char>(value);
        }
        const char first = decoded.front();
        const int skip = first >= '0' && first <= '9' ? first - '0' : first >= 'a' && first <= 'z' ? first - 'a' + 10 : -1;
        if (skip < 0 || decoded.size() != static_cast<size_t>(skip) + 33) {
            return std::unexpected(invalid);
        }
        crypto::Aes128Key key;
        for (size_t i = 1; i < 33; i += 2) {
            unsigned byte = 0;
            const auto [end, error] = std::from_chars(decoded.data() + i, decoded.data() + i + 2, byte, 16);
            if (error != std::errc{} || end != decoded.data() + i + 2) {
                return std::unexpected(invalid);
            }
            key[(i - 1) / 2] = static_cast<unsigned char>(byte);
        }
        return key;
    }

    namespace {
        struct Candidate {
            std::string_view url, quality, format, auth;
            double duration = 0, bitrate = 0;
            int rank = 0;
        };

        int quality_rank(std::string_view quality) {
            if (quality == "hi_res") {
                return 4;
            }
            if (quality == "lossless") {
                return 3;
            }
            if (quality == "highest") {
                return 2;
            }
            return quality == "higher" ? 1 : 0;
        }

        std::string_view normalize_quality(std::string_view quality) {
            if (quality == "hi_res") {
                return "hires";
            }
            if (quality == "highest") {
                return "exhigh";
            }
            if (quality == "medium" || quality == "lower") {
                return "standard";
            }
            return quality;
        }

        void candidates(const Json &value, const auto &select, std::string_view auth = {}, double duration = 0) {
            if (value.is_array()) {
                for (const auto &child : value.get_array()) {
                    candidates(child, select, auth, duration);
                }
                return;
            }
            if (!value.is_object()) {
                return;
            }
            if (auto own = json::text_view(json::field(json::field(value, "encrypt_info"), "spade_a")); !own.empty()) {
                auth = own;
            }
            if (auto own = json::number(json::field(value, "video_duration")); own > 0) {
                duration = own;
            }
            const bool pascal = value.contains("MainPlayUrl") || value.contains("BackupPlayUrl");
            auto url = json::text_view(json::field(value, pascal ? "MainPlayUrl" : "main_play_url"));
            if (url.empty()) {
                url = json::text_view(json::field(value, "main_url"));
            }
            if (url.empty()) {
                url = json::text_view(json::field(value, pascal ? "BackupPlayUrl" : "backup_play_url"));
            }
            if (url.empty()) {
                url = json::text_view(json::field(value, "backup_url"));
            }
            if (!url.empty()) {
                const auto &meta = json::field(value, "video_meta");
                if (auto own = json::text_view(json::field(value, pascal ? "PlayAuth" : "play_auth")); !own.empty()) {
                    auth = own;
                }
                if (auto own = json::number(json::field(value, pascal ? "Duration" : "duration")); own > 0) {
                    duration = own;
                }
                auto quality = json::text_view(json::field(value, pascal ? "Quality" : "quality"));
                if (quality.empty()) {
                    quality = json::text_view(json::field(value, "definition"));
                }
                if (quality.empty()) {
                    quality = json::text_view(json::field(meta, "quality"));
                }
                auto format = json::text_view(json::field(value, pascal ? "Format" : "format"));
                if (format.empty()) {
                    format = json::text_view(json::field(meta, "format"));
                }
                if (format.empty()) {
                    format = json::text_view(json::field(value, pascal ? "Codec" : "codec_type"));
                }
                double bitrate = json::number(json::field(value, pascal ? "Bitrate" : "bitrate"));
                if (bitrate <= 0) {
                    bitrate = json::number(json::field(meta, "bitrate"));
                }
                if ((url.starts_with("https://") || url.starts_with("http://")) && quality != "spatial" && quality != "immersive") {
                    select(Candidate{url, quality, format, auth, duration, bitrate, quality_rank(quality)});
                }
                return;
            }
            for (const auto &[name, child] : value.get_object()) {
                candidates(child, select, auth, duration);
            }
        }
        void apply_volume(Stream &stream, const Json &volume) {
            if (!volume.is_object() || stream.trial) {
                return;
            }
            double loudness = 0, peak = 0;
            bool has_loudness = false;
            if (volume.contains("loudness")) {
                loudness = json::number(json::field(volume, "loudness"));
                has_loudness = true;
            } else if (volume.contains("Loudness")) {
                loudness = json::number(json::field(volume, "Loudness"));
                has_loudness = true;
            }
            if (volume.contains("peak")) {
                peak = json::number(json::field(volume, "peak"));
            } else if (volume.contains("Peak")) {
                peak = json::number(json::field(volume, "Peak"));
            }
            if (!has_loudness) {
                const auto raw = json::text_view(json::field(volume, "volume_info_json"));
                Json parsed;
                if (!raw.empty() && !glz::read_json(parsed, raw) && parsed.is_object()) {
                    return apply_volume(stream, parsed);
                }
                return;
            }
            // Qishui reports ITU-R BS.1770 integrated loudness (LUFS); convert to ReplayGain 2.0 (-18 LUFS target).
            if (std::isfinite(loudness) && loudness < 0.0 && loudness > -70.0) {
                stream.gain = std::clamp(static_cast<float>(-18.0 - loudness), -30.f, 30.f);
            }
            if (std::isfinite(peak) && peak > 0.0 && peak <= 10.0) {
                stream.peak = static_cast<float>(peak);
            }
        }
    } // namespace

    Result<Stream> parse_stream(const Json &response, Quality quality, uint32_t track_duration) {
        const int desired = static_cast<int>(quality);
        // Borrow candidate strings while comparing; only the selected stream is copied.
        auto score = [desired, track_duration](const Candidate &item) {
            const bool complete = item.duration <= 0 || track_duration == 0 || item.duration >= track_duration - 2.0;
            const int fit = item.rank <= desired ? item.rank : -item.rank;
            return std::tuple{complete, fit, item.bitrate};
        };
        std::optional<Candidate> best;
        uint8_t complete_avail = 0;
        auto select = [&](Candidate item) {
            const bool complete = item.duration <= 0 || track_duration == 0 || item.duration >= track_duration - 2.0;
            if (complete && item.rank >= 0 && item.rank <= 4) {
                complete_avail |= quality_bit(static_cast<Quality>(item.rank));
            }
            if (!best || score(item) > score(*best)) {
                best = item;
            }
        };
        const auto &player = json::field(response, "track_player");
        const auto &raw_model = json::field(player, "video_model");
        Json model;
        const Json *volume = nullptr;
        if (raw_model.is_string()) {
            if (glz::read_json(model, raw_model.get<std::string>())) {
                return std::unexpected("Qishui Music returned invalid playback information");
            }
            candidates(model, select);
            if (const auto &v = json::field(model, "volume"); v.is_object()) {
                volume = &v;
            }
        } else {
            candidates(raw_model, select);
            if (const auto &v = json::field(raw_model, "volume"); v.is_object()) {
                volume = &v;
            }
        }
        candidates(json::field(json::field(json::field(response, "track"), "audio_info"), "play_info_list"), select);
        candidates(json::field(json::field(json::field(response, "Result"), "Data"), "PlayInfoList"), select);
        if (!best) {
            return std::unexpected("Qishui Music did not provide playable audio for this account");
        }
        Stream stream{.url = std::string(best->url), .level = std::string(normalize_quality(best->quality))};
        if (best->bitrate > 0) {
            stream.bitrate = static_cast<int>(std::lround(best->bitrate > 10000.0 ? best->bitrate / 1000.0 : best->bitrate));
        }
        const auto path = best->url.substr(0, best->url.find('?'));
        if (best->format == "flac" || best->quality == "hi_res" || best->quality == "lossless" || path.ends_with(".flac")) {
            stream.format = "flac";
        } else if (best->format == "mp3" || path.ends_with(".mp3")) {
            stream.format = "mp3";
        } else if (best->format == "ogg" || path.ends_with(".ogg")) {
            stream.format = "ogg";
        } else if (!best->format.empty() || path.ends_with(".m4a") || path.ends_with(".mp4") || !best->auth.empty()) {
            stream.format = "aac";
        }
        stream.trial = best->duration > 0 && track_duration > 0 && best->duration < track_duration - 2.0;
        const auto granted = parse_quality_level(stream.level);
        stream.available_qualities = stream.trial ? (granted ? quality_bit(*granted) : quality_bit(Quality::standard)) : (complete_avail | (granted ? quality_bit(*granted) : 0));
        if (volume) {
            apply_volume(stream, *volume);
        } else {
            apply_stream_volume(stream, response);
        }
        if (!best->auth.empty()) {
            auto key = stream_key(best->auth);
            if (!key) {
                return std::unexpected(key.error());
            }
            stream.decrypt_key = std::move(*key);
        }
        return stream;
    }

    void apply_stream_volume(Stream &stream, const Json &response) {
        if (stream.trial || stream.gain != 0.f) {
            return;
        }
        const auto &raw_model = json::field(json::field(response, "track_player"), "video_model");
        if (raw_model.is_string()) {
            Json model;
            if (!glz::read_json(model, raw_model.get<std::string>())) {
                apply_volume(stream, json::field(model, "volume"));
            }
        } else if (raw_model.is_object()) {
            apply_volume(stream, json::field(raw_model, "volume"));
        }
        if (stream.gain == 0.f) {
            apply_volume(stream, json::field(json::field(response, "track"), "audio_info"));
        }
        if (stream.gain == 0.f) {
            apply_volume(stream, json::field(json::field(response, "Result"), "Data"));
        }
    }

} // namespace lyren::qishui
