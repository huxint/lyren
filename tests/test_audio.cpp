#include <doctest/doctest.h>
#include <ogg/ogg.h>
#include <opus/opus_multistream.h>

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <string>
#include <vector>

#include "audio/decoder.hpp"
#include "audio/eq.hpp"
#include "audio/meter.hpp"
#include "audio/output.hpp"
#include "audio/player.hpp"
#include "audio/spool.hpp"
#include "audio/tempo.hpp"
#include "core/crypto.hpp"
#include "http_server.hpp"
#include "sys/paths.hpp"
#include "temp_dir.hpp"

using namespace lyren::audio;

TEST_CASE("audio output rejects more channels than the PipeWire format can store") {
    // Vorbis permits up to 255 channels; PipeWire's raw format and control arrays hold at most 64.
    std::atomic<uint32_t> wake{0};
    Output output(wake, {});
    const auto result = output.start({22050, 65}, 1);
    REQUIRE_FALSE(result);
    CHECK(result.error() == "This audio file has more channels than PipeWire supports");
}

TEST_CASE("completed audio needs no range buffer for the progress bar") {
    auto file = Spool::file(LYREN_TEST_DATA "/tone.mp3");
    const auto size = file->size();
    REQUIRE(size > 0);
    std::vector<Ranges::Span> partial;
    CHECK(file->progress(&partial) == std::pair{size, size});
    CHECK(partial.capacity() == 0);
    partial.emplace_back(0, 1);
    file->progress(&partial);
    CHECK(partial.empty());
}

TEST_CASE("byte ranges merge and report gaps") {
    Ranges r;
    CHECK(r.gap(0, 100) == Ranges::Span{0, 100});
    r.add(10, 20);
    r.add(30, 40);
    CHECK(r.spans().size() == 2);
    CHECK(r.available(10) == 10);
    CHECK(r.available(15) == 5);
    CHECK(r.available(20) == 0);
    CHECK(r.available(5) == 0);
    CHECK(r.gap(0, 100) == Ranges::Span{0, 10});
    CHECK(r.gap(12, 100) == Ranges::Span{20, 30});
    CHECK(r.gap(35, 100) == Ranges::Span{40, 100});
    CHECK(r.gap(35, 40) == Ranges::Span{40, 40});

    r.add(20, 30); // touching on both sides joins all three
    CHECK(r.spans() == std::vector<Ranges::Span>{{10, 40}});
    r.add(0, 5);
    r.add(3, 12);
    CHECK(r.spans() == std::vector<Ranges::Span>{{0, 40}});
    r.add(50, 60);
    r.add(45, 70);
    CHECK(r.spans() == std::vector<Ranges::Span>{{0, 40}, {45, 70}});
    CHECK(r.total() == 65);
    r.add(40, 40);
    CHECK(r.spans().size() == 2);
}

namespace {

    std::vector<float> decode_all(Decoder &d) {
        std::vector<float> out, buf(1000 * d.format.channels);
        while (size_t n = d.read(buf.data(), 1000)) {
            out.insert(out.end(), buf.begin(), buf.begin() + static_cast<ptrdiff_t>(n * d.format.channels));
        }
        return out;
    }

    // Largest sample difference between two decodes of the same frames.
    float max_diff(const float *a, const float *b, size_t n) {
        float m = 0;
        for (size_t i = 0; i < n; ++i) {
            m = std::max(m, std::abs(a[i] - b[i]));
        }
        return m;
    }

    template <class Pred>
    bool wait_until(lyren::Loop &loop, Player &player, Pred &&pred, std::chrono::milliseconds limit = std::chrono::milliseconds(4000)) {
        if (pred()) {
            return true;
        }
        bool timed_out = false;
        const auto guard = loop.after(limit, [&] {
            timed_out = true;
            loop.quit();
        });
        auto prev_change = std::move(player.on_change);
        player.on_change = [&] {
            if (prev_change) {
                prev_change();
            }
            if (pred()) {
                loop.quit();
            }
        };
        while (!pred() && !timed_out) {
            const auto tick = loop.after(std::chrono::milliseconds(20), [&] {
                loop.quit();
            });
            loop.run();
            loop.cancel(tick);
        }
        player.on_change = std::move(prev_change);
        loop.cancel(guard);
        return pred();
    }

} // namespace

TEST_CASE("decoders: format, length, seek") {
    struct Case {
        const char *file;
        std::string_view codec;
        float tolerance; // after a seek, versus decoding straight through
    };
    for (auto c : {Case{"tone.flac", "flac", 0}, Case{"tone.mp3", "mp3", 1e-4f}, Case{"tone.ogg", "vorbis", 1e-4f}, Case{"tone.m4a", "aac", 1e-4f}}) {
        std::string name = c.file;
        CAPTURE(name);
        auto spool = Spool::file(std::string(LYREN_TEST_DATA "/") + c.file);
        auto opened = open_decoder(*spool);
        REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
        auto &d = *opened;
        CHECK(d->codec == c.codec);
        CHECK(d->format == Format{22050, 2});
        CHECK(std::abs(static_cast<double>(d->length) - 22050) < 2200);

        auto all = decode_all(*d);
        size_t frames = all.size() / 2;
        REQUIRE(std::abs(static_cast<double>(frames) - 22050) < 2200);
        // Left is 440 Hz at 0.5, right 660 Hz at 0.25.
        float peak_l = 0, peak_r = 0;
        for (size_t i = 0; i < frames; ++i) {
            peak_l = std::max(peak_l, std::abs(all[i * 2])), peak_r = std::max(peak_r, std::abs(all[i * 2 + 1]));
        }
        CHECK(peak_l == doctest::Approx(0.5).epsilon(0.1));
        CHECK(peak_r == doctest::Approx(0.25).epsilon(0.1));

        for (uint64_t target : {11025ull, 3000ull, 0ull}) {
            CAPTURE(target);
            REQUIRE(d->seek(target));
            std::vector<float> buf(2048 * 2);
            REQUIRE(d->read(buf.data(), 2048) == 2048);
            CHECK(max_diff(buf.data(), all.data() + target * 2, 2048 * 2) <= c.tolerance);
        }
    }
}

TEST_CASE("missing and unsupported files fail with a reason") {
    auto missing = Spool::file("/nonexistent/x.flac");
    auto r_missing = open_decoder(*missing);
    REQUIRE_FALSE(r_missing);
    CHECK(r_missing.error().find("/nonexistent/x.flac") != std::string::npos);

    auto text = Spool::file(LYREN_TEST_DATA "/../test_audio.cpp");
    auto r_text = open_decoder(*text);
    REQUIRE_FALSE(r_text);
    CHECK(r_text.error() == "unsupported format");
}

TEST_CASE("MP4 constant-size sample tables decode every AAC packet") {
    // fixed.m4a has 32 copies of tone.m4a's first AAC packet and a constant-size stsz table.
    auto spool = Spool::file(LYREN_TEST_DATA "/fixed.m4a");
    auto opened = open_decoder(*spool);
    REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
    auto &decoder = *opened;
    CHECK(decoder->format == Format{22050, 2});
    CHECK(decoder->length == 32 * 1024);
    CHECK(decode_all(*decoder).size() == 32 * 1024 * 2);
}

TEST_CASE("CENC AAC decrypts per sample and seeks on the original audio timeline") {
    const lyren::crypto::Aes128Key key{0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    auto plain = Spool::file(LYREN_TEST_DATA "/tone.m4a");
    auto ref_r = open_decoder(*plain);
    REQUIRE_MESSAGE(ref_r, (ref_r ? std::string{} : ref_r.error()));
    auto &reference = *ref_r;
    const auto samples = decode_all(*reference);
    for (const char *file : {"cenc.m4a", "cenc-subsamples.m4a"}) {
        CAPTURE(file);
        auto spool = Spool::file(std::string(LYREN_TEST_DATA "/") + file);
        auto unkeyed = open_decoder(*spool);
        REQUIRE_FALSE(unkeyed);
        CHECK(unkeyed.error() == "encrypted mp4 requires a stream key");
        auto opened = open_decoder(*spool, key);
        REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
        auto &decoder = *opened;
        CHECK(decoder->format == reference->format);
        const auto actual = decode_all(*decoder);
        REQUIRE(actual.size() == samples.size());
        CHECK(max_diff(actual.data(), samples.data(), actual.size()) == 0);
        for (uint64_t target : {11025ull, 3000ull, 0ull}) {
            CAPTURE(target);
            REQUIRE(decoder->seek(target));
            std::vector<float> output(2048 * decoder->format.channels);
            REQUIRE(decoder->read(output.data(), 2048) == 2048);
            CHECK(max_diff(output.data(), samples.data() + target * decoder->format.channels, output.size()) < 1e-4f);
        }
    }

    // parse_senc must reject subsample lengths that exceed or fall short of a later sample's packet size at open time.
    std::ifstream input(LYREN_TEST_DATA "/cenc-subsamples.m4a", std::ios::binary);
    const std::string raw{std::istreambuf_iterator<char>(input), {}};
    const auto senc = raw.find("senc");
    REQUIRE(senc != raw.npos);
    // Sample 1 starts at senc + 42 (8B flags/count + 30B sample 0); its second subsample's encrypted uint32 ends at +71.
    const size_t enc_lo = senc + 71;
    REQUIRE(enc_lo < raw.size());
    REQUIRE(static_cast<uint8_t>(raw[enc_lo]) == 0xa6);
    lyren::test::TempDir dir;
    for (int delta : {1, -1}) {
        CAPTURE(delta);
        std::string tampered = raw;
        tampered[enc_lo] = static_cast<char>(static_cast<uint8_t>(tampered[enc_lo]) + delta);
        const auto path = dir.path / (delta > 0 ? "over.m4a" : "under.m4a");
        std::ofstream(path, std::ios::binary).write(tampered.data(), static_cast<std::streamsize>(tampered.size()));
        auto spool = Spool::file(path.string());
        auto bad = open_decoder(*spool, key);
        REQUIRE_FALSE(bad);
        CHECK(bad.error() == "no audio track in mp4");
    }
}

TEST_CASE("MP3 seeks before a frame index is built retain the exact sample timeline") {
    auto spool = Spool::file(LYREN_TEST_DATA "/seek-vbr.mp3");
    auto ref_r = open_decoder(*spool);
    REQUIRE_MESSAGE(ref_r, (ref_r ? std::string{} : ref_r.error()));
    auto &reference = *ref_r;
    const auto samples = decode_all(*reference);
    const auto format = reference->format;
    for (uint64_t second : {8, 16, 20}) {
        CAPTURE(second);
        auto source = Spool::file(LYREN_TEST_DATA "/seek-vbr.mp3");
        auto opened = open_decoder(*source);
        REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
        auto &decoder = *opened;
        const uint64_t target = second * format.rate + 137;
        REQUIRE(decoder->seek(target));
        std::vector<float> actual(2048 * format.channels);
        REQUIRE(decoder->read(actual.data(), 2048) == 2048);
        CHECK(max_diff(actual.data(), samples.data() + target * format.channels, actual.size()) < 1e-4f);
    }
}

TEST_CASE("the meter sorts tones into their bands and reads silence as zero") {
    constexpr uint32_t rate = 48000;
    constexpr float tau = 6.2831853f;
    auto tone = [&](float hz, size_t channels) {
        std::vector<float> out(4800 * channels);
        for (size_t i = 0; i < 4800; ++i) {
            for (size_t c = 0; c < channels; ++c) {
                out[i * channels + c] = 0.5f * std::sin(tau * hz * static_cast<float>(i) / rate);
            }
        }
        return out;
    };
    Meter meter;
    for (size_t channels : {size_t{1}, size_t{2}, size_t{6}}) {
        CAPTURE(channels);
        meter.reset(rate);
        const auto bass = tone(60, channels), voice = tone(700, channels), air = tone(9000, channels);
        Levels low = meter.measure(bass.data(), 4800, channels);
        CHECK(low.all == doctest::Approx(0.3536f).epsilon(0.02));
        CHECK(low.low > low.mid * 2);
        CHECK(low.low > low.high * 8);
        meter.reset(rate);
        Levels mid = meter.measure(voice.data(), 4800, channels);
        CHECK(mid.mid > mid.low * 2);
        CHECK(mid.mid > mid.high * 2);
        meter.reset(rate);
        Levels high = meter.measure(air.data(), 4800, channels);
        CHECK(high.high > high.mid * 3);
        CHECK(high.high > high.low * 30);
    }
    const std::vector<float> silence(4800 * 2, 0.f);
    for (int i = 0; i < 40; ++i) {
        meter.measure(silence.data(), 4800, 2);
    }
    Levels quiet = meter.measure(silence.data(), 4800, 2);
    CHECK(quiet.all == 0);
    CHECK(quiet.low == 0);
    CHECK(quiet.high == 0);
    CHECK(meter.measure(silence.data(), 0, 2).all == 0);
}

TEST_CASE("meter followers use their whole range at any loudness and settle at rest") {
    for (float loudness : {0.4f, 0.04f}) {
        CAPTURE(loudness);
        Follower follower;
        // A loud beat, then a softer passage, then nothing.
        for (int i = 0; i < 30; ++i) {
            follower.follow({loudness, loudness, loudness * 0.5f, loudness * 0.1f}, 1 / 60.f);
        }
        CHECK(follower.all() > 0.9f);
        CHECK(follower.band(0) > 0.9f);
        CHECK(follower.band(2) > 0.9f); // each band against its own peak
        const float loud = follower.all();
        for (int i = 0; i < 30; ++i) {
            follower.follow({loudness * 0.25f, loudness * 0.25f, 0, 0}, 1 / 60.f);
        }
        CHECK(follower.all() < loud);
        CHECK(follower.all() > 0.2f);
        CHECK(follower.band(1) < 0.2f);
        for (int i = 0; i < 600; ++i) {
            follower.follow({}, 1 / 60.f);
        }
        CHECK(follower.all() == 0);
        CHECK_FALSE(follower.moving());
    }
    // Resetting between tracks clears peak memory so a quiet song immediately uses full range after a loud one.
    Follower switched;
    for (int i = 0; i < 30; ++i) {
        switched.follow({0.4f, 0.4f, 0.4f, 0.4f}, 1 / 60.f);
    }
    switched.reset();
    CHECK_FALSE(switched.moving());
    for (int i = 0; i < 15; ++i) {
        switched.follow({0.04f, 0.04f, 0.04f, 0.04f}, 1 / 60.f);
    }
    CHECK(switched.all() > 0.9f);
    CHECK(switched.band(0) > 0.9f);
    // A stalled frame clock neither explodes nor leaves the value outside its range.
    Follower late;
    late.follow({0.3f, 0.3f, 0.3f, 0.3f}, 30);
    CHECK(late.all() <= 1);
    late.follow({0.3f, 0.3f, 0.3f, 0.3f}, -1);
    CHECK(late.all() >= 0);
}

TEST_CASE("FLAC tolerates trailing data but remembers earlier sync loss") {
    lyren::test::TempDir dir;
    const auto path = dir.path / "trailer.flac";
    const std::string junk(30, 'Z');
    for (bool early_sync_loss : {false, true}) {
        CAPTURE(early_sync_loss);
        std::ifstream input(LYREN_TEST_DATA "/tone.flac", std::ios::binary);
        std::string bytes{std::istreambuf_iterator<char>(input), {}};
        if (early_sync_loss) {
            const auto first_frame = bytes.find("\xff\xf8");
            REQUIRE(first_frame != bytes.npos);
            bytes.insert(first_frame, junk);
        }
        std::ofstream(path, std::ios::binary) << bytes << junk;
        auto spool = Spool::file(path.string());
        auto opened = open_decoder(*spool);
        REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
        auto &decoder = *opened;
        CHECK(decode_all(*decoder).size() == decoder->length * decoder->format.channels);
        CHECK(decoder->error.empty() == !early_sync_loss);
    }
}

TEST_CASE("truncated FLAC streams surface a decode error and chained Ogg streams decode across sections") {
    auto close_file = [](FILE *stream) {
        std::fclose(stream);
    };

    {
        std::ifstream input(LYREN_TEST_DATA "/tone.flac", std::ios::binary);
        std::string bytes{std::istreambuf_iterator<char>(input), {}};
        REQUIRE(bytes.size() > 4096);
        bytes.resize(bytes.size() * 2 / 3);
        std::unique_ptr<FILE, decltype(close_file)> file(std::tmpfile(), close_file);
        REQUIRE(file);
        REQUIRE(std::fwrite(bytes.data(), 1, bytes.size(), file.get()) == bytes.size());
        REQUIRE(std::fflush(file.get()) == 0);
        auto spool = Spool::file("/proc/self/fd/" + std::to_string(fileno(file.get())));
        auto opened = open_decoder(*spool);
        REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
        auto &decoder = *opened;
        const auto samples = decode_all(*decoder);
        CHECK(samples.size() / decoder->format.channels < decoder->length);
        CHECK_FALSE(decoder->error.empty());
    }

    {
        std::ifstream input(LYREN_TEST_DATA "/tone.ogg", std::ios::binary);
        std::string single{std::istreambuf_iterator<char>(input), {}};
        REQUIRE_FALSE(single.empty());
        std::string chained = single + single;
        std::unique_ptr<FILE, decltype(close_file)> file(std::tmpfile(), close_file);
        REQUIRE(file);
        REQUIRE(std::fwrite(chained.data(), 1, chained.size(), file.get()) == chained.size());
        REQUIRE(std::fflush(file.get()) == 0);
        auto spool = Spool::file("/proc/self/fd/" + std::to_string(fileno(file.get())));
        auto opened = open_decoder(*spool);
        REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
        auto &decoder = *opened;
        const auto samples = decode_all(*decoder);
        CHECK(decoder->error.empty());
        CHECK(std::abs(static_cast<double>(samples.size() / 2) - 44100.0) < 2200.0);
    }
}

TEST_CASE("MP4 decoder bounds box recursion, surfaces corrupt AAC tails, and rejects out-of-range seeks") {
    auto close_file = [](FILE *stream) {
        std::fclose(stream);
    };

    SUBCASE("the sample description accepts eight nested containers and rejects a ninth") {
        auto nested = [&](unsigned depth) {
            std::ifstream input(LYREN_TEST_DATA "/tone.m4a", std::ios::binary);
            std::string bytes{std::istreambuf_iterator<char>(input), {}};
            auto read_size = [&](size_t at) {
                uint32_t n = 0;
                for (unsigned char c : std::string_view(bytes).substr(at, 4)) {
                    n = (n << 8) | c;
                }
                return n;
            };
            auto put_size = [&](size_t at, uint32_t n) {
                for (int i = 3; i >= 0; --i, n >>= 8) {
                    bytes[at + i] = static_cast<char>(n);
                }
            };
            // Wrap the valid AAC descriptor from the fixture and move its media offsets with it.
            for (const auto box : {"moov", "trak", "mdia", "minf", "stbl", "stsd", "mp4a"}) {
                auto pos = bytes.find(box);
                REQUIRE(pos != bytes.npos);
                put_size(pos - 4, read_size(pos - 4) + 8 * depth);
            }
            const auto stco = bytes.find("stco");
            REQUIRE(stco != bytes.npos);
            for (uint32_t i = 0; i < read_size(stco + 8); ++i) {
                const size_t offset = stco + 12 + i * 4;
                put_size(offset, read_size(offset) + depth * 8);
            }
            const auto esds = bytes.find("esds");
            REQUIRE(esds != bytes.npos);
            const auto start = esds - 4;
            const uint32_t size = read_size(start);
            bytes.insert(start, depth * 8, '\0');
            for (unsigned i = 0; i < depth; ++i) {
                put_size(start + i * 8, size + (depth - i) * 8);
                bytes.replace(start + i * 8 + 4, 4, "sinf");
            }
            std::unique_ptr<FILE, decltype(close_file)> file(std::tmpfile(), close_file);
            REQUIRE(file);
            REQUIRE(std::fwrite(bytes.data(), 1, bytes.size(), file.get()) == bytes.size());
            REQUIRE(std::fflush(file.get()) == 0);
            auto spool = Spool::file("/proc/self/fd/" + std::to_string(fileno(file.get())));
            auto opened = open_decoder(*spool);
            if (depth == 8) {
                REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
            } else {
                REQUIRE_FALSE(opened);
                CHECK(opened.error() == "no audio track in mp4");
            }
        };
        nested(8);
        nested(9);
    }

    SUBCASE("corrupted AAC tail reports a decode error instead of silent EOF") {
        std::ifstream input(LYREN_TEST_DATA "/tone.m4a", std::ios::binary);
        std::string bytes{std::istreambuf_iterator<char>(input), {}};
        REQUIRE(bytes.size() > 2048);
        for (size_t i = bytes.size() / 2; i < bytes.size(); ++i) {
            bytes[i] = '\xff';
        }
        std::unique_ptr<FILE, decltype(close_file)> file(std::tmpfile(), close_file);
        REQUIRE(file);
        REQUIRE(std::fwrite(bytes.data(), 1, bytes.size(), file.get()) == bytes.size());
        REQUIRE(std::fflush(file.get()) == 0);
        auto spool = Spool::file("/proc/self/fd/" + std::to_string(fileno(file.get())));
        auto opened = open_decoder(*spool);
        REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
        auto &decoder = *opened;
        const auto samples = decode_all(*decoder);
        CHECK(samples.size() / decoder->format.channels < decoder->length);
        CHECK_FALSE(decoder->error.empty());
    }

    SUBCASE("all decoders reject out-of-range seeks") {
        for (const char *name : {"/tone.flac", "/tone.mp3", "/tone.ogg", "/tone.m4a"}) {
            CAPTURE(name);
            auto spool = Spool::file(std::string(LYREN_TEST_DATA) + name);
            auto opened = open_decoder(*spool);
            REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
            CHECK_FALSE((*opened)->seek(UINT64_MAX / 2));
        }
    }
}

TEST_CASE("Player reports the position after a load failure and Spool reuses persistent disk cache") {
    SUBCASE("seeking during a failed open leaves the position at zero") {
        lyren::Loop loop;
        lyren::net::Http http;
        Player player(loop, http);
        player.on_change = [&] {
            if (player.state() == Player::State::failed) {
                loop.quit();
            }
        };
        const auto guard = loop.after(std::chrono::seconds(2), [&] {
            loop.quit();
        });
        player.open_file("/nonexistent/lyren-missing-audio-file.flac", false);
        player.seek(12.5);
        CHECK(player.position() == 0);
        if (player.state() != Player::State::failed) {
            loop.run();
        }
        loop.cancel(guard);
        CHECK(player.state() == Player::State::failed);
        CHECK(player.position() == doctest::Approx(0.0));
    }

    SUBCASE("mid-stream HTTP failure reports failed with the network error instead of ended") {
        std::ifstream input(LYREN_TEST_DATA "/seek-vbr.mp3", std::ios::binary);
        const std::string mp3{std::istreambuf_iterator<char>(input), {}};
        REQUIRE(mp3.size() > 8192);
        constexpr size_t prefix = 4096;
        lyren::test::Server server([&](std::string_view req) {
            size_t from = 0;
            if (const auto pos = req.find("Range: bytes="); pos != req.npos) {
                const auto start = pos + 13;
                const auto dash = req.find('-', start);
                if (dash != req.npos) {
                    from = static_cast<size_t>(std::stoull(std::string(req.substr(start, dash - start))));
                }
            }
            if (from == 0) {
                return std::format("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-{}/{}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", prefix - 1, mp3.size(),
                                   prefix) +
                       mp3.substr(0, prefix);
            }
            if (from + 256 >= mp3.size()) {
                const size_t len = mp3.size() - from;
                return std::format("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes {}-{}/{}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", from, mp3.size() - 1,
                                   mp3.size(), len) +
                       mp3.substr(from, len);
            }
            return std::string("HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        });
        lyren::Loop loop;
        lyren::net::Http http;
        Player player(loop, http);
        player.set_volume(0.f);
        player.on_change = [&] {
            if (player.state() == Player::State::failed || player.state() == Player::State::ended) {
                loop.quit();
            }
        };
        const auto guard = loop.after(std::chrono::seconds(2), [&] {
            loop.quit();
        });
        player.open_url(server.url(), true);
        if (player.state() != Player::State::failed && player.state() != Player::State::ended) {
            loop.run();
        }
        loop.cancel(guard);
        if (player.state() == Player::State::failed && player.error() == "PipeWire is not running") {
            return;
        }
        CHECK(player.state() == Player::State::failed);
        CHECK(player.error().contains("403"));
        player.stop();
    }

    SUBCASE("Spool caches completed streams on disk and evicts oldest entries above limit") {
        lyren::test::TempDir dir;
        lyren::test::ScopedEnv cache_home("XDG_CACHE_HOME", dir.path.c_str());
        struct RestoreCache {
            uint64_t limit = Spool::cache_limit();
            ~RestoreCache() {
                Spool::set_cache_limit(limit);
            }
        } restore;
        std::ifstream input(LYREN_TEST_DATA "/tone.mp3", std::ios::binary);
        const std::string audio_bytes{std::istreambuf_iterator<char>(input), {}};
        REQUIRE(audio_bytes.size() > 1024);

        std::atomic<int> hits{0};
        lyren::test::Server server([&](std::string_view) {
            ++hits;
            return lyren::test::ok(audio_bytes);
        });

        Spool::set_cache_limit(static_cast<uint64_t>(audio_bytes.size()) * 2);
        lyren::net::Http http;
        auto fetch_all = [&](std::string key) {
            auto spool = Spool::url(http, server.url() + "/track.mp3", std::move(key));
            std::string out(audio_bytes.size(), '\0');
            REQUIRE(spool->read_exact(0, out.data(), out.size()));
            CHECK(out == audio_bytes);
            return spool;
        };

        auto s1 = fetch_all("test:cache:song-1");
        CHECK(hits == 1);
        CHECK_FALSE(s1->cache_hit());
        // A replay also reuses the bytes while the worker is still publishing them.
        auto s1_again = fetch_all("test:cache:song-1");
        CHECK(hits == 1);
        CHECK(s1_again->cache_hit());

        // Shrink budget to hold only 1 file and cache song-2, evicting song-1.
        Spool::set_cache_limit(static_cast<uint64_t>(audio_bytes.size()) + 512);
        fetch_all("test:cache:song-2");
        CHECK(hits == 2);
        auto s2_again = fetch_all("test:cache:song-2");
        CHECK(hits == 2);
        CHECK(s2_again->cache_hit());
        const auto cache = lyren::paths::cache_dir() / "audio";
        const auto first = cache / lyren::crypto::md5_hex("test:cache:song-1"), second = cache / lyren::crypto::md5_hex("test:cache:song-2");
        const auto evicted = [&] {
            return std::filesystem::exists(second) && !std::filesystem::exists(first);
        };
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!evicted() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(evicted());
        CHECK(Spool::cache_stats().total >= audio_bytes.size());
        CHECK(Spool::clear_cache() >= audio_bytes.size());
        CHECK(Spool::cache_stats().total == 0);
        fetch_all("test:cache:song-1");
        CHECK(hits == 3);
        Spool::set_cache_limit(0);
    }

    SUBCASE("pinned cache entries survive LRU eviction and default clear_cache and reopen offline") {
        lyren::test::TempDir dir;
        lyren::test::ScopedEnv cache_home("XDG_CACHE_HOME", dir.path.c_str());
        struct RestorePinCache {
            uint64_t limit = Spool::cache_limit();
            ~RestorePinCache() {
                Spool::set_pinned_hashes({});
                Spool::clear_cache(true);
                Spool::set_cache_limit(limit);
            }
        } restore;
        std::ifstream input(LYREN_TEST_DATA "/tone.mp3", std::ios::binary);
        const std::string audio_bytes{std::istreambuf_iterator<char>(input), {}};
        REQUIRE(audio_bytes.size() > 1024);

        lyren::test::Server server([&](std::string_view) {
            return lyren::test::ok(audio_bytes);
        });

        const std::string pin_hash = Spool::cache_hash("pin:song-1");
        Spool::set_pinned_hashes({pin_hash});
        // Budget smaller than 2 files: unpinned song-2 must be evicted when song-3 arrives, while pinned song-1 stays.
        Spool::set_cache_limit(static_cast<uint64_t>(audio_bytes.size()) + 512);
        lyren::net::Http http;
        auto fetch = [&](std::string k) {
            auto s = Spool::url(http, server.url() + "/track.mp3", std::move(k));
            std::string out(audio_bytes.size(), '\0');
            REQUIRE(s->read_exact(0, out.data(), out.size()));
            CHECK(out == audio_bytes);
            return s;
        };
        fetch("pin:song-1");
        fetch("unpin:song-2");
        fetch("unpin:song-3");

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        const std::string unpin2_hash = Spool::cache_hash("unpin:song-2");
        const std::string unpin3_hash = Spool::cache_hash("unpin:song-3");
        while (!(Spool::is_hash_cached(pin_hash) && Spool::is_hash_cached(unpin3_hash) && !Spool::is_hash_cached(unpin2_hash)) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(Spool::is_hash_cached(pin_hash));
        CHECK_FALSE(Spool::is_hash_cached(unpin2_hash));
        CHECK(Spool::cache_stats().pinned >= audio_bytes.size());

        // Keep one offline write and one ordinary write pending across a clear.
        std::promise<void> blocked, resume;
        auto ready = blocked.get_future();
        Spool::update_cache(Spool::CacheAction::inspect, [start = std::move(blocked), wait = resume.get_future()](Spool::CacheStats) mutable {
            start.set_value();
            wait.wait();
        });
        REQUIRE(ready.wait_for(std::chrono::seconds(3)) == std::future_status::ready);
        const auto extra = Spool::cache_hash("pin:song-4");
        Spool::update_pinned_hash({}, extra);
        fetch("pin:song-4");
        fetch("unpin:song-5");
        std::promise<Spool::CacheStats> cleared;
        auto result = cleared.get_future();
        Spool::update_cache(Spool::CacheAction::clear_unpinned, [done = std::move(cleared)](Spool::CacheStats stats) mutable {
            done.set_value(stats);
        });
        resume.set_value();
        REQUIRE(result.wait_for(std::chrono::seconds(3)) == std::future_status::ready);
        const auto remaining = result.get();
        CHECK(remaining.total == 2 * audio_bytes.size());
        CHECK(remaining.pinned == remaining.total);
        CHECK(Spool::is_hash_cached(extra));
        CHECK_FALSE(Spool::is_hash_cached(Spool::cache_hash("unpin:song-5")));
        CHECK(Spool::is_hash_cached(pin_hash));
        CHECK_FALSE(Spool::is_hash_cached(unpin3_hash));

        // Offline playback opens the pinned file directly by hash.
        auto offline = Spool::cached_file(pin_hash);
        REQUIRE(offline != nullptr);
        std::string off_bytes(audio_bytes.size(), '\0');
        REQUIRE(offline->read_exact(0, off_bytes.data(), off_bytes.size()));
        CHECK(off_bytes == audio_bytes);
    }
}

TEST_CASE("MicroRamp applies smooth anti-pop fade-in, fade-out, and reversal without step jumps") {
    MicroRamp ramp;
    ramp.configure(48000, 10); // 480 frames
    REQUIRE(ramp.step == doctest::Approx(1.f / 480.f));
    ramp.value = 0.f;

    // Fade in across 600 stereo frames: ramps monotonically over the first 480 frames, then stays unity.
    std::vector<float> buf(600 * 2, 1.f);
    CHECK(ramp.apply(buf.data(), 600, 2, 1.f));
    CHECK(ramp.value == doctest::Approx(1.f));
    CHECK(buf[0] == doctest::Approx(1.f / 480.f));
    CHECK(buf[1] == buf[0]);
    CHECK(buf[239 * 2] == doctest::Approx(240.f / 480.f));
    for (size_t i = 1; i < 480; ++i) {
        CHECK(buf[i * 2] >= buf[(i - 1) * 2]);
    }
    CHECK(buf[479 * 2] == doctest::Approx(1.f));
    CHECK(buf[599 * 2] == doctest::Approx(1.f));

    // Partial fade out across 240 frames leaves ramp halfway without zeroing remaining samples prematurely.
    std::vector<float> half(240 * 2, 1.f);
    CHECK(ramp.fade_out(half.data(), 240, 2) == 240);
    CHECK(ramp.value == doctest::Approx(0.5f).epsilon(0.01));
    CHECK(half.back() == doctest::Approx(0.5f).epsilon(0.01));

    // Reversing back to fade-in continues smoothly from ~0.5 rather than jumping to 0.
    std::vector<float> rev(300 * 2, 1.f);
    CHECK(ramp.apply(rev.data(), 300, 2, 1.f));
    CHECK(rev[0] > 0.49f);
    CHECK(rev[0] < 0.52f);
    CHECK(ramp.value == doctest::Approx(1.f));

    // Complete fade out zeroes the terminal frame and reports exact frame count.
    std::vector<float> out(600 * 2, 1.f);
    const size_t used = ramp.fade_out(out.data(), 600, 2);
    CHECK(used == 480);
    CHECK(ramp.value == 0.f);
    CHECK(out[(used - 1) * 2] == 0.f);
    CHECK(out[(used - 1) * 2 + 1] == 0.f);
}

TEST_CASE("Player gapless splicing transitions cleanly, cancels on clear_next, and recovers on seek") {
    lyren::Loop loop;
    lyren::net::Http http;
    Player player(loop, http);
    player.set_volume(0.f);

    auto run_until = [&](auto pred, std::chrono::milliseconds limit = std::chrono::milliseconds(4000)) {
        return wait_until(loop, player, std::move(pred), limit);
    };

    SUBCASE("same-format queued track splices seamlessly and invokes on_gapless_advance") {
        int advances = 0;
        player.on_gapless_advance = [&] {
            ++advances;
            loop.quit();
        };
        player.open_file(LYREN_TEST_DATA "/tone.flac", true);
        REQUIRE(run_until([&] {
            return player.state() == Player::State::playing || player.state() == Player::State::failed;
        }));
        if (player.state() == Player::State::failed && player.error() == "PipeWire is not running") {
            return;
        }
        REQUIRE(player.state() == Player::State::playing);
        player.queue_next({.spool = Spool::file(LYREN_TEST_DATA "/tone.flac"), .gain = 0.8f});
        REQUIRE(run_until([&] {
            return advances > 0 || player.state() == Player::State::ended || player.state() == Player::State::failed;
        }));
        CHECK(advances == 1);
        CHECK(player.state() == Player::State::playing);
        player.stop();
    }

    SUBCASE("clear_next cancels an already-queued or spliced boundary so track A ends cleanly") {
        int advances = 0;
        player.on_gapless_advance = [&] {
            ++advances;
        };
        player.open_file(LYREN_TEST_DATA "/tone.flac", true);
        REQUIRE(run_until([&] {
            return player.state() == Player::State::playing || player.state() == Player::State::failed;
        }));
        if (player.state() == Player::State::failed && player.error() == "PipeWire is not running") {
            return;
        }
        REQUIRE(player.state() == Player::State::playing);
        player.queue_next({.spool = Spool::file(LYREN_TEST_DATA "/tone.flac"), .gain = 1.f});
        // Give the decoder thread a moment to read through the 1 s file and splice the next track into the ring.
        const auto wait_splice = loop.after(std::chrono::milliseconds(150), [&] {
            loop.quit();
        });
        loop.run();
        loop.cancel(wait_splice);
        player.clear_next();
        REQUIRE(run_until([&] {
            return player.state() == Player::State::ended || player.state() == Player::State::failed;
        }));
        CHECK(player.state() == Player::State::ended);
        CHECK(advances == 0);
        player.stop();
    }

    SUBCASE("seek after splicing reopens the audible track, cancels the boundary, and plays to end") {
        int advances = 0;
        bool seeked = false;
        player.on_gapless_advance = [&] {
            ++advances;
        };
        player.on_seeked = [&](double) {
            seeked = true;
            loop.quit();
        };
        player.open_file(LYREN_TEST_DATA "/tone.flac", true);
        REQUIRE(run_until([&] {
            return player.state() == Player::State::playing || player.state() == Player::State::failed;
        }));
        if (player.state() == Player::State::failed && player.error() == "PipeWire is not running") {
            return;
        }
        REQUIRE(player.state() == Player::State::playing);
        player.queue_next({.spool = Spool::file(LYREN_TEST_DATA "/tone.flac"), .gain = 1.f});
        const auto wait_splice = loop.after(std::chrono::milliseconds(400), [&] {
            loop.quit();
        });
        loop.run();
        loop.cancel(wait_splice);
        SUBCASE("direct seek") {
            player.seek(0.2);
        }
        SUBCASE("seek immediately after invalidating the queue") {
            player.clear_next();
            player.seek(0.2);
        }
        REQUIRE(run_until([&] {
            return seeked || player.state() == Player::State::failed;
        }));
        CHECK(seeked);
        REQUIRE(run_until([&] {
            return player.state() == Player::State::ended || player.state() == Player::State::failed;
        }));
        CHECK(player.state() == Player::State::ended);
        CHECK(advances == 0);
        player.stop();
    }

    SUBCASE("crossfade transitions early, clear_next preserves full tail, and post-EOF speed change stays synced") {
        lyren::test::TempDir wav_dir;
        auto write_tone_wav = [&](const std::filesystem::path &path, float hz, size_t total_frames) {
            constexpr uint32_t rate = 48000;
            constexpr uint16_t ch = 2, bits = 16, align = ch * (bits / 8);
            const uint32_t data_bytes = static_cast<uint32_t>(total_frames * align);
            std::string b = "RIFF";
            auto u16 = [&](uint16_t v) {
                b.push_back(static_cast<char>(v & 0xff));
                b.push_back(static_cast<char>((v >> 8) & 0xff));
            };
            auto u32 = [&](uint32_t v) {
                for (int i = 0; i < 4; ++i) {
                    b.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
                }
            };
            u32(36 + data_bytes);
            b += "WAVEfmt ";
            u32(16);
            u16(1);
            u16(ch);
            u32(rate);
            u32(rate * align);
            u16(align);
            u16(bits);
            b += "data";
            u32(data_bytes);
            for (size_t i = 0; i < total_frames; ++i) {
                const float s = 0.35f * std::sin(6.2831853f * hz * static_cast<float>(i) / static_cast<float>(rate));
                const auto v = static_cast<uint16_t>(static_cast<int16_t>(std::lround(s * 32767.f)));
                u16(v);
                u16(v);
            }
            std::ofstream(path, std::ios::binary) << b;
        };
        const auto wav_a = wav_dir.path / "a.wav";
        const auto wav_b = wav_dir.path / "b.wav";
        write_tone_wav(wav_a, 440.f, 48000 * 3 / 2); // 1.5 s
        write_tone_wav(wav_b, 880.f, 48000 * 3 / 2); // 1.5 s

        int advances = 0;
        player.on_gapless_advance = [&] {
            ++advances;
            loop.quit();
        };
        player.set_eq({.enabled = true, .preamp = -1.f, .bands = {3.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, -2.f}});
        for (const auto &dev : player.devices()) {
            CHECK_FALSE(dev.name.empty());
            CHECK_FALSE(dev.description.empty());
        }

        // Crossfade starts before track A ends and completes both tracks cleanly.
        const auto cf_start_time = std::chrono::steady_clock::now();
        player.open_file(wav_a.string(), true);
        REQUIRE(run_until([&] {
            return player.state() == Player::State::playing || player.state() == Player::State::failed;
        }));
        if (player.state() == Player::State::failed && player.error() == "PipeWire is not running") {
            return;
        }
        REQUIRE(player.state() == Player::State::playing);
        player.queue_next({.spool = Spool::file(wav_b.string()), .gain = 0.9f, .crossfade_seconds = 0.4f});
        REQUIRE(run_until([&] {
            return advances > 0 || player.state() == Player::State::ended || player.state() == Player::State::failed;
        }));
        const double advance_elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - cf_start_time).count();
        CHECK(advances == 1);
        CHECK(player.state() == Player::State::playing);
        CHECK(advance_elapsed < 1.45); // transitioned at ~1.1 s, before A's 1.5 s EOF

        // Speed change after EOF + seek(0) stays synchronized and finishes cleanly.
        player.set_speed(2.0f);
        CHECK(player.speed() == doctest::Approx(2.0f));
        REQUIRE(run_until([&] {
            return player.state() == Player::State::ended || player.state() == Player::State::failed;
        }));
        CHECK(player.state() == Player::State::ended);

        player.set_speed(1.5f);
        bool seeked = false;
        player.on_seeked = [&](double) {
            seeked = true;
            loop.quit();
        };
        player.seek(0.0);
        REQUIRE(run_until([&] {
            return seeked || player.state() == Player::State::failed;
        }));
        player.play();
        REQUIRE(run_until([&] {
            return player.state() == Player::State::ended || player.state() == Player::State::failed;
        }));
        CHECK(player.state() == Player::State::ended);

        // Cancelling a pre-spliced crossfade restores track A to play through to its true 1.5 s EOF (not truncated at cf_start).
        player.set_speed(1.0f);
        advances = 0;
        const auto cancel_start = std::chrono::steady_clock::now();
        player.open_file(wav_a.string(), true);
        REQUIRE(run_until([&] {
            return player.state() == Player::State::playing || player.state() == Player::State::failed;
        }));
        player.queue_next({.spool = Spool::file(wav_b.string()), .gain = 1.f, .crossfade_seconds = 0.5f});
        const auto wait_splice = loop.after(std::chrono::milliseconds(400), [&] {
            loop.quit();
        });
        loop.run();
        loop.cancel(wait_splice);
        player.clear_next();
        REQUIRE(run_until([&] {
            return player.state() == Player::State::ended || player.state() == Player::State::failed;
        }));
        const double cancel_elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - cancel_start).count();
        CHECK(player.state() == Player::State::ended);
        CHECK(advances == 0);
        CHECK(cancel_elapsed >= 1.25); // played past the 1.0 s crossfade point to A's true 1.5 s EOF
        player.stop();
    }

    SUBCASE("set_speed after splicing cancels next track cleanly and finishes track A without advancing") {
        int advances = 0;
        player.on_gapless_advance = [&] {
            ++advances;
        };
        player.open_file(LYREN_TEST_DATA "/tone.flac", true);
        REQUIRE(run_until([&] {
            return player.state() == Player::State::playing || player.state() == Player::State::failed;
        }));
        if (player.state() == Player::State::failed && player.error() == "PipeWire is not running") {
            return;
        }
        REQUIRE(player.state() == Player::State::playing);
        player.queue_next({.spool = Spool::file(LYREN_TEST_DATA "/tone.flac"), .gain = 1.f});
        const auto wait_splice = loop.after(std::chrono::milliseconds(400), [&] {
            loop.quit();
        });
        loop.run();
        loop.cancel(wait_splice);
        player.set_speed(1.5f);
        REQUIRE(run_until([&] {
            return player.state() == Player::State::ended || player.state() == Player::State::failed;
        }));
        CHECK(player.state() == Player::State::ended);
        CHECK(advances == 0);
        player.set_speed(1.0f);
        player.stop();
    }
}

TEST_CASE("Opus decoder handles 48 kHz output, pre-skip, EOS seeking, chaining, and truncation") {
    auto spool = Spool::file(LYREN_TEST_DATA "/tone.opus");
    auto opened = open_decoder(*spool);
    REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
    auto &d = *opened;
    CHECK(d->codec == "opus");
    CHECK(d->format == Format{48000, 2});
    CHECK(std::abs(static_cast<double>(d->length) - 48000.0) < 2400.0);

    const auto all = decode_all(*d);
    const size_t frames = all.size() / 2;
    REQUIRE(frames == d->length);
    float peak_l = 0, peak_r = 0;
    for (size_t i = 0; i < frames; ++i) {
        peak_l = std::max(peak_l, std::abs(all[i * 2]));
        peak_r = std::max(peak_r, std::abs(all[i * 2 + 1]));
    }
    CHECK(peak_l == doctest::Approx(0.5).epsilon(0.15));
    CHECK(peak_r == doctest::Approx(0.25).epsilon(0.15));

    // Seek mid-stream, near start, near EOS, and back to 0.
    for (uint64_t target : {24000ull, 4000ull, frames > 2600 ? frames - 2500 : 0ull, 0ull}) {
        CAPTURE(target);
        REQUIRE(d->seek(target));
        const size_t want = std::min<size_t>(2048, frames - target);
        std::vector<float> buf(want * 2);
        REQUIRE(d->read(buf.data(), want) == want);
        CHECK(max_diff(buf.data(), all.data() + target * 2, want * 2) <= 2e-3f);
    }
    CHECK_FALSE(d->seek(d->length + 1));

    // Chained Ogg Opus streams with distinct serialnos report total length, seek across segments, and rewind cleanly.
    lyren::test::TempDir dir;
    std::ifstream input(LYREN_TEST_DATA "/tone.opus", std::ios::binary);
    const std::string single{std::istreambuf_iterator<char>(input), {}};
    REQUIRE(single.size() > 2048);
    auto reserialize_ogg = [](std::string bytes, uint32_t new_serial) {
        size_t pos = 0;
        while (pos + 27 <= bytes.size() && std::string_view(bytes).substr(pos, 4) == "OggS") {
            const uint8_t nseg = static_cast<uint8_t>(bytes[pos + 26]);
            if (pos + 27 + nseg > bytes.size()) {
                break;
            }
            size_t body_len = 0;
            for (size_t i = 0; i < nseg; ++i) {
                body_len += static_cast<uint8_t>(bytes[pos + 27 + i]);
            }
            const size_t header_len = 27 + nseg;
            if (pos + header_len + body_len > bytes.size()) {
                break;
            }
            bytes[pos + 14] = static_cast<char>(new_serial & 0xffu);
            bytes[pos + 15] = static_cast<char>((new_serial >> 8) & 0xffu);
            bytes[pos + 16] = static_cast<char>((new_serial >> 16) & 0xffu);
            bytes[pos + 17] = static_cast<char>((new_serial >> 24) & 0xffu);
            ogg_page og{};
            og.header = reinterpret_cast<unsigned char *>(bytes.data() + pos);
            og.header_len = static_cast<long>(header_len);
            og.body = reinterpret_cast<unsigned char *>(bytes.data() + pos + header_len);
            og.body_len = static_cast<long>(body_len);
            ogg_page_checksum_set(&og);
            pos += header_len + body_len;
        }
        return bytes;
    };
    {
        const auto chained_path = dir.path / "chained.opus";
        const std::string seg1 = reserialize_ogg(single, 0x11112222u);
        const std::string seg2 = reserialize_ogg(single, 0x33334444u);
        std::ofstream(chained_path, std::ios::binary) << seg1 << seg2;
        auto cs = Spool::file(chained_path.string());
        auto cd_r = open_decoder(*cs);
        REQUIRE_MESSAGE(cd_r, (cd_r ? std::string{} : cd_r.error()));
        auto &cd = *cd_r;
        CHECK(cd->length == frames * 2);

        const auto samples = decode_all(*cd);
        CHECK(cd->error.empty());
        CHECK(samples.size() == frames * 2 * 2);

        // Seek into the second logical stream, verify exact remaining count, then rewind back to segment 0.
        const uint64_t seg2_mid = frames + frames / 2;
        REQUIRE(cd->seek(seg2_mid));
        const auto tail = decode_all(*cd);
        CHECK(cd->error.empty());
        CHECK(tail.size() / 2 == frames * 2 - seg2_mid);

        REQUIRE(cd->seek(0));
        const auto rewound = decode_all(*cd);
        CHECK(cd->error.empty());
        CHECK(rewound.size() == frames * 2 * 2);
    }
    // Opus seek across a multi-page continued packet (120 ms packet spanning pages) must not lose the continued packet.
    {
        auto encode_ogg_opus = [&](int channels, uint8_t family, int streams, int coupled, const unsigned char *map, const std::vector<std::vector<float>> &packets_pcm,
                                   int flush_fill) {
            int err = OPUS_OK;
            OpusMSEncoder *enc = opus_multistream_encoder_create(48000, channels, streams, coupled, map, OPUS_APPLICATION_AUDIO, &err);
            REQUIRE(enc != nullptr);
            REQUIRE(err == OPUS_OK);
            opus_multistream_encoder_ctl(enc, OPUS_SET_BITRATE(channels * 64000));
            opus_int32 lookahead = 0;
            opus_multistream_encoder_ctl(enc, OPUS_GET_LOOKAHEAD(&lookahead));

            ogg_stream_state os{};
            ogg_stream_init(&os, 0x55aa1234);
            std::string out;
            auto drain_pages = [&](bool force_flush) {
                ogg_page og{};
                while (force_flush ? ogg_stream_flush(&os, &og) : ogg_stream_pageout(&os, &og)) {
                    out.append(reinterpret_cast<const char *>(og.header), static_cast<size_t>(og.header_len));
                    out.append(reinterpret_cast<const char *>(og.body), static_cast<size_t>(og.body_len));
                }
            };

            std::vector<unsigned char> head(family == 0 ? 19 : 21 + static_cast<size_t>(channels), 0);
            std::memcpy(head.data(), "OpusHead", 8);
            head[8] = 1;
            head[9] = static_cast<unsigned char>(channels);
            head[10] = static_cast<unsigned char>(lookahead & 0xff);
            head[11] = static_cast<unsigned char>((lookahead >> 8) & 0xff);
            head[12] = 0x80;
            head[13] = 0xbb; // 48000 LE
            head[18] = family;
            if (family == 1) {
                head[19] = static_cast<unsigned char>(streams);
                head[20] = static_cast<unsigned char>(coupled);
                std::memcpy(head.data() + 21, map, static_cast<size_t>(channels));
            }
            ogg_packet op{};
            op.packet = head.data();
            op.bytes = static_cast<long>(head.size());
            op.b_o_s = 1;
            op.packetno = 0;
            ogg_stream_packetin(&os, &op);
            drain_pages(true);

            std::array<unsigned char, 16> tags{'O', 'p', 'u', 's', 'T', 'a', 'g', 's', 0, 0, 0, 0, 0, 0, 0, 0};
            op = {};
            op.packet = tags.data();
            op.bytes = static_cast<long>(tags.size());
            op.packetno = 1;
            ogg_stream_packetin(&os, &op);
            drain_pages(true);

            int64_t granule = 0;
            std::vector<unsigned char> encoded(4096);
            for (size_t idx = 0; idx < packets_pcm.size(); ++idx) {
                const int frame_size = static_cast<int>(packets_pcm[idx].size() / static_cast<size_t>(channels));
                const int nb = opus_multistream_encode_float(enc, packets_pcm[idx].data(), frame_size, encoded.data(), static_cast<opus_int32>(encoded.size()));
                REQUIRE(nb > 0);
                granule += frame_size;
                op = {};
                op.packet = encoded.data();
                op.bytes = nb;
                op.granulepos = granule;
                op.e_o_s = (idx + 1 == packets_pcm.size()) ? 1 : 0;
                op.packetno = static_cast<int64_t>(2 + idx);
                ogg_stream_packetin(&os, &op);
                if (flush_fill > 0) {
                    ogg_page og{};
                    while (ogg_stream_flush_fill(&os, &og, flush_fill)) {
                        out.append(reinterpret_cast<const char *>(og.header), static_cast<size_t>(og.header_len));
                        out.append(reinterpret_cast<const char *>(og.body), static_cast<size_t>(og.body_len));
                    }
                } else {
                    drain_pages(false);
                }
            }
            drain_pages(true);
            ogg_stream_clear(&os);
            opus_multistream_encoder_destroy(enc);
            return out;
        };

        // 1) Multi-page continued 120 ms (5760-frame) packet between two 20 ms (960-frame) packets.
        auto make_mono = [](size_t n, float hz) {
            std::vector<float> pcm(n);
            for (size_t i = 0; i < n; ++i) {
                pcm[i] = 0.4f * std::sin(6.2831853f * hz * static_cast<float>(i) / 48000.f);
            }
            return pcm;
        };
        const unsigned char mono_map[1] = {0};
        const std::string cont_bytes = encode_ogg_opus(1, 0, 1, 0, mono_map, {make_mono(960, 440.f), make_mono(5760, 660.f), make_mono(960, 880.f)}, 300);
        const auto cont_path = dir.path / "continued.opus";
        std::ofstream(cont_path, std::ios::binary) << cont_bytes;
        auto cs = Spool::file(cont_path.string());
        auto cd_r = open_decoder(*cs);
        REQUIRE_MESSAGE(cd_r, (cd_r ? std::string{} : cd_r.error()));
        auto &cd = *cd_r;
        const auto full = decode_all(*cd);
        REQUIRE(cd->error.empty());
        REQUIRE(full.size() == cd->length);
        REQUIRE(full.size() > 6000);
        REQUIRE(cd->seek(4800));
        const auto rest = decode_all(*cd);
        CHECK(cd->error.empty());
        CHECK(rest.size() == full.size() - 4800);

        // 2) 5.1 (family 1) Opus Vorbis order [FL, FC, FR, RL, RR, LFE] remaps to SMPTE [FL, FR, FC, LFE, RL, RR].
        const unsigned char map51[6] = {0, 4, 1, 2, 3, 5}; // standard 5.1 (4 streams, 2 coupled)
        std::vector<std::vector<float>> pkts51;
        for (int p = 0; p < 6; ++p) {
            std::vector<float> pcm(960 * 6, 0.f);
            for (size_t i = 0; i < 960; ++i) {
                const float s = 0.5f * std::sin(6.2831853f * 440.f * static_cast<float>(p * 960 + i) / 48000.f);
                pcm[i * 6 + 1] = s; // Vorbis ch 1 = Front Center -> must decode to SMPTE ch 2 (FC), NOT ch 1 (FR)
            }
            pkts51.push_back(std::move(pcm));
        }
        const std::string surround_bytes = encode_ogg_opus(6, 1, 4, 2, map51, pkts51, 0);
        const auto s_path = dir.path / "surround51.opus";
        std::ofstream(s_path, std::ios::binary) << surround_bytes;
        auto ss = Spool::file(s_path.string());
        auto sd_r = open_decoder(*ss);
        REQUIRE_MESSAGE(sd_r, (sd_r ? std::string{} : sd_r.error()));
        auto &sd = *sd_r;
        CHECK(sd->format == Format{48000, 6, 0});
        const auto spcm = decode_all(*sd);
        REQUIRE(spcm.size() >= 2000 * 6);
        float peak_fr = 0.f, peak_fc = 0.f;
        for (size_t i = 500; i < spcm.size() / 6; ++i) {
            peak_fr = std::max(peak_fr, std::abs(spcm[i * 6 + 1]));
            peak_fc = std::max(peak_fc, std::abs(spcm[i * 6 + 2]));
        }
        CHECK(peak_fc > 0.25f);
        CHECK(peak_fr < 0.05f);
    }
    {
        const auto trunc_path = dir.path / "trunc.opus";
        std::ofstream(trunc_path, std::ios::binary).write(single.data(), static_cast<std::streamsize>(single.size() * 2 / 3));
        auto ts = Spool::file(trunc_path.string());
        auto td_r = open_decoder(*ts);
        REQUIRE_MESSAGE(td_r, (td_r ? std::string{} : td_r.error()));
        auto &td = *td_r;
        const auto samples = decode_all(*td);
        CHECK(samples.size() / 2 < frames);
        CHECK_FALSE(td->error.empty());
    }
}

TEST_CASE("WAV decoder supports PCM, IEEE float, extensible, and RF64, seeks exactly, and detects truncation") {
    lyren::test::TempDir dir;
    auto push_u16 = [](std::string &b, uint16_t v) {
        b.push_back(static_cast<char>(v & 0xff));
        b.push_back(static_cast<char>((v >> 8) & 0xff));
    };
    auto push_u32 = [](std::string &b, uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            b.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
        }
    };
    auto push_u64 = [&](std::string &b, uint64_t v) {
        push_u32(b, static_cast<uint32_t>(v & 0xffffffffu));
        push_u32(b, static_cast<uint32_t>(v >> 32));
    };

    constexpr uint32_t rate = 44100;
    constexpr size_t total_frames = 256;
    std::vector<float> expected(total_frames * 2);
    for (size_t i = 0; i < total_frames; ++i) {
        expected[i * 2] = 0.5f * std::sin(6.2831853f * 440.f * static_cast<float>(i) / rate);
        expected[i * 2 + 1] = -0.25f * std::cos(6.2831853f * 660.f * static_cast<float>(i) / rate);
    }

    auto make_wav = [&](uint16_t fmt_tag, uint16_t bits, bool extensible, bool rf64) {
        const uint16_t ch = 2;
        const uint16_t align = ch * (bits / 8);
        std::string data;
        data.reserve(total_frames * align);
        for (float s : expected) {
            if (fmt_tag == 1 && bits == 8) {
                data.push_back(static_cast<char>(std::clamp<int>(static_cast<int>(std::lround(s * 128.f)) + 128, 0, 255)));
            } else if (fmt_tag == 1 && bits == 16) {
                push_u16(data, static_cast<uint16_t>(static_cast<int16_t>(std::lround(s * 32767.f))));
            } else if (fmt_tag == 1 && bits == 24) {
                const int32_t v = static_cast<int32_t>(std::lround(s * 8388607.f));
                data.push_back(static_cast<char>(v & 0xff));
                data.push_back(static_cast<char>((v >> 8) & 0xff));
                data.push_back(static_cast<char>((v >> 16) & 0xff));
            } else if (fmt_tag == 1 && bits == 32) {
                push_u32(data, static_cast<uint32_t>(static_cast<int32_t>(std::llround(static_cast<double>(s) * 2147483647.0))));
            } else if (fmt_tag == 3 && bits == 32) {
                push_u32(data, std::bit_cast<uint32_t>(s));
            } else {
                push_u64(data, std::bit_cast<uint64_t>(static_cast<double>(s)));
            }
        }

        std::string fmt;
        push_u16(fmt, extensible ? 0xfffe : fmt_tag);
        push_u16(fmt, ch);
        push_u32(fmt, rate);
        push_u32(fmt, rate * align);
        push_u16(fmt, align);
        push_u16(fmt, bits);
        if (extensible) {
            push_u16(fmt, 22);
            push_u16(fmt, bits);
            push_u32(fmt, 3);
            const std::array<uint8_t, 16> guid{static_cast<uint8_t>(fmt_tag), 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};
            fmt.append(reinterpret_cast<const char *>(guid.data()), guid.size());
        }

        std::string body = "WAVE";
        if (rf64) {
            body += "ds64";
            push_u32(body, 28);
            push_u64(body, 0);
            push_u64(body, data.size());
            push_u64(body, total_frames);
            push_u32(body, 0);
        }
        body += "fmt ";
        push_u32(body, static_cast<uint32_t>(fmt.size()));
        body += fmt;
        body += "data";
        push_u32(body, rf64 ? 0xffffffffu : static_cast<uint32_t>(data.size()));
        body += data;

        std::string out = rf64 ? "RF64" : "RIFF";
        push_u32(out, rf64 ? 0xffffffffu : static_cast<uint32_t>(body.size()));
        out += body;
        return out;
    };

    struct Variant {
        uint16_t tag, bits;
        bool ext, rf64;
        float tol;
    };
    for (auto v : {Variant{1, 8, false, false, 1e-2f}, Variant{1, 16, false, false, 1e-4f}, Variant{1, 24, false, false, 1e-5f}, Variant{1, 32, false, false, 1e-6f},
                   Variant{3, 32, false, false, 1e-6f}, Variant{3, 64, false, false, 1e-6f}, Variant{1, 24, true, false, 1e-5f}, Variant{3, 32, true, true, 1e-6f}}) {
        const auto bytes = make_wav(v.tag, v.bits, v.ext, v.rf64);
        const auto path = dir.path / "test.wav";
        std::ofstream(path, std::ios::binary) << bytes;
        auto spool = Spool::file(path.string());
        auto opened = open_decoder(*spool);
        REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
        auto &d = *opened;
        CHECK(d->codec == "wav");
        CHECK(d->format == Format{rate, 2});
        CHECK(d->length == total_frames);
        const auto decoded = decode_all(*d);
        REQUIRE(decoded.size() == expected.size());
        CHECK(max_diff(decoded.data(), expected.data(), decoded.size()) <= v.tol);
        CHECK(d->error.empty());

        REQUIRE(d->seek(120));
        std::vector<float> slice(64 * 2);
        REQUIRE(d->read(slice.data(), 64) == 64);
        CHECK(max_diff(slice.data(), expected.data() + 120 * 2, slice.size()) <= v.tol);
        CHECK_FALSE(d->seek(total_frames + 1));
    }

    // RF64 with ds64.dataSize == 0 followed by trailing LIST/INFO metadata decodes 0 frames (never reads metadata as PCM).
    {
        std::string body = "WAVE";
        body += "ds64";
        push_u32(body, 28);
        push_u64(body, 0);
        push_u64(body, 0); // explicit 0-byte data chunk
        push_u64(body, 0);
        push_u32(body, 0);
        body += "fmt ";
        push_u32(body, 16);
        push_u16(body, 1);
        push_u16(body, 2);
        push_u32(body, rate);
        push_u32(body, rate * 4);
        push_u16(body, 4);
        push_u16(body, 16);
        body += "data";
        push_u32(body, 0xffffffffu);
        body += "LIST";
        push_u32(body, 16);
        body += "INFOINAM";
        push_u32(body, 4);
        body += "Test";
        std::string rf64_empty = "RF64";
        push_u32(rf64_empty, 0xffffffffu);
        rf64_empty += body;

        const auto p = dir.path / "rf64_zero.wav";
        std::ofstream(p, std::ios::binary) << rf64_empty;
        auto sp = Spool::file(p.string());
        auto opened = open_decoder(*sp);
        REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
        auto &d = *opened;
        CHECK(d->length == 0);
        CHECK(decode_all(*d).empty());
        CHECK(d->error.empty());
    }

    // RF64 ds64 chunk table resolves non-data 64-bit chunk sizes (with odd-byte padding) and preserves non-canonical channel masks.
    {
        std::string body = "WAVE";
        body += "ds64";
        push_u32(body, 28 + 12);
        push_u64(body, 0);
        push_u64(body, 4 * 6 * 2); // 4 frames of 6ch 16-bit PCM
        push_u64(body, 4);
        push_u32(body, 1);
        body += "JUNK";
        push_u64(body, 17); // odd size to test pad byte after ds64 lookup
        body += "JUNK";
        push_u32(body, 0xffffffffu);
        body.append(18, '\0'); // 17 bytes + 1 pad byte
        body += "fmt ";
        push_u32(body, 40);
        push_u16(body, 0xfffe);
        push_u16(body, 6);
        push_u32(body, 48000);
        push_u32(body, 48000 * 12);
        push_u16(body, 12);
        push_u16(body, 16);
        push_u16(body, 22);
        push_u16(body, 16);
        push_u32(body, 0x060fu); // FL|FR|FC|LFE|SL|SR (side speakers, distinct from canonical 0x003f)
        const std::array<uint8_t, 16> pcm_guid{1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};
        body.append(reinterpret_cast<const char *>(pcm_guid.data()), pcm_guid.size());
        body += "data";
        push_u32(body, 0xffffffffu);
        body.append(4 * 6 * 2, '\0');
        std::string rf64_tbl = "RF64";
        push_u32(rf64_tbl, 0xffffffffu);
        rf64_tbl += body;

        const auto p = dir.path / "rf64_table.wav";
        std::ofstream(p, std::ios::binary) << rf64_tbl;
        auto sp = Spool::file(p.string());
        auto opened = open_decoder(*sp);
        REQUIRE_MESSAGE(opened, (opened ? std::string{} : opened.error()));
        auto &d = *opened;
        CHECK(d->format == Format{48000, 6, 0x060fu});
        CHECK(d->format != Format{48000, 6, 0});
        CHECK(d->length == 4);
        CHECK(decode_all(*d).size() == 4 * 6);
    }

    // Truncated WAV declares more data than exists on disk and surfaces an error on read.
    auto trunc = make_wav(1, 16, false, false);
    trunc.resize(trunc.size() - 200);
    const auto tpath = dir.path / "trunc.wav";
    std::ofstream(tpath, std::ios::binary) << trunc;
    auto tspool = Spool::file(tpath.string());
    auto td_r = open_decoder(*tspool);
    REQUIRE_MESSAGE(td_r, (td_r ? std::string{} : td_r.error()));
    auto &td = *td_r;
    CHECK(decode_all(*td).size() < expected.size());
    CHECK_FALSE(td->error.empty());
}

TEST_CASE("10-band biquad EQ bypasses bit-exactly, shapes target bands, and guards Nyquist") {
    constexpr uint32_t rate = 48000;
    constexpr size_t frames = 9600;
    auto make_sine = [](uint32_t fs, float hz, size_t n) {
        std::vector<float> buf(n * 2);
        for (size_t i = 0; i < n; ++i) {
            const float s = 0.25f * std::sin(6.2831853f * hz * static_cast<float>(i) / static_cast<float>(fs));
            buf[i * 2] = s;
            buf[i * 2 + 1] = s;
        }
        return buf;
    };
    auto tail_rms = [](const std::vector<float> &buf) {
        double sum = 0.0;
        const size_t start = buf.size() / 2;
        for (size_t i = start; i < buf.size(); ++i) {
            sum += static_cast<double>(buf[i]) * static_cast<double>(buf[i]);
        }
        return std::sqrt(sum / static_cast<double>(buf.size() - start));
    };

    EqProcessor eq;
    eq.prepare(rate, 2);

    // Disabled EQ is a bit-exact no-op.
    const auto bass_ref = make_sine(rate, 62.f, frames);
    auto bass = bass_ref;
    eq.configure({.enabled = false, .preamp = 6.f, .bands = {12.f, 12.f}});
    CHECK_FALSE(eq.active());
    eq.process(bass.data(), frames);
    CHECK(bass == bass_ref);

    // Switching on during an already audible dry signal ramps up from its previous level.
    eq.configure({.enabled = true, .preamp = 6.f});
    std::array<float, 960> step;
    step.fill(0.25f);
    eq.process(step.data(), step.size() / 2);
    CHECK(step.front() == doctest::Approx(0.25f).epsilon(0.01));
    CHECK(step.back() == doctest::Approx(0.5f).epsilon(0.01));

    // Boosting 62 Hz lifts a 62 Hz tone (~+12 dB -> ~4x) while leaving 4 kHz untouched.
    EqSettings boost{.enabled = true};
    boost.bands[1] = 12.f;
    eq.configure(boost);
    CHECK(eq.active());
    eq.process(bass.data(), frames);
    const double bass_gain_db = 20.0 * std::log10(tail_rms(bass) / tail_rms(bass_ref));
    CHECK(bass_gain_db > 10.5);
    CHECK(bass_gain_db < 13.5);

    auto high_ref = make_sine(rate, 4000.f, frames);
    auto high = high_ref;
    eq.reset();
    eq.process(high.data(), frames);
    const double high_drift_db = std::abs(20.0 * std::log10(tail_rms(high) / tail_rms(high_ref)));
    CHECK(high_drift_db < 0.5);

    // Preamp -6 dB halves amplitude cleanly.
    eq.configure({.enabled = true, .preamp = -6.f});
    eq.reset();
    auto attenuated = bass_ref;
    eq.process(attenuated.data(), frames);
    CHECK(tail_rms(attenuated) / tail_rms(bass_ref) == doctest::Approx(0.5012).epsilon(0.01));

    // At 22050 Hz, the 16 kHz band exceeds Nyquist and must bypass cleanly without instability.
    eq.prepare(22050, 2);
    EqSettings nyq{.enabled = true};
    nyq.bands[9] = 12.f;
    eq.configure(nyq);
    CHECK_FALSE(eq.active());
    auto low_rate = make_sine(22050, 1000.f, 4096);
    const auto low_rate_ref = low_rate;
    eq.process(low_rate.data(), 4096);
    CHECK(low_rate == low_rate_ref);

    // Bypassing clears biquad delay state so re-enabling on silence emits zero residual ringing.
    eq.prepare(rate, 1);
    EqSettings peak1k{.enabled = true};
    peak1k.bands[5] = 12.f;
    eq.configure(peak1k);
    std::vector<float> impulse(64, 0.f);
    impulse[0] = 1.f;
    eq.process(impulse.data(), impulse.size());

    eq.configure({.enabled = false});
    std::vector<float> silence(4800, 0.f); // 100 ms silence while bypassed
    eq.process(silence.data(), silence.size());

    eq.configure(peak1k);
    std::vector<float> after(256, 0.f);
    eq.process(after.data(), after.size());
    CHECK(after[0] == 0.f);
    for (float s : after) {
        CHECK(s == 0.f);
    }
}

TEST_CASE("WSOLA Tempo bypasses at 1x, scales duration accurately, and preserves pitch") {
    constexpr uint32_t rate = 48000;
    constexpr size_t frames = rate * 2; // 2 seconds
    std::vector<float> src(frames * 2);
    for (size_t i = 0; i < frames; ++i) {
        const float phase = 6.2831853f * 440.f * static_cast<float>(i) / static_cast<float>(rate);
        src[i * 2] = 0.5f * std::sin(phase);
        src[i * 2 + 1] = 0.25f * std::sin(phase);
    }

    auto stretch = [&](float speed) {
        Tempo tempo;
        tempo.configure(rate, 2, speed);
        std::vector<float> out;
        std::vector<float> chunk_buf(4096 * 2);
        for (size_t pos = 0; pos < frames; pos += 2048) {
            const size_t n = std::min<size_t>(2048, frames - pos);
            tempo.push(src.data() + pos * 2, n);
            while (const size_t got = tempo.read(chunk_buf.data(), 4096)) {
                out.insert(out.end(), chunk_buf.begin(), chunk_buf.begin() + static_cast<ptrdiff_t>(got * 2));
            }
        }
        tempo.finish();
        while (const size_t got = tempo.read(chunk_buf.data(), 4096)) {
            out.insert(out.end(), chunk_buf.begin(), chunk_buf.begin() + static_cast<ptrdiff_t>(got * 2));
        }
        return out;
    };

    // 1.0x is bit-exact.
    CHECK(stretch(1.0f) == src);

    for (float speed : {0.5f, 1.5f, 2.0f}) {
        CAPTURE(speed);
        const auto out = stretch(speed);
        const size_t out_frames = out.size() / 2;
        const double expected_frames = static_cast<double>(frames) / static_cast<double>(speed);
        CHECK(std::abs(static_cast<double>(out_frames) - expected_frames) < expected_frames * 0.05);

        // Measure pitch in the middle half via upward zero-crossings on left channel: must stay ~440 Hz.
        const size_t start = out_frames / 4;
        const size_t end = out_frames * 3 / 4;
        size_t crossings = 0;
        float peak_l = 0, peak_r = 0;
        for (size_t i = start + 1; i < end; ++i) {
            peak_l = std::max(peak_l, std::abs(out[i * 2]));
            peak_r = std::max(peak_r, std::abs(out[i * 2 + 1]));
            if (out[(i - 1) * 2] <= 0.f && out[i * 2] > 0.f) {
                ++crossings;
            }
        }
        const double hz = static_cast<double>(crossings) * static_cast<double>(rate) / static_cast<double>(end - start);
        CHECK(hz == doctest::Approx(440.0).epsilon(0.03));
        CHECK(peak_l == doctest::Approx(0.5).epsilon(0.1));
        CHECK(peak_r == doctest::Approx(0.25).epsilon(0.1));
    }

    // A clip shorter than one analysis window still occupies its rate-scaled time on the output timeline.
    for (const float speed : {0.5f, 2.f}) {
        Tempo short_clip;
        short_clip.configure(rate, 2, speed);
        short_clip.push(src.data(), 732);
        short_clip.mark_boundary(1, 1.f);
        short_clip.finish();
        std::array<float, 4096> out;
        CHECK(short_clip.read(out.data(), out.size() / 2) == static_cast<size_t>(732 / speed));
        CHECK(short_clip.boundary_ready());
        CHECK(short_clip.available() == 0);
    }

    // finish() synthesizes incomplete trailing windows and trims to the rate-scaled duration instead of dropping tail audio.
    {
        Tempo tail_tempo;
        tail_tempo.configure(rate, 2, 2.0f);
        std::vector<float> clip(2400 * 2, 0.f);
        for (size_t i = 1920; i < 2400; ++i) {
            const float s = 0.5f * std::sin(6.2831853f * 440.f * static_cast<float>(i) / static_cast<float>(rate));
            clip[i * 2] = s;
            clip[i * 2 + 1] = s;
        }
        tail_tempo.push(clip.data(), 2400);
        tail_tempo.finish();
        std::vector<float> out(4096 * 2);
        const size_t got = tail_tempo.read(out.data(), 4096);
        CHECK(got == 1200);
        float peak = 0.f;
        for (size_t i = 0; i < got * 2; ++i) {
            peak = std::max(peak, std::abs(out[i]));
        }
        CHECK(peak > 0.05f);
    }

    // Track boundaries pushed through WSOLA emerge at the exact stretched output frame rather than prematurely during lookahead.
    {
        Tempo bnd_tempo;
        bnd_tempo.configure(rate, 2, 2.0f);
        const size_t a_frames = 48000;
        const size_t b_frames = 48000;
        std::vector<float> out_buf(4096 * 2);
        size_t before_boundary = 0;
        bool saw_boundary = false;

        auto drain = [&] {
            for (;;) {
                if (bnd_tempo.boundary_ready()) {
                    const auto b = bnd_tempo.pop_boundary();
                    REQUIRE(b);
                    CHECK(b->generation == 42);
                    CHECK(b->gain == doctest::Approx(0.75f));
                    saw_boundary = true;
                }
                const size_t n = bnd_tempo.read(out_buf.data(), 4096);
                if (n == 0) {
                    break;
                }
                if (!saw_boundary) {
                    before_boundary += n;
                }
            }
        };

        bnd_tempo.push(src.data(), a_frames);
        bnd_tempo.mark_boundary(42, 0.75f);
        CHECK(bnd_tempo.has_boundary(42));
        CHECK_FALSE(bnd_tempo.has_boundary(99));
        drain();
        CHECK_FALSE(saw_boundary); // track A's WSOLA lookahead tail has not finished emerging yet
        CHECK(bnd_tempo.has_boundary(42));
        bnd_tempo.push(src.data() + a_frames * 2, b_frames);
        bnd_tempo.finish();
        drain();
        CHECK(saw_boundary);
        CHECK_FALSE(bnd_tempo.has_boundary(42));
        CHECK(before_boundary == a_frames / 2);
    }
}

TEST_CASE("Player exclusive mode releases on pause, supports paused seek, and falls back when sink is busy") {
    lyren::Loop loop;
    lyren::net::Http http;
    Player player(loop, http);
    player.set_volume(0.f);
    player.set_output("", false, true);
    CHECK(player.exclusive_state() == ExclusiveState::standby);

    auto wait = [&](auto pred, std::chrono::milliseconds limit = std::chrono::milliseconds(4000)) {
        return wait_until(loop, player, std::move(pred), limit);
    };

    // Opening paused keeps the exclusive stream unreleased, and seeking while paused still completes.
    player.open_file(LYREN_TEST_DATA "/tone.flac", false);
    REQUIRE(wait([&] {
        return player.state() == Player::State::paused || player.state() == Player::State::failed;
    }));
    if (player.state() == Player::State::failed && player.error() == "PipeWire is not running") {
        return;
    }
    REQUIRE(player.state() == Player::State::paused);
    CHECK(player.exclusive_state() == ExclusiveState::standby);

    bool seeked = false;
    player.on_seeked = [&](double) {
        seeked = true;
        loop.quit();
    };
    player.seek(0.2);
    REQUIRE(wait([&] {
        return seeked || player.state() == Player::State::failed;
    }));
    CHECK(seeked);
    CHECK(player.exclusive_state() == ExclusiveState::standby);

    // Playing opens the stream, pausing releases it back to standby, and resuming plays cleanly to EOF.
    player.play();
    REQUIRE(wait([&] {
        return player.graph_rate() > 0 || player.state() == Player::State::ended || player.state() == Player::State::failed;
    }));
    REQUIRE(player.state() != Player::State::failed);
    if (player.state() == Player::State::playing) {
        player.pause();
        REQUIRE(wait([&] {
            return player.exclusive_state() == ExclusiveState::standby;
        }));
        CHECK(player.state() == Player::State::paused);
        player.play();
    }
    REQUIRE(wait([&] {
        return player.state() == Player::State::ended || player.state() == Player::State::failed;
    }));
    CHECK(player.state() == Player::State::ended);
    CHECK(player.exclusive_state() == ExclusiveState::standby);
    player.stop();

    // When another PipeWire stream already occupies the target sink, exclusive mode falls back to shared playback.
    std::atomic<uint32_t> blocker_wake{0};
    Output blocker(blocker_wake, {});
    blocker.set_volume(0.f);
    blocker.set_active(true);
    const auto blocker_started = blocker.start({48000, 2}, 1);
    REQUIRE(blocker_started.has_value());
    if (wait(
            [&] {
                return blocker.graph_rate() > 0;
            },
            std::chrono::milliseconds(1500))) {
        int fallbacks = 0;
        ExclusiveState fallback_state = ExclusiveState::off;
        player.on_exclusive_fallback = [&] {
            ++fallbacks;
            fallback_state = player.exclusive_state();
        };
        player.open_file(LYREN_TEST_DATA "/tone.flac", true);
        REQUIRE(wait([&] {
            return player.state() == Player::State::ended || player.state() == Player::State::failed;
        }));
        CHECK(player.state() == Player::State::ended);
        CHECK(fallbacks == 1);
        CHECK(fallback_state == ExclusiveState::fallback);
        CHECK(player.exclusive_state() == ExclusiveState::standby);
        player.stop();
    }
    blocker.release();
}
