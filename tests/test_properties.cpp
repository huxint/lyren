#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "app/desktop_snap.hpp"
#include "app/env.hpp"
#include "app/model/library.hpp"
#include "app/model/matcher.hpp"
#include "app/model/playback.hpp"
#include "app/model/updates.hpp"
#include "app/model/writes.hpp"
#include "app/store.hpp"
#include "async.hpp"
#include "audio/decoder.hpp"
#include "audio/player.hpp"
#include "audio/spool.hpp"
#include "core/loop.hpp"
#include "core/task.hpp"
#include "core/utf8.hpp"
#include "http_server.hpp"
#include "media/lyrics.hpp"
#include "media/types.hpp"
#include "net/fetch.hpp"
#include "net/http.hpp"
#include "service.hpp"
#include "sys/config.hpp"
#include "temp_dir.hpp"
#include "text/fonts.hpp"
#include "text/shaper.hpp"
#include "ui/motion.hpp"
#include "ui/painter.hpp"
#include "ui/text_edit.hpp"
#include "ui/ui.hpp"

using namespace lyren;

namespace {

    // Deterministic SplitMix64 PRNG so every property test is reproducible and fast.
    struct Rng {
        uint64_t state;

        explicit Rng(uint64_t seed)
        : state(seed) {}

        uint64_t next() {
            uint64_t z = (state += 0x9e3779b97f4a7c15ull);
            z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
            z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
            return z ^ (z >> 31);
        }
        size_t index(size_t n) {
            return static_cast<size_t>(next() % n);
        }
        int range(int lo, int hi) {
            return lo + static_cast<int>(next() % static_cast<uint64_t>(hi - lo + 1));
        }
        double unit() {
            return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0);
        }
        bool coin() {
            return (next() & 1u) != 0;
        }
    };

    Track make_track(Source src, int id, int artist = -1, uint32_t dur = 180) {
        const int a = artist >= 0 ? artist : (id % 11);
        return Track{
            .id = "t" + std::to_string(id),
            .title = "Song " + std::to_string(id),
            .artist = "Artist " + std::to_string(a),
            .album = "Album " + std::to_string(id % 7),
            .artist_id = "ar" + std::to_string(a),
            .album_id = "al" + std::to_string(id % 7),
            .cover = "https://img.example/" + std::to_string(id) + ".jpg",
            .duration = dur,
            .source = src,
        };
    }

    // Builds an MP4 box header (type + payload).
    std::string mp4_box(std::string_view type, std::string_view payload) {
        std::string out(8 + payload.size(), '\0');
        const uint32_t sz = static_cast<uint32_t>(out.size());
        out[0] = static_cast<char>((sz >> 24) & 0xff);
        out[1] = static_cast<char>((sz >> 16) & 0xff);
        out[2] = static_cast<char>((sz >> 8) & 0xff);
        out[3] = static_cast<char>(sz & 0xff);
        std::copy_n(type.data(), 4, out.data() + 4);
        std::copy(payload.begin(), payload.end(), out.data() + 8);
        return out;
    }

} // namespace

TEST_CASE("http recycled handles never leak cookies across non-cookie or cross-account requests") {
    std::vector<std::string> seen_cookie_headers;
    test::Server server([&](std::string_view req) {
        std::string cookie_val;
        const size_t pos = req.find("\r\nCookie:");
        if (pos != std::string_view::npos) {
            const size_t val_start = pos + 9;
            const size_t val_end = req.find("\r\n", val_start);
            cookie_val = std::string(trim(req.substr(val_start, val_end - val_start)));
        }
        seen_cookie_headers.push_back(cookie_val);
        if (req.starts_with("GET /set-a ")) {
            return std::string("HTTP/1.1 200 OK\r\nSet-Cookie: sid=account_A; Path=/\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok");
        }
        if (req.starts_with("GET /set-b ")) {
            return std::string("HTTP/1.1 200 OK\r\nSet-Cookie: sid=account_B; Path=/\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok");
        }
        return test::ok("echo:" + cookie_val);
    });

    Loop loop;
    net::Http http;

    // 1. Non-cookie request receives Set-Cookie; recycled clean handle must NOT echo it on the next request.
    auto r1 = test::run(loop, net::fetch_retry(loop, http, {.url = server.url() + "/set-a"}, net::Retry::never));
    REQUIRE(r1.status == 200);
    auto r2 = test::run(loop, net::fetch_retry(loop, http, {.url = server.url() + "/check"}, net::Retry::never));
    REQUIRE(r2.status == 200);
    CHECK(r2.body == "echo:");

    // 2. Cookie-jar request populates account A's jar; recycled cookie handle must NOT leak into account B or non-cookie requests.
    net::CookieJar jar_a;
    auto ra = test::run(loop, net::fetch_retry(loop, http, {.url = server.url() + "/set-a", .cookie_jar = jar_a}, net::Retry::never));
    REQUIRE(ra.status == 200);
    CHECK(ra.cookie_jar.get("sid", "127.0.0.1", "/") == "account_A");

    net::CookieJar jar_b;
    auto rb = test::run(loop, net::fetch_retry(loop, http, {.url = server.url() + "/check", .cookie_jar = jar_b}, net::Retry::never));
    REQUIRE(rb.status == 200);
    CHECK(rb.body == "echo:");

    auto rc = test::run(loop, net::fetch_retry(loop, http, {.url = server.url() + "/check"}, net::Retry::never));
    REQUIRE(rc.status == 200);
    CHECK(rc.body == "echo:");
}

TEST_CASE("cookie jar enforces domain specificity, path prefix boundaries, and merge laws") {
    // Reject malformed entries with empty domain or empty path; prefer host-only over domain-wide cookies.
    const std::string netscape = "\tTRUE\t/\tFALSE\t0\tbad_dom\tx\n"
                                 "example.com\tTRUE\t\tFALSE\t0\tbad_path\ty\n"
                                 ".example.com\tTRUE\t/\tFALSE\t0\tsid\twide\n"
                                 "api.example.com\tFALSE\t/\tFALSE\t0\tsid\thost_only\n"
                                 "api.example.com\tFALSE\t/v1\tFALSE\t0\tscoped\tv1_only\n";
    const auto jar = net::CookieJar::from_netscape(netscape);
    CHECK(jar.get("bad_dom", "example.com", "/").empty());
    CHECK(jar.get("bad_path", "example.com", "/").empty());
    CHECK(jar.get("sid", "api.example.com", "/") == "host_only");
    CHECK(jar.get("sid", "other.example.com", "/") == "wide");
    CHECK(jar.get("scoped", "api.example.com", "/v1") == "v1_only");
    CHECK(jar.get("scoped", "api.example.com", "/v1/songs") == "v1_only");
    CHECK(jar.get("scoped", "api.example.com", "/v10").empty());

    // Merge idempotence & differential update semantics: unrelated concurrent cookies survive.
    auto base = net::CookieJar::from_netscape("a.test\tFALSE\t/\tFALSE\t0\tkeep\t1\n"
                                              "a.test\tFALSE\t/\tFALSE\t0\told\t2\n");
    auto live = net::CookieJar::from_netscape("a.test\tFALSE\t/\tFALSE\t0\tkeep\t1\n"
                                              "a.test\tFALSE\t/\tFALSE\t0\told\t2\n"
                                              "a.test\tFALSE\t/\tFALSE\t0\tconcurrent\t99\n");
    auto after = net::CookieJar::from_netscape("a.test\tFALSE\t/\tFALSE\t0\tkeep\t1\n"
                                               "a.test\tFALSE\t/\tFALSE\t0\tfresh\t3\n");
    live.merge(base, after);
    CHECK(live.get("keep", "a.test") == "1");
    CHECK(live.get("old", "a.test").empty());
    CHECK(live.get("fresh", "a.test") == "3");
    CHECK(live.get("concurrent", "a.test") == "99");

    // Re-merging with identical before == after is a strict no-op.
    const std::string snapshot = live.netscape();
    live.merge(after, after);
    CHECK(live.netscape() == snapshot);
}

TEST_CASE("ranges interval set matches reference bitset oracle across randomized insertions") {
    constexpr size_t N = 512;
    Rng rng(0x52414e474553ull);
    for (int trial = 0; trial < 25; ++trial) {
        audio::Ranges ranges;
        std::array<bool, N> bits{};
        for (int step = 0; step < 80; ++step) {
            const uint64_t a = rng.index(N + 1);
            const uint64_t b = rng.index(N + 1);
            ranges.add(a, b);
            for (uint64_t i = a; i < b; ++i) {
                bits[i] = true;
            }
            const auto &spans = ranges.spans();
            for (size_t i = 0; i < spans.size(); ++i) {
                REQUIRE(spans[i].first < spans[i].second);
                if (i > 0) {
                    REQUIRE(spans[i - 1].second < spans[i].first);
                }
            }
            uint64_t expected_total = 0;
            for (bool bit : bits) {
                expected_total += bit ? 1u : 0u;
            }
            REQUIRE(ranges.total() == expected_total);
            for (int probe = 0; probe < 8; ++probe) {
                const uint64_t pos = rng.index(N);
                uint64_t expected_avail = 0;
                while (pos + expected_avail < N && bits[pos + expected_avail]) {
                    ++expected_avail;
                }
                REQUIRE(ranges.available(pos) == expected_avail);
                const uint64_t end = pos + rng.index(N - pos + 1);
                uint64_t g0 = pos;
                while (g0 < end && bits[g0]) {
                    ++g0;
                }
                uint64_t g1 = g0;
                while (g1 < end && !bits[g1]) {
                    ++g1;
                }
                REQUIRE(ranges.gap(pos, end) == audio::Ranges::Span{g0, g1});
            }
        }
    }
}

TEST_CASE("buffered spool matches direct spool reads across randomized seeks and sizes") {
    auto spool = audio::Spool::file(LYREN_TEST_DATA "/tone.mp3");
    REQUIRE(spool != nullptr);
    const uint64_t total = spool->size();
    REQUIRE(total > 1024);

    audio::BufferedSpool buf(*spool);
    CHECK(buf.size() == total);
    Rng rng(0x42554653504full);
    std::vector<std::byte> got, ref;
    for (int i = 0; i < 400; ++i) {
        const uint64_t off = rng.coin() ? rng.index(total + 64) : std::min<uint64_t>(total, static_cast<uint64_t>(rng.range(0, 64)) * 1024);
        const size_t len = rng.coin() ? static_cast<size_t>(rng.range(0, 256)) : static_cast<size_t>(rng.range(257, 70000));
        got.resize(len);
        ref.resize(len);
        const size_t n_got = buf.read(off, got.data(), len);
        const size_t n_ref = spool->read(off, ref.data(), len);
        REQUIRE(n_got <= n_ref);
        // BufferedSpool may return a partial chunk at the 16 KiB window boundary; drain the rest via read_exact.
        size_t pos = n_got;
        while (pos < n_ref) {
            const size_t k = buf.read(off + pos, got.data() + pos, n_ref - pos);
            REQUIRE(k > 0);
            pos += k;
        }
        REQUIRE(std::equal(got.begin(), got.begin() + static_cast<ptrdiff_t>(n_ref), ref.begin()));
    }
}

TEST_CASE("store local playlists and listening stats match independent reference oracles") {
    test::TempDir dir;
    Store store(dir.path / "lyren.db");
    Rng rng(0x53544f5245ull);

    // 1. Differential state-machine check on local playlists (sparse removals, moves, dedup, empty string_views).
    std::vector<Track> init;
    for (int i = 0; i < 12; ++i) {
        init.push_back(make_track(static_cast<Source>(i % 4), i));
    }
    const std::string pid = store.create_local_playlist("Prop", init, 1000);
    REQUIRE_FALSE(pid.empty());
    std::vector<Track> model = init;

    auto same_ids = [](const std::vector<Track> &a, const std::vector<Track> &b) {
        if (a.size() != b.size()) {
            return false;
        }
        for (size_t i = 0; i < a.size(); ++i) {
            if (a[i].source != b[i].source || a[i].id != b[i].id || a[i].title != b[i].title) {
                return false;
            }
        }
        return true;
    };

    int next_id = 100;
    for (int step = 0; step < 250; ++step) {
        const int op = rng.range(0, 4);
        if (op == 0 || model.size() < 2) {
            // Add 1..4 tracks including occasional duplicates and default-constructed empty string_views.
            std::vector<Track> batch;
            const int n = rng.range(1, 4);
            for (int k = 0; k < n; ++k) {
                Track t = (rng.coin() && !model.empty()) ? model[rng.index(model.size())] : make_track(static_cast<Source>(rng.range(0, 3)), next_id++);
                if (rng.range(0, 5) == 0) {
                    t.alias.clear();
                    t.album.clear();
                    t.cover.clear();
                }
                batch.push_back(t);
            }
            const int added = store.add_local_playlist_tracks(pid, batch, 1000 + step);
            int expected_added = 0;
            for (const auto &t : batch) {
                const bool exists = std::ranges::any_of(model, [&](const Track &m) {
                    return same(m, t);
                });
                if (!exists) {
                    model.push_back(t);
                    ++expected_added;
                }
            }
            REQUIRE(added == expected_added);
        } else if (op == 1 && !model.empty()) {
            // Remove random subset (creating position gaps).
            std::vector<Track> rem;
            const int n = rng.range(1, std::min<int>(4, static_cast<int>(model.size())));
            for (int k = 0; k < n; ++k) {
                rem.push_back(model[rng.index(model.size())]);
            }
            store.remove_local_playlist_tracks(pid, rem, 1000 + step);
            std::erase_if(model, [&](const Track &m) {
                return std::ranges::any_of(rem, [&](const Track &r) {
                    return same(m, r);
                });
            });
        } else if (op == 2 || op == 3) {
            // In-place move (including out-of-range and self-move checks).
            const int n = static_cast<int>(model.size());
            const int from = rng.range(-1, n);
            const int to = rng.range(-1, n);
            const bool moved = store.move_local_playlist_track(pid, from, to, 1000 + step);
            const bool expected = from >= 0 && from < n && to >= 0 && to < n && from != to;
            REQUIRE(moved == expected);
            if (expected) {
                if (from < to) {
                    std::rotate(model.begin() + from, model.begin() + from + 1, model.begin() + to + 1);
                } else {
                    std::rotate(model.begin() + to, model.begin() + from, model.begin() + from + 1);
                }
            }
        } else {
            // Undo a reversed tail removal after appending a new song, including previously sparse positions.
            const std::array batch{model.back(), model[model.size() - 2], model.back()};
            const auto removed = store.remove_local_playlist_tracks(pid, batch, 1000 + step);
            REQUIRE(removed.size() == 2);
            model.push_back(make_track(Source::local, next_id++));
            REQUIRE(store.add_local_playlist_tracks(pid, std::span(model).last(1), 1000 + step) == 1);
            REQUIRE(store.restore_local_playlist_tracks(pid, removed, 1000 + step));
        }
        REQUIRE(same_ids(store.local_playlist_tracks(pid), model));
    }

    // 2. Shrinking a pinned list drops orphan track pins while preserving pins still referenced by other lists.
    const Track t1 = make_track(Source::netease, 901), t2 = make_track(Source::netease, 902), t3 = make_track(Source::netease, 903);
    const Card list_a{.source = Source::netease, .id = "la", .title = "A"};
    const Card list_b{.source = Source::netease, .id = "lb", .title = "B"};
    auto is_pinned = [&](const Track &t) {
        return std::ranges::any_of(store.pinned_tracks(), [&](const Store::PinnedTrack &pt) {
            return same(pt.track, t);
        });
    };
    const std::vector<Track> la1{t1, t2}, lb1{t2, t3}, la2{t1}, lb2{t3};
    store.set_list_pin(list_a, la1, 100);
    store.set_list_pin(list_b, lb1, 101);
    store.set_list_pin(list_a, la2, 102); // t2 still referenced by list_b
    CHECK(is_pinned(t1));
    CHECK(is_pinned(t2));
    store.set_list_pin(list_b, lb2, 103); // t2 is now orphaned -> must be pruned
    CHECK(is_pinned(t1));
    CHECK_FALSE(is_pinned(t2));
    CHECK(is_pinned(t3));

    // 3. Differential oracle for fused Store::listening_stats across randomized listen history.
    struct Play {
        Track track;
        int sec;
        int64_t ts;
    };
    std::vector<Play> plays;
    std::vector<Track> stat_catalog;
    for (int i = 0; i < 30; ++i) {
        Track tr = make_track(static_cast<Source>(i % 4), i, i % 10);
        if (i % 3 == 0) {
            tr.artist += " / Guest " + std::to_string(i % 5);
        }
        stat_catalog.push_back(std::move(tr));
    }
    const int64_t now_ts = 1760500000;
    for (int i = 0; i < 200; ++i) {
        const Track &tr = stat_catalog[rng.index(stat_catalog.size())];
        const int sec = rng.range(5, 320);
        const int64_t ts = now_ts - rng.range(0, 45 * 86400);
        store.record_listen(tr, sec, sec >= 120, ts);
        plays.push_back({tr, sec, ts});
    }
    for (const auto range : {Store::StatsRange::week, Store::StatsRange::month, Store::StatsRange::all}) {
        const int64_t cutoff = range == Store::StatsRange::week ? now_ts - 7 * 86400 : range == Store::StatsRange::month ? now_ts - 30 * 86400 : 0;
        int expected_plays = 0;
        int64_t expected_sec = 0;
        std::set<std::string> unique_tracks, unique_artists;
        std::map<Source, int> by_source;
        for (const auto &p : plays) {
            if (p.ts < cutoff) {
                continue;
            }
            ++expected_plays;
            expected_sec += p.sec;
            unique_tracks.insert(key(p.track));
            for_each_track_artist(p.track, [&](std::string_view, std::string_view name) {
                if (const auto t = trim(name); !t.empty()) {
                    unique_artists.insert(std::string(t));
                }
            });
            by_source[p.track.source] += 1;
        }
        const auto got = store.listening_stats(range, now_ts);
        CHECK(got.total_plays == expected_plays);
        CHECK(got.total_seconds == expected_sec);
        CHECK(got.unique_tracks == static_cast<int>(unique_tracks.size()));
        CHECK(got.unique_artists == static_cast<int>(unique_artists.size()));
        int hourly_sum = 0;
        for (int h : got.plays_by_hour) {
            hourly_sum += h;
        }
        CHECK(hourly_sum == expected_plays);
        int src_sum = 0;
        for (const auto &sc : got.by_source) {
            const auto parsed_src = parse_source(sc.source_id);
            REQUIRE(parsed_src.has_value());
            CHECK(sc.plays == by_source[*parsed_src]);
            src_sum += sc.plays;
        }
        CHECK(src_sum == expected_plays);
    }
}

TEST_CASE("likes optimistic write table prunes settled entries past 512 without dropping pending writes") {
    Likes likes;
    std::vector<std::pair<std::string, Likes::Write>> in_flight;
    for (int i = 0; i < 600; ++i) {
        const std::string id = "c" + std::to_string(i);
        auto w = likes.flip(Source::netease, id, false, 10);
        REQUIRE(w.has_value());
        // Duplicate flip while pending must be rejected.
        CHECK_FALSE(likes.flip(Source::netease, id, false, 10).has_value());
        if (i % 50 == 0) {
            in_flight.emplace_back(id, *w);
        } else {
            REQUIRE(likes.settle(Source::netease, id, *w, true));
            // Stale ticket cannot re-settle.
            CHECK_FALSE(likes.settle(Source::netease, id, *w, false));
        }
    }
    // Every pending write survived >512 pruning and still settles cleanly (rollback on failure).
    for (const auto &[id, w] : in_flight) {
        const auto m = likes.shown(Source::netease, id, false, 10);
        CHECK(m.liked);
        CHECK(m.likes == 11);
        CHECK(m.pending == w.ticket);
        REQUIRE(likes.settle(Source::netease, id, w, false));
        const auto rolled = likes.shown(Source::netease, id, false, 10);
        CHECK_FALSE(rolled.liked);
        CHECK(rolled.likes == 10);
        CHECK(rolled.pending == 0);
    }
    // Account sign-out forgets only that source.
    auto w_qq = likes.flip(Source::qq, "q1", false, 5);
    REQUIRE(w_qq.has_value());
    REQUIRE(likes.settle(Source::qq, "q1", *w_qq, true));
    likes.forget(Source::netease);
    CHECK(likes.shown(Source::qq, "q1", false, 5).liked);
    CHECK_FALSE(likes.shown(Source::netease, "c599", false, 10).liked);
}

TEST_CASE("playback state machine invariants and post-edit prefetch rescheduling") {
    struct PrefetchService : test::Service {
        std::vector<std::string> stream_requests;
        Task<Result<Stream>> stream(Track track, Quality) override {
            stream_requests.push_back(track.id);
            co_return Stream{.url = "", .level = "lossless"};
        }
    };
    Loop loop;
    net::Http http;
    Config config;
    PrefetchService svc;
    Providers providers;
    providers.add(Source::netease, svc);
    Env env{.loop = loop,
            .http = http,
            .providers = providers,
            .config = config,
            .redraw = [] {},
            .now =
                [] {
                    return 100.0;
                }};
    audio::Player player(loop, http);
    SavedState saved;
    Playback pb(env, player, true, saved);

    // 1. Randomized queue mutations preserve index bounds, current validity, and undo fidelity.
    Rng rng(0x504c41594241434bull);
    std::vector<Track> initial;
    for (int i = 0; i < 8; ++i) {
        initial.push_back(make_track(Source::netease, i));
    }
    pb.play(initial, 0);
    for (int step = 0; step < 120; ++step) {
        const int op = rng.range(0, 6);
        if (op == 0) {
            pb.enqueue({make_track(Source::netease, 20 + step)});
        } else if (op == 1) {
            pb.play_next({make_track(Source::netease, 200 + step)});
        } else if (op == 2 && pb.queue().size() > 1) {
            const int from = rng.range(0, static_cast<int>(pb.queue().size()) - 1);
            const int to = rng.range(0, static_cast<int>(pb.queue().size()) - 1);
            pb.move(from, to);
        } else if (op == 3 && !pb.queue().empty()) {
            const int idx = rng.range(0, static_cast<int>(pb.queue().size()) - 1);
            pb.remove(idx);
        } else if (op == 4) {
            pb.set_mode(static_cast<PlayMode>(rng.range(0, 2)));
        } else if (op == 5 && !pb.queue().empty()) {
            pb.skip(rng.coin() ? 1 : -1);
        } else if (op == 6 && pb.queue().size() > 2) {
            pb.keep_only_current();
            CHECK(pb.queue().size() == 1);
            CHECK(pb.index() == 0);
        }
        const int idx = pb.index();
        if (pb.queue().empty()) {
            CHECK(idx == -1);
            CHECK(pb.current() == nullptr);
        } else {
            REQUIRE(idx >= 0);
            REQUIRE(idx < static_cast<int>(pb.queue().size()));
            REQUIRE(pb.current() != nullptr);
            CHECK(pb.current()->id == pb.queue()[static_cast<size_t>(idx)].id);
        }
    }

    // 2. Shuffle skips never immediately repeat current when n > 1, and back-skip rewinds shuffle history accurately.
    pb.play(initial, 0);
    pb.set_mode(PlayMode::shuffle);
    std::vector<std::string> history{pb.current()->id};
    for (int i = 0; i < 20; ++i) {
        const std::string prev_id = pb.current()->id;
        pb.skip(1);
        REQUIRE(pb.current() != nullptr);
        CHECK(pb.current()->id != prev_id);
        history.push_back(pb.current()->id);
    }
    for (int i = 0; i < 5; ++i) {
        history.pop_back();
        pb.skip(-1);
        REQUIRE(pb.current() != nullptr);
        CHECK(pb.current()->id == history.back());
    }

    // 3. Reordering / play_next while actively playing a short track reschedules prefetch for the new upcoming track.
    struct ToneService : test::Service {
        std::vector<std::string> stream_requests;
        Task<Result<Stream>> stream(Track track, Quality) override {
            stream_requests.push_back(track.id);
            co_return Stream{.url = "file://" LYREN_TEST_DATA "/tone.mp3", .level = "lossless"};
        }
    };
    ToneService tone_svc;
    Providers tone_providers;
    tone_providers.add(Source::netease, tone_svc);
    Env tone_env{.loop = loop,
                 .http = http,
                 .providers = tone_providers,
                 .config = config,
                 .redraw = [] {},
                 .now =
                     [] {
                         return 100.0;
                     }};
    audio::Player tone_player(loop, http);
    SavedState tone_saved;
    Playback tone_pb(tone_env, tone_player, true, tone_saved);
    tone_pb.play({make_track(Source::netease, 1), make_track(Source::netease, 2), make_track(Source::netease, 3)}, 0);
    auto wait_for = [&](auto &&pred) {
        auto timeout = loop.after(3s, [&] {
            loop.quit();
        });
        auto poll = [&](this auto &&self) -> void {
            if (pred()) {
                loop.quit();
                return;
            }
            loop.after(15ms, [self] {
                self();
            });
        };
        poll();
        loop.run();
        loop.cancel(timeout);
        return pred();
    };
    REQUIRE(wait_for([&] {
        return std::ranges::find(tone_svc.stream_requests, std::string("t2")) != tone_svc.stream_requests.end() || tone_player.state() == audio::Player::State::failed;
    }));
    if (tone_player.state() == audio::Player::State::failed && tone_player.error() == "PipeWire is not running") {
        tone_pb.stop();
        return;
    }
    REQUIRE(std::ranges::find(tone_svc.stream_requests, std::string("t2")) != tone_svc.stream_requests.end());
    tone_svc.stream_requests.clear();
    tone_pb.play_next({make_track(Source::netease, 99)});
    CHECK(wait_for([&] {
        return std::ranges::find(tone_svc.stream_requests, std::string("t99")) != tone_svc.stream_requests.end();
    }));
    tone_pb.stop();
}

TEST_CASE("config toml_quote and set_config_value preserve multiline values across sections") {
    Rng rng(0x434f4e464947ull);
    const std::string_view alphabet = "abcXYZ0123 \"\\\t\n\r#=[]{}'中文";
    for (int i = 0; i < 100; ++i) {
        std::string raw;
        const int len = rng.range(0, 40);
        for (int k = 0; k < len; ++k) {
            raw.push_back(alphabet[rng.index(alphabet.size())]);
        }
        std::string doc = std::string(default_config_text());
        doc = set_config_value(doc, "playback", "output_device", toml_quote(raw));
        auto parsed = parse_config(doc);
        REQUIRE(parsed.has_value());
        CHECK(parsed->playback.output_device == raw);
    }

    // Multiline strings and inline tables containing decoy [section] headers must not confuse set_config_value.
    const std::string tricky = "[theme]\n"
                               "mode = \"dark\"\n"
                               "accent = \"\"\"\n"
                               "[playback]\n"
                               "quality = \"standard\"\n"
                               "\"\"\"\n"
                               "[local]\n"
                               "folders = [\n"
                               "  \"/music/one\",\n"
                               "  \"/music/two\"\n"
                               "]\n"
                               "[playback]\n"
                               "quality = \"exhigh\"\n"
                               "crossfade = 2\n";
    const std::string updated = set_config_value(set_config_value(tricky, "playback", "quality", "\"lossless\""), "local", "folders", "[\"/music/three\"]");
    auto parsed = parse_config(updated);
    REQUIRE(parsed.has_value());
    CHECK(parsed->theme.mode == ThemeMode::dark);
    CHECK(parsed->theme.accent == "[playback]\nquality = \"standard\"\n");
    CHECK(parsed->playback.quality == Quality::lossless);
    CHECK(parsed->playback.crossfade == 2);
    CHECK(parsed->local.folders == std::vector<std::string>{"/music/three"});
}

TEST_CASE("spring, bezier, desktop_axis, and short-viewport scroll are finite and UB-free") {
    Rng rng(0x535052494e47ull);
    // 1. Pathological inputs never poison Spring with NaN/Inf.
    for (const double bad_dt : {0.0, -1.0, 100.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        for (const double bounce : {0.0, 1e-9, -0.5, 0.3, 0.99, std::numeric_limits<double>::quiet_NaN()}) {
            ui::Spring sp{10.0, 5.0};
            sp.advance(20.0, bad_dt, 0.25, bounce);
            CHECK(std::isfinite(sp.value));
            CHECK(std::isfinite(sp.velocity));
        }
    }
    // 2. Multi-scale convergence and exact fixed point once settled.
    for (int trial = 0; trial < 200; ++trial) {
        const double scale = std::pow(10.0, rng.range(-3, 7));
        const double start = (rng.unit() * 2.0 - 1.0) * scale;
        const double target = (rng.unit() * 2.0 - 1.0) * scale;
        const double response = 0.05 + rng.unit() * 0.4;
        const double bounce = rng.unit() * 0.5;
        ui::Spring sp{start, 0.0};
        for (int step = 0; step < 600; ++step) {
            sp.advance(target, 1.0 / 60.0, response, bounce);
            REQUIRE(std::isfinite(sp.value));
            REQUIRE(std::isfinite(sp.velocity));
        }
        CHECK(std::abs(sp.value - target) <= std::max(1e-3, std::abs(target) * 1e-4));
        ui::Spring settled{target, 0.0};
        settled.advance(target, 0.016, response, bounce);
        CHECK(settled.value == target);
        CHECK(settled.velocity == 0.0);
    }
    CHECK(std::isfinite(ui::ease::standard(std::numeric_limits<float>::quiet_NaN())));

    // 3. desktop_axis always returns a finite clamped coordinate even when size > extent.
    for (int i = 0; i < 500; ++i) {
        const float extent = static_cast<float>(rng.range(0, 1920));
        const float size = static_cast<float>(rng.range(0, 2200));
        const float pos = static_cast<float>(rng.range(-500, 2500));
        DesktopAnchor anchor = DesktopAnchor::none;
        const float out = desktop_axis(pos, size, extent, anchor, rng.coin());
        const float hi = std::max(desktop_edge, extent - desktop_edge - size);
        REQUIRE(std::isfinite(out));
        CHECK(out >= desktop_edge - 0.01f);
        CHECK(out <= hi + 0.01f);
    }

    // 4. Short/degenerate scroll viewports never trigger std::clamp UB.
    text::Fonts fonts(text::FontSpec{});
    text::Shaper shaper(fonts);
    ui::Painter painter(shaper, fonts);
    ui::Ui ui;
    const ui::Theme theme{};
    ui::FrameInput in{};
    for (const float h : {0.f, 1.f, 10.f, 27.f, 28.f, 120.f}) {
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, 400.f, 400.f, 1.0, in);
        const float off = ui.begin_scroll(ui.id("tiny-scroll"), {0, 0, 200, h}, 500.f);
        CHECK(std::isfinite(off));
        ui.end_scroll();
        ui.end();
    }
}

TEST_CASE("utf8, track keys, matcher qualifiers, lyrics, semver, and mp4 boundary invariants") {
    Rng rng(0x55544638ull);

    // 1. UTF-8 prev/next round-trip and truncate_bytes never leaves incomplete multi-byte sequences.
    const std::array<std::string_view, 6> atoms{"a", "é", "中", "🎵", "\u200B", "\xff"};
    for (int i = 0; i < 200; ++i) {
        std::string s;
        const int n = rng.range(1, 20);
        for (int k = 0; k < n; ++k) {
            s += atoms[rng.index(atoms.size())];
        }
        CHECK(utf8::prev(s, s.size() + 50) <= s.size());
        for (size_t lim = 0; lim <= s.size() + 2; ++lim) {
            const std::string_view cut = utf8::truncate_bytes(s, lim);
            REQUIRE(cut.size() <= lim);
            // Walk forward from 0 to verify cut does not end mid-valid-codepoint.
            if (!cut.empty()) {
                size_t p = 0;
                while (p < cut.size()) {
                    const size_t next = utf8::next(cut, p);
                    REQUIRE(next > p);
                    REQUIRE(next <= cut.size());
                    p = next;
                }
            }
        }
    }

    // 2. with_track_key & same_track_key match key(t) for short, long (>256B), and colon-bearing IDs.
    for (const size_t id_len : {size_t{1}, size_t{16}, size_t{250}, size_t{300}}) {
        Track t{.id = "a:b:" + std::string(id_len, 'x'), .source = Source::subsonic, .instance = "srv1"};
        const std::string expected = key(t);
        const bool ok_with = with_track_key(t, [&](std::string_view sv) {
            return sv == expected;
        });
        CHECK(ok_with);
        CHECK(same_track_key(expected, t));
        CHECK_FALSE(same_track_key(expected + "z", t));
    }

    // 3. Matcher single-pass version_flags & unsigned uint32 duration overflow protection.
    const Track studio{.title = "Alive Discover Deliver Mixture", .artist = "Singer", .duration = 200};
    const Track studio_same{.title = "Alive Discover Deliver Mixture", .artist = "Singer", .duration = 201};
    CHECK(score_match(studio, studio_same).acceptable);
    for (const char *tag : {"Live",    "Concert", "Unplugged", "Remix", "DJ",     "Mix",    "Mashup", "Bootleg", "Instrumental", "Karaoke", "Off Vocal", "Inst",   "Cover",
                            "Sped Up", "Slowed",  "Nightcore", "现场",  "演唱会", "电音版", "伴奏",   "纯音乐",  "消音",         "翻唱",    "变速",      "加速版", "降调"}) {
        Track variant = studio;
        variant.title += std::string(" (") + tag + ")";
        CHECK_FALSE(score_match(studio, variant).acceptable);
    }
    Track huge_dur = studio;
    huge_dur.duration = std::numeric_limits<uint32_t>::max();
    const auto m_huge = score_match(studio, huge_dur);
    CHECK_FALSE(m_huge.acceptable);
    CHECK(m_huge.duration_diff > 6);

    // 4. Lyrics: Kuwo leading \r word-offset shift, duplicate-timestamp simultaneous translation, format_lrc non-finite clamping.
    const std::string kuwo = "[kuwo:13]\r\n[00:01.00]\r <500,-500>你好<1000,0>世界 \r\n";
    const auto kuwo_lines = parse_kuwo(kuwo);
    REQUIRE(kuwo_lines.size() == 1);
    CHECK(kuwo_lines[0].text == "你好世界");
    REQUIRE(kuwo_lines[0].words.size() == 2);
    CHECK(kuwo_lines[0].words[0].start_ms == 1000);
    CHECK(kuwo_lines[0].words[0].duration_ms == 500);
    CHECK(kuwo_lines[0].words[0].from == 0);
    CHECK(kuwo_lines[0].words[0].to == 6);
    CHECK(kuwo_lines[0].words[1].start_ms == 1500);
    CHECK(kuwo_lines[0].words[1].duration_ms == 500);
    CHECK(kuwo_lines[0].words[1].from == 6);
    CHECK(kuwo_lines[0].words[1].to == 12);

    const auto dup = parse_lyrics("[00:10.00]Line A\n[00:10.00]Line B\n", "[00:10.00]Trans A\n[00:10.00]Trans B\n");
    REQUIRE(dup.size() == 2);
    CHECK(dup[0].translation == "Trans A");
    CHECK(dup[1].translation == "Trans B");

    const std::vector<LyricLine> extreme_lrc{
        {.time = -5.0, .text = "Neg"},
        {.time = std::numeric_limits<double>::quiet_NaN(), .text = "Nan"},
        {.time = 1e18, .text = "Huge"},
    };
    const std::string formatted = format_lrc(extreme_lrc);
    CHECK(parse_lyrics(formatted).size() == 3);

    // 5. SemVer strict weak ordering over generated version triples + prereleases.
    std::vector<Version> versions;
    for (const char *s : {"0.0.1", "0.1.0-alpha.1", "0.1.0-alpha.2", "0.1.0-beta.1", "0.1.0-rc.1", "0.1.0-rc.10", "0.1.0", "1.0.0-alpha", "1.0.0", "1.2.3", "1.10.0", "2.0.0"}) {
        auto v = parse_version(s);
        REQUIRE(v.has_value());
        versions.push_back(*v);
    }
    for (size_t i = 0; i < versions.size(); ++i) {
        CHECK_FALSE(versions[i] < versions[i]); // irreflexive
        for (size_t j = i + 1; j < versions.size(); ++j) {
            CHECK(versions[i] < versions[j]);
            CHECK_FALSE(versions[j] < versions[i]); // asymmetric + transitive chain
        }
    }

    // 6. Adversarial MP4 atoms (64-bit mdhd duration overflow, duplicate stsz, truncated boxes) never crash/UB.
    test::TempDir tmp;
    auto probe_mp4 = [&](std::string_view bytes, const char *name) {
        const auto p = tmp.path / name;
        {
            std::ofstream out(p, std::ios::binary | std::ios::trunc);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }
        auto sp = audio::Spool::file(p.string());
        REQUIRE(sp != nullptr);
        auto dec = audio::open_decoder(*sp);
        (void)dec; // Must return cleanly (valid or error) without UB/crash/leak.
    };
    // Craft ftyp + moov with version-1 mdhd having huge 64-bit duration and duplicate stsz.
    std::string mdhd(32, '\0');
    mdhd[0] = 1;                                  // version 1
    mdhd[23] = 1;                                 // timescale = 1
    std::fill_n(mdhd.data() + 24, 8, char(0x7f)); // huge 64-bit duration
    std::string stsz1(12, '\0');
    stsz1[7] = 4;  // fixed size = 4
    stsz1[11] = 2; // count = 2
    std::string stsz2(12, '\0');
    stsz2[7] = 8;  // fixed size = 8
    stsz2[11] = 3; // count = 3
    const std::string crafted =
        mp4_box("ftyp", "isom\0\0\0\0") +
        mp4_box("moov", mp4_box("trak", mp4_box("mdia", mp4_box("mdhd", mdhd) + mp4_box("minf", mp4_box("stbl", mp4_box("stsz", stsz1) + mp4_box("stsz", stsz2))))));
    probe_mp4(crafted, "crafted.m4a");
    for (size_t cut = 0; cut < crafted.size(); cut += 7) {
        probe_mp4(std::string_view(crafted).substr(0, cut), "trunc.m4a");
    }
}

TEST_CASE("text edit_row handles leading zero-width chars and painter wrap preserves rtl lines") {
    text::Fonts fonts(text::FontSpec{});
    text::Shaper shaper(fonts);
    ui::Painter painter(shaper, fonts);
    ui::Ui ui;
    const ui::Theme theme{};
    ui::FrameInput in{};

    // Leading zero-width characters (\u200B / \uFEFF) must keep edit_row() and cursor navigation valid.
    std::string text = "\u200B\uFEFFHello\n\u200BWorld";
    painter.begin(1.f, 0.f, 0.f);
    ui.begin(painter, theme, 320.f, 240.f, 1.0, in);
    ui.focus = ui.id("zw-area");
    ui.text_area(ui.id("zw-area"), {10, 10, 200, 120}, text, "placeholder");
    ui.end();
    CHECK(ui.text_input.enabled);

    // Wrapping RTL Arabic text must never drop characters/lines even when narrower than the whole phrase.
    const std::string rtl = "مرحبا بالعالم هذا نص عربي طويل للتحقق من التفاف الأسطر";
    std::vector<std::string_view> wrapped;
    painter.wrap_into(wrapped, rtl, 16.f, 120.f);
    REQUIRE(wrapped.size() >= 2);
    size_t non_space_in = 0, non_space_out = 0;
    for (char c : rtl) {
        non_space_in += (c != ' ');
    }
    for (std::string_view line : wrapped) {
        CHECK_FALSE(line.empty());
        for (char c : line) {
            non_space_out += (c != ' ');
        }
    }
    CHECK(non_space_out == non_space_in);
}

TEST_CASE("loop timers and when_all complete in deterministic order under rapid cancellation") {
    Loop loop;
    std::vector<int> fired;
    std::vector<Loop::TimerId> cancel_ids;
    for (int i = 0; i < 30; ++i) {
        const auto delay = std::chrono::milliseconds(1 + (i % 7) * 2);
        auto id = loop.after(delay, [&, i] {
            fired.push_back(i);
        });
        if (i % 3 == 0) {
            cancel_ids.push_back(id);
        }
    }
    for (auto id : cancel_ids) {
        loop.cancel(id);
    }
    auto async_sum = [&](int v) -> Task<int> {
        struct Yield {
            Loop &loop;
            bool await_ready() const noexcept {
                return false;
            }
            void await_suspend(std::coroutine_handle<> h) const {
                loop.defer([h] {
                    h.resume();
                });
            }
            void await_resume() const noexcept {}
        };
        co_await Yield{loop};
        co_return v * 3;
    };
    auto join_three = [&]() -> Task<std::vector<int>> {
        std::vector<Task<int>> tasks;
        tasks.push_back(async_sum(2));
        tasks.push_back(async_sum(5));
        tasks.push_back(async_sum(9));
        co_return co_await when_all(std::move(tasks));
    };
    const auto res = test::run(loop, join_three());
    REQUIRE(res.size() == 3);
    CHECK(res[0] == 6);
    CHECK(res[1] == 15);
    CHECK(res[2] == 27);
    loop.after(25ms, [&] {
        loop.quit();
    });
    loop.run();
    CHECK(fired.size() == 20);
    for (int v : fired) {
        CHECK(v % 3 != 0);
    }
}
