#include <doctest/doctest.h>
#include <taglib/fileref.h>
#include <taglib/tpropertymap.h>

#include <fstream>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "app/model/library.hpp"
#include "app/model/matcher.hpp"
#include "app/model/pins.hpp"
#include "app/model/playback.hpp"
#include "app/state.hpp"
#include "app/store.hpp"
#include "http_server.hpp"
#include "local/local.hpp"
#include "model_rig.hpp"
#include "sys/paths.hpp"
#include "temp_dir.hpp"

using namespace lyren;
using test::LibraryService;
using test::make_track;
using test::ModelRig;

TEST_CASE("Playback queue edits and skip-all-failed stop cleanly") {
    ModelRig rig;
    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);

    std::vector<std::string> attempts;
    test::Gate stream;
    rig.service.on_stream = [&](Track track, Quality) -> Task<Result<Stream>> {
        attempts.push_back(track.id);
        co_await stream;
        co_return std::unexpected("geo-blocked");
    };

    const std::vector<Track> list{make_track("a"), make_track("b"), make_track("c")};
    playback.play(list, 0);
    CHECK(playback.queue().size() == 3);
    CHECK(playback.index() == 0);
    CHECK(playback.playing());

    // All 3 tracks fail; playback must try each once and then stop instead of looping forever.
    for (size_t i = 0; i < list.size(); ++i) {
        stream.release();
    }
    CHECK(attempts == std::vector<std::string>{"a", "b", "c"});
    CHECK_FALSE(playback.playing());
    REQUIRE_FALSE(rig.env.notices.empty());
    CHECK(rig.env.notices.back().text.contains(trf("Playback stopped after {} unavailable songs", 3)));
    CHECK(rig.env.notices.back().text.contains("geo-blocked"));
}

TEST_CASE("Playback queue enqueue, batch play_next, move, remove, keep_only_current, and undo snapshot") {
    ModelRig rig;
    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    saved.queue = {make_track("a"), make_track("b"), make_track("c")};
    saved.current = 1;
    saved.position = 42;
    Playback playback(rig.env, player, true, saved);
    REQUIRE(playback.index() == 1);

    // Enqueue single and batch append to the end without disturbing the current track.
    playback.enqueue(make_track("d"));
    playback.enqueue({make_track("e"), make_track("f")});
    REQUIRE(playback.queue().size() == 6);
    CHECK(playback.queue()[3].id == "d");
    CHECK(playback.queue()[4].id == "e");
    CHECK(playback.queue()[5].id == "f");
    CHECK(playback.index() == 1);

    // Batch play_next inserts in order right after current.
    playback.play_next({make_track("n1"), make_track("n2")});
    REQUIRE(playback.queue().size() == 8);
    CHECK(playback.queue()[1].id == "b");
    CHECK(playback.queue()[2].id == "n1");
    CHECK(playback.queue()[3].id == "n2");
    CHECK(playback.queue()[4].id == "c");

    // Move tracks across the current index: current_ tracks the same song.
    playback.move(4, 0); // move "c" from after current to top
    CHECK(playback.queue()[0].id == "c");
    CHECK(playback.index() == 2);
    CHECK(playback.current()->id == "b");
    playback.move(2, 7); // move current "b" to bottom
    CHECK(playback.index() == 7);
    CHECK(playback.current()->id == "b");
    playback.move(0, 7); // move "c" from before current to bottom
    CHECK(playback.index() == 6);
    CHECK(playback.current()->id == "b");

    // Removing before current shifts current_ down without changing the playing track.
    playback.remove(0);
    CHECK(playback.index() == 5);
    CHECK(playback.current()->id == "b");

    // Snapshot before keep_only_current / clear and restore cleanly.
    auto snap = playback.keep_only_current();
    REQUIRE(playback.queue().size() == 1);
    CHECK(playback.index() == 0);
    CHECK(playback.current()->id == "b");

    playback.clear();
    CHECK(playback.queue().empty());
    CHECK(playback.index() == -1);

    playback.restore(std::move(snap));
    REQUIRE(playback.queue().size() == 7);
    CHECK(playback.index() == 5);
    CHECK(playback.current()->id == "b");

    // Undo a single deletion without discarding a later enqueue or moving playback to its neighbour.
    auto removed = playback.remove(1);
    playback.enqueue(make_track("last"));
    playback.restore(std::move(removed));
    REQUIRE(playback.queue().size() == 8);
    CHECK(playback.queue()[1].id == "n2");
    CHECK(playback.queue().back().id == "last");
    CHECK(playback.index() == 5);
    CHECK(playback.current()->id == "b");

    auto playing = playback.remove(5);
    CHECK(playback.current()->id == "c");
    playback.restore(std::move(playing));
    CHECK(playback.current()->id == "b");
    CHECK(playback.position() == doctest::Approx(42));

    auto other = playback.remove(1);
    playback.clear();
    playback.restore(std::move(other));
    REQUIRE(playback.current() != nullptr);
    CHECK(playback.current()->id == "n2");
    CHECK(playback.position() == 0);
}

TEST_CASE("shuffle skips unplayable tracks without repeating failed picks") {
    ModelRig rig;
    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);
    std::vector<Track> tracks;
    for (int i = 0; i < 5; ++i) {
        Track t = test::Service::song(i);
        t.id = i == 3 ? "playable" : std::format("bad-{}", i);
        tracks.push_back(std::move(t));
    }
    std::vector<std::string> attempted;
    test::Gate pending;
    rig.service.on_stream = [&](Track track, Quality) -> Task<Result<Stream>> {
        attempted.push_back(track.id);
        if (track.id == "playable") {
            co_await pending;
            co_return std::unexpected("Stopped");
        }
        co_return std::unexpected("Unavailable");
    };
    playback.set_mode(PlayMode::shuffle);
    playback.play(tracks, 0);
    REQUIRE(playback.current() != nullptr);
    CHECK(playback.current()->id == "playable");
    // Every failed track is tried at most once before reaching the playable one.
    std::unordered_set<std::string> unique(attempted.begin(), attempted.end());
    CHECK(unique.size() == attempted.size());
    REQUIRE(pending.waiting());
    playback.stop();
    CHECK_FALSE(pending.waiting());
}

TEST_CASE("radio bounds consecutive skipped previews across asynchronous batches") {
    ModelRig rig;
    rig.config.playback.trial = TrialMode::skip;
    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);
    Library library(rig.env);
    playback.connect(library);
    int fm_calls = 0, attempts = 0;
    bool empty = false;
    test::Gate next_batch;
    rig.service.on_fm = [&]() -> Task<Result<std::vector<Track>>> {
        if (++fm_calls == 1) {
            co_return std::vector{test::Service::song(0), test::Service::song(1)};
        }
        co_await next_batch;
        if (empty) {
            co_return std::vector<Track>{};
        }
        co_return std::vector{test::Service::song(2), test::Service::song(3), test::Service::song(4)};
    };
    rig.service.on_stream = [&](Track, Quality) -> Task<Result<Stream>> {
        ++attempts;
        co_return Stream{.trial = true};
    };

    constexpr auto source = Source::netease;
    spawn(library.load_radio(source));
    const auto &shelf = library.shelf(source);
    playback.play_radio(source, shelf.radio, 0);
    REQUIRE(attempts == 2);
    REQUIRE(shelf.radio_pending);
    SUBCASE("the next batch has no more songs") {
        empty = true;
        next_batch.release();
        CHECK(attempts == 2);
        CHECK(fm_calls == 2);
    }
    SUBCASE("a late batch cannot restart playback after the fifth skipped preview") {
        next_batch.release();
        REQUIRE(attempts == 5);
        REQUIRE_FALSE(playback.radio(source));
        // Browsing past the final failed track completes the outstanding prefetch with a radio_ready event.
        REQUIRE(shelf.radio_loading);
        CHECK_FALSE(library.advance_radio(source));
        next_batch.release();
        CHECK(attempts == 5);
        CHECK(fm_calls == 3);
    }
    REQUIRE(rig.env.notices.size() == 2);
    CHECK(rig.env.notices.back().text.contains(trf("Playback stopped after {} unavailable songs", attempts)));
    CHECK_FALSE(playback.radio(source));
    CHECK_FALSE(playback.playing());
}

TEST_CASE("radio waits for the next batch instead of replaying its last track") {
    ModelRig rig;
    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);
    int fm_calls = 0;
    test::Gate pending_fm;
    rig.service.on_fm = [&]() -> Task<Result<std::vector<Track>>> {
        const int batch = ++fm_calls;
        if (batch == 1) {
            Track first = test::Service::song(0);
            first.id = "radio-0";
            co_return std::vector<Track>{std::move(first)};
        }
        co_await pending_fm;
        Track second = test::Service::song(1);
        second.id = "radio-1";
        co_return std::vector<Track>{std::move(second)};
    };
    std::vector<std::string> started;
    std::array<test::Gate, 2> streams;
    rig.service.on_stream = [&](Track track, Quality) -> Task<Result<Stream>> {
        started.push_back(track.id);
        REQUIRE(started.size() <= streams.size());
        co_await streams[started.size() - 1];
        co_return std::unexpected("Stopped");
    };

    Library library(rig.env);
    playback.connect(library);
    spawn(library.load(Source::netease));
    spawn(library.load_radio(Source::netease));
    auto &shelf = library.shelf(Source::netease);
    REQUIRE(shelf.radio.size() == 1);
    playback.play_radio(Source::netease, shelf.radio, 0);
    REQUIRE(started.size() == 1);
    CHECK(started.back() == "radio-0");

    // Skipping at the end of the batch must not replay radio-0 while batch 2 is still in flight.
    playback.skip(1);
    CHECK(fm_calls == 2);
    CHECK(shelf.radio_pos == 0);
    CHECK(shelf.radio_pending);
    CHECK(started.size() == 1);
    CHECK_FALSE(playback.playing());
    CHECK_FALSE(streams[0].waiting());

    // Once batch 2 arrives, the radio moves on and starts playing the new track automatically.
    pending_fm.release();
    CHECK(shelf.radio_pos == 1);
    CHECK_FALSE(shelf.radio_pending);
    REQUIRE(playback.current() != nullptr);
    CHECK(playback.current()->id == "radio-1");
    REQUIRE(started.size() == 2);
    CHECK(started.back() == "radio-1");
    REQUIRE(streams[1].waiting());
    playback.stop();
    CHECK_FALSE(streams[1].waiting());
}

TEST_CASE("a heartbeat response arriving after the listener chooses a song preserves their queue") {
    ModelRig rig;
    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);
    test::Gate mix;
    rig.service.features.heartbeat = [&](std::string, std::string) -> Task<Result<std::vector<Track>>> {
        co_await mix;
        co_return std::vector{make_track("late")};
    };
    spawn(playback.heartbeat(make_track("seed"), "liked"));
    playback.play({make_track("chosen")}, 0);
    mix.release();
    REQUIRE(playback.queue().size() == 1);
    CHECK(playback.queue().front().id == "chosen");
}

TEST_CASE("a heartbeat response arriving after queue insertion preserves the inserted songs") {
    ModelRig rig;
    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);
    test::Gate mix, stream;
    rig.service.on_stream = [&](Track, Quality) -> Task<Result<Stream>> {
        co_await stream;
        co_return std::unexpected("Stopped");
    };
    rig.service.features.heartbeat = [&](std::string, std::string) -> Task<Result<std::vector<Track>>> {
        co_await mix;
        co_return std::vector{make_track("late")};
    };
    playback.play({make_track("current"), make_track("queued")}, 0);
    REQUIRE(stream.waiting());
    spawn(playback.heartbeat(make_track("seed"), "liked"));
    REQUIRE(mix.waiting());
    playback.play_next(make_track("chosen"));
    playback.enqueue(make_track("appended"));
    mix.release();
    REQUIRE(playback.queue().size() == 4);
    CHECK(playback.current()->id == "current");
    CHECK(playback.queue()[1].id == "chosen");
    CHECK(playback.queue()[2].id == "queued");
    CHECK(playback.queue()[3].id == "appended");
    playback.stop();
}

TEST_CASE("FM queue actions switch the current radio batch to a normal queue") {
    ModelRig rig;
    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);
    test::Gate stream;
    rig.service.on_stream = [&](Track, Quality) -> Task<Result<Stream>> {
        co_await stream;
        co_return std::unexpected("Stopped");
    };
    const std::vector radio{make_track("radio-1"), make_track("radio-2"), make_track("radio-3")};
    playback.play_radio(Source::netease, radio, 0);
    REQUIRE(stream.waiting());
    playback.play_next(make_track("mine"));
    playback.enqueue(make_track("later"));
    CHECK_FALSE(playback.radio());
    REQUIRE(playback.queue().size() == 5);
    playback.skip(1);
    REQUIRE(playback.current());
    CHECK(playback.current()->id == "mine");
    playback.skip(1);
    REQUIRE(playback.current());
    CHECK(playback.current()->id == "radio-2");
    playback.skip(1);
    REQUIRE(playback.current());
    CHECK(playback.current()->id == "radio-3");
    playback.skip(1);
    REQUIRE(playback.current());
    CHECK(playback.current()->id == "later");
    playback.stop();
}

TEST_CASE("FM previous and next keep the library radio position in sync") {
    ModelRig rig;
    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);
    Library library(rig.env);
    playback.connect(library);
    test::Gate stream;
    rig.service.on_stream = [&](Track, Quality) -> Task<Result<Stream>> {
        co_await stream;
        co_return std::unexpected("Stopped");
    };
    auto &shelf = library.shelf(Source::netease);
    shelf.radio = {make_track("radio-1"), make_track("radio-2"), make_track("radio-3"), make_track("radio-4")};
    shelf.radio_pos = 1;
    playback.play_radio(Source::netease, shelf.radio, shelf.radio_pos);
    REQUIRE(stream.waiting());
    playback.skip(-1);
    REQUIRE(playback.current());
    CHECK(playback.current()->id == "radio-1");
    CHECK(shelf.radio_pos == 0);
    playback.skip(1);
    REQUIRE(playback.current());
    CHECK(playback.current()->id == "radio-2");
    CHECK(shelf.radio_pos == 1);
    playback.stop();
}

TEST_CASE("unpinning cancels a suspended stream request and immediately advances the offline queue") {
    ModelRig rig;
    Store store(":memory:");
    rig.env.store = &store;
    test::Gate first, second;
    rig.service.on_stream = [&](Track track, Quality) -> Task<Result<Stream>> {
        if (track.id == "a") {
            co_await first;
        } else {
            co_await second;
        }
        co_return std::unexpected("Unavailable");
    };
    const auto a = make_track("a"), b = make_track("b");
    {
        Pins pins(rig.env, false);
        pins.toggle_pin(a);
        pins.toggle_pin(b);
        REQUIRE(first.waiting());
        CHECK_FALSE(second.waiting());
        pins.toggle_pin(a);
        CHECK_FALSE(first.waiting());
        CHECK(second.waiting());
    }
    CHECK_FALSE(second.waiting());
}

TEST_CASE("a completed playback download only marks the currently pinned audio quality as cached") {
    test::TempDir dir;
    test::ScopedEnv cache_home("XDG_CACHE_HOME", dir.path.c_str());
    ModelRig rig;
    Store store(":memory:");
    rig.env.store = &store;
    Pins pins(rig.env, true);
    const auto song = make_track("quality");
    pins.toggle_pin(song);
    auto old = pins.on_stream_download(song, "low");
    auto current = pins.on_stream_download(song, "high");
    REQUIRE(old);
    REQUIRE(current);
    const auto cache = paths::cache_dir() / "audio";
    std::filesystem::create_directories(cache);
    auto finish = [&](std::string_view quality, auto &done) {
        std::ofstream(cache / audio::Spool::cache_hash(quality)).put('x');
        done(true);
        rig.loop.post([&] {
            rig.loop.quit();
        });
        rig.loop.run();
    };
    finish("low", old);
    CHECK_FALSE(pins.is_cached(song));
    finish("high", current);
    CHECK(pins.is_cached(song));
    CHECK(pins.cached_hash(song) == audio::Spool::cache_hash("high"));
    pins.toggle_pin(song);
}

TEST_CASE("score_match enforces duration tolerance and rejects live, remix, or instrumental mismatches") {
    const Track studio{.id = "s1", .title = "晴天", .artist = "周杰伦", .album = "叶惠美", .duration = 269, .source = Source::netease};

    // Clean match with small duration difference (<= 6s).
    const Track good{.id = "q1", .title = "晴天", .artist = "周杰伦", .album = "叶惠美", .duration = 271, .source = Source::qq};
    const auto m_good = score_match(studio, good);
    CHECK(m_good.acceptable);
    CHECK(m_good.duration_diff == 2);

    // Duration delta > 6s is strictly rejected.
    Track too_long = good;
    too_long.duration = 280;
    CHECK_FALSE(score_match(studio, too_long).acceptable);

    // Live / Remix / Instrumental / Cover variants do not match a studio track.
    for (std::string_view variant : {"晴天 (Live)", "晴天（现场版）", "晴天 (DJ Remix)", "晴天 (伴奏)", "晴天 (Instrumental)", "晴天 (翻唱)"}) {
        Track bad = good;
        bad.title = std::string(variant);
        CHECK_FALSE(score_match(studio, bad).acceptable);
    }

    // Live track matches another live track cleanly.
    Track live_target = studio;
    live_target.title = "晴天 (Live)";
    Track live_cand = good;
    live_cand.title = "晴天（现场）";
    CHECK(score_match(live_target, live_cand).acceptable);

    // Collaborator artist overlap succeeds; completely unrelated artist fails.
    const Track duet{.id = "d1", .title = "千里之外", .artist = "周杰伦 / 费玉清", .duration = 256, .source = Source::netease, .artists = {{"1", "周杰伦"}, {"2", "费玉清"}}};
    const Track duet_cand{.id = "d2", .title = "千里之外", .artist = "周杰伦", .duration = 257, .source = Source::qq};
    CHECK(score_match(duet, duet_cand).acceptable);

    Track wrong_artist = good;
    wrong_artist.artist = "林俊杰";
    CHECK_FALSE(score_match(studio, wrong_artist).acceptable);

    // Word boundary guard: "Alive" must not be misclassified as "Live".
    const Track alive_target{.id = "a1", .title = "Stay Alive", .artist = "Mira Chen", .duration = 200};
    const Track alive_cand{.id = "a2", .title = "Stay Alive", .artist = "Mira Chen", .duration = 200};
    CHECK(score_match(alive_target, alive_cand).acceptable);
}

TEST_CASE("Playback auto_fallback switches only the audio stream while preserving track identity") {
    Loop loop;
    net::Http http;
    Config config;
    config.playback.trial = TrialMode::skip;
    config.playback.auto_fallback = true;
    double clock = 100.0;

    test::Service ncm;
    test::Service qq;

    // Primary NetEase track only returns a preview clip (skipped under TrialMode::skip).
    ncm.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "http://127.0.0.1:1/preview.mp3", .level = "standard", .trial = true};
    };

    // QQ Music returns a bad live variant and a valid studio match; only the valid studio match should be streamed.
    int qq_stream_calls = 0;
    std::string streamed_qq_id;
    qq.on_search = [](std::string, SearchKind, int, int) -> Task<Result<Batch>> {
        Track live{.id = "qq-live", .title = "Night Train (Live)", .artist = "Mira Chen", .duration = 200, .source = Source::qq};
        Track match{.id = "qq-studio", .title = "Night Train", .artist = "Mira Chen", .duration = 201, .source = Source::qq};
        co_return Batch{.tracks = {std::move(live), std::move(match)}, .total = 2};
    };
    qq.on_stream = [&](Track t, Quality) -> Task<Result<Stream>> {
        ++qq_stream_calls;
        streamed_qq_id = t.id;
        co_return Stream{.url = "http://127.0.0.1:1/full.flac", .level = "lossless", .trial = false};
    };

    ProviderRegistry reg;
    reg.add(Source::netease, ncm);
    reg.add(Source::qq, qq);

    Env env{.loop = loop,
            .http = http,
            .providers = std::move(reg),
            .config = config,
            .redraw = [] {},
            .now =
                [&] {
                    return clock;
                }};

    audio::Player player(loop, http);
    SavedState saved;
    Playback playback(env, player, true, saved);

    const Track target{.id = "ncm-1", .title = "Night Train", .artist = "Mira Chen", .duration = 200, .source = Source::netease};
    playback.play({target}, 0);

    // Original track identity in the queue stays NetEase, while fallback_source() records QQ Music.
    REQUIRE(playback.current() != nullptr);
    CHECK(playback.current()->source == Source::netease);
    CHECK(playback.current()->id == "ncm-1");
    REQUIRE(playback.fallback_source().has_value());
    CHECK(playback.fallback_source()->source == Source::qq);
    CHECK(qq_stream_calls == 1);
    CHECK(streamed_qq_id == "qq-studio");
    CHECK(playback.level() == "lossless");
    CHECK_FALSE(playback.trial());

    // When auto_fallback is off, no cross-platform search/stream happens and playback stops on preview skip.
    playback.stop();
    qq_stream_calls = 0;
    config.playback.auto_fallback = false;
    playback.play({target}, 0);
    CHECK(qq_stream_calls == 0);
    CHECK_FALSE(playback.fallback_source().has_value());
}

TEST_CASE("Playback sleep timer supports timed countdown, cancel, and after-track mode") {
    ModelRig rig;
    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);

    playback.set_sleep_after_track();
    CHECK(playback.sleep_mode() == Playback::SleepMode::after_track);
    playback.cancel_sleep_timer();
    CHECK(playback.sleep_mode() == Playback::SleepMode::off);

    playback.set_sleep_timer(std::chrono::seconds(1));
    CHECK(playback.sleep_mode() == Playback::SleepMode::timed);
    CHECK(playback.sleep_remaining_seconds() == 1);

    const auto guard = rig.loop.after(std::chrono::milliseconds(1500), [&] {
        rig.loop.quit();
    });
    playback.on_change = [&] {
        if (playback.sleep_mode() == Playback::SleepMode::off) {
            rig.loop.quit();
        }
    };
    rig.loop.run();
    rig.loop.cancel(guard);
    CHECK(playback.sleep_mode() == Playback::SleepMode::off);
    CHECK(playback.sleep_remaining_seconds() == 0);
}

TEST_CASE("Playback cross-platform lyrics fallback defers line-only reveal and upgrades to word-timed lyrics") {
    Loop loop;
    net::Http http;
    Config config;
    config.playback.lyric_fallback = true;
    double clock = 100.0;

    test::Gate first, second;
    auto *fallback = &first;
    test::Service ncm, qq;
    // Primary returns line-only LRC without word timing.
    ncm.on_lyrics = [](Track) -> Task<Result<std::vector<LyricLine>>> {
        co_return parse_lyrics("[00:10.00]Night Train\n", "[00:10.00]夜行列车\n");
    };
    // QQ Music has a strict match with word-timed QRC + romanization.
    qq.on_search = [](std::string, SearchKind, int, int) -> Task<Result<Batch>> {
        Track match{.id = "qq-1", .title = "Night Train", .artist = "Mira Chen", .duration = 200, .source = Source::qq};
        co_return Batch{.tracks = {std::move(match)}, .total = 1};
    };
    qq.on_lyrics = [&](Track) -> Task<Result<std::vector<LyricLine>>> {
        co_await *fallback;
        co_return parse_qrc("[10000,2000]Night (10000,1000)Train(11000,1000)\n", "", "[10000,2000]nait (10000,1000)torein(11000,1000)\n");
    };

    ProviderRegistry reg;
    reg.add(Source::netease, ncm);
    reg.add(Source::qq, qq);
    Env env{.loop = loop,
            .http = http,
            .providers = std::move(reg),
            .config = config,
            .redraw = [] {},
            .now =
                [&] {
                    return clock;
                }};

    audio::Player player(loop, http);
    SavedState saved;
    Playback playback(env, player, true, saved);

    const Track song{.id = "n-1", .title = "Night Train", .artist = "Mira Chen", .duration = 200, .source = Source::netease};
    playback.enqueue(song);

    // While the fallback upgrade is still within its brief grace window, primary line-only lyrics stay held so the UI doesn't flash and swap.
    CHECK(playback.lyrics().empty());
    CHECK(playback.lyrics_loading());

    SUBCASE("clearing cancels the previous fallback so the next song's pending reveal completes cleanly") {
        CHECK(first.waiting());
        playback.clear();
        CHECK_FALSE(first.waiting());
        fallback = &second;
        auto next = song;
        next.id = "n-2";
        playback.enqueue(next);
        CHECK(playback.lyrics_loading());

        env.redraw = [&] {
            if (!playback.lyrics_loading()) {
                loop.quit();
            }
        };
        const auto timeout = loop.after(2s, [&] {
            loop.quit();
        });
        loop.run();
        loop.cancel(timeout);
        CHECK_FALSE(playback.lyrics().empty());
        CHECK_FALSE(has_word_timing(playback.lyrics()));
        second.release();
        CHECK(has_word_timing(playback.lyrics()));
        CHECK(playback.has_translation());
    }
    SUBCASE("a fast upgrade publishes once with the available secondary tracks") {
        first.release();
        REQUIRE(playback.lyrics().size() == 1);
        CHECK_FALSE(playback.lyrics_loading());
        CHECK(has_word_timing(playback.lyrics()));
        CHECK(playback.has_translation());
        CHECK(playback.has_romanization());

        config.playback.lyric_fallback = false;
        playback.clear();
        playback.enqueue(song);
        REQUIRE(playback.lyrics().size() == 1);
        CHECK_FALSE(has_word_timing(playback.lyrics()));
        CHECK(playback.has_translation());
        CHECK_FALSE(playback.has_romanization());
    }
}

TEST_CASE("Playback lyrics fallback queries candidate platforms in parallel without waiting on a stalled one") {
    Loop loop;
    net::Http http;
    Config config;
    config.playback.lyric_fallback = true;

    test::Gate stalled_qq;
    test::Service ncm, qq, kugou;
    ncm.on_lyrics = [](Track) -> Task<Result<std::vector<LyricLine>>> {
        co_return parse_lyrics("[00:10.00]Night Train\n", "[00:10.00]夜行列车\n");
    };
    qq.on_search = [&](std::string, SearchKind, int, int) -> Task<Result<Batch>> {
        co_await stalled_qq;
        co_return Batch{};
    };
    kugou.on_search = [](std::string, SearchKind, int, int) -> Task<Result<Batch>> {
        Track match{.id = "kg-1", .title = "Night Train", .artist = "Mira Chen", .duration = 200, .source = Source::kugou};
        co_return Batch{.tracks = {std::move(match)}, .total = 1};
    };
    kugou.on_lyrics = [](Track) -> Task<Result<std::vector<LyricLine>>> {
        co_return parse_krc("[10000,2000]<0,1000,0>Night <1000,1000,0>Train\n");
    };

    ProviderRegistry reg;
    reg.add(Source::netease, ncm);
    reg.add(Source::qq, qq);
    reg.add(Source::kugou, kugou);
    Env env{.loop = loop,
            .http = http,
            .providers = std::move(reg),
            .config = config,
            .redraw = [] {},
            .now =
                [] {
                    return 10.0;
                }};

    audio::Player player(loop, http);
    SavedState saved;
    Playback playback(env, player, true, saved);
    playback.enqueue(Track{.id = "n-1", .title = "Night Train", .artist = "Mira Chen", .duration = 200, .source = Source::netease});

    // KuGou completes synchronously while QQ is stalled; word-timed lyrics publish immediately and cancel QQ.
    CHECK_FALSE(stalled_qq.waiting());
    REQUIRE(playback.lyrics().size() == 1);
    CHECK_FALSE(playback.lyrics_loading());
    CHECK(has_word_timing(playback.lyrics()));
    CHECK(playback.has_translation());
}

TEST_CASE("Playback peeks next and previous tracks consistently across list, shuffle, and radio modes") {
    ModelRig rig;
    rig.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "https://example.invalid/audio.flac"};
    };
    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);
    const std::vector<Track> list{test::Service::song(0), test::Service::song(1), test::Service::song(2), test::Service::song(3)};
    playback.play(list, 0);
    REQUIRE(playback.peek_next() != nullptr);
    REQUIRE(playback.peek_previous() != nullptr);
    CHECK(playback.peek_next()->id == "song-1");
    CHECK(playback.peek_previous()->id == "song-3");

    playback.set_mode(PlayMode::shuffle);
    const Track *predicted = playback.peek_next();
    REQUIRE(predicted != nullptr);
    const std::string predicted_id = predicted->id;
    playback.skip(1);
    REQUIRE(playback.current() != nullptr);
    CHECK(playback.current()->id == predicted_id);
    REQUIRE(playback.peek_previous() != nullptr);
    CHECK(playback.peek_previous()->id == "song-0");

    // Jumping back to a track already on shuffle_history_ does not make skip(-1) replay the current song.
    playback.jump(0);
    const Track *prev_after_jump = playback.peek_previous();
    REQUIRE(prev_after_jump != nullptr);
    const std::string prev_after_jump_id = prev_after_jump->id;
    CHECK(prev_after_jump_id != "song-0");
    playback.skip(-1);
    REQUIRE(playback.current() != nullptr);
    CHECK(playback.current()->id == prev_after_jump_id);

    // A 2-track shuffle queue starting at index 0 must still advance to track 1 instead of replaying track 0.
    playback.play({test::Service::song(0), test::Service::song(1)}, 0);
    playback.set_mode(PlayMode::shuffle);
    REQUIRE(playback.peek_next() != nullptr);
    CHECK(playback.peek_next()->id == "song-1");
    playback.skip(1);
    REQUIRE(playback.current() != nullptr);
    CHECK(playback.current()->id == "song-1");

    // Skipping back in shuffle pops index 0 from shuffle_history_ instead of skipping 0 and falling back linearly.
    playback.play({test::Service::song(0), test::Service::song(1), test::Service::song(2)}, 0);
    playback.set_mode(PlayMode::shuffle);
    playback.skip(1);
    playback.jump(2);
    playback.skip(-1);
    REQUIRE(playback.current() != nullptr);
    CHECK(playback.current()->id == "song-0");

    playback.play_radio(Source::netease, {test::Service::song(0), test::Service::song(1)}, 1);
    CHECK(playback.peek_next() == nullptr);
    REQUIRE(playback.peek_previous() != nullptr);
    CHECK(playback.peek_previous()->id == "song-0");
}

TEST_CASE("Playback applies positive ReplayGain without peak and preserves runtime speed across unrelated config reloads") {
    ModelRig<> rig;
    rig.config.playback.normalize = true;

    lyren::test::TempDir dir;
    const auto opus_pos = dir.path / "quiet.opus";
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.opus", opus_pos);
    {
        TagLib::FileRef ref(opus_pos.c_str(), false);
        REQUIRE_FALSE(ref.isNull());
        TagLib::PropertyMap pm = ref.file()->properties();
        pm.replace("R128_TRACK_GAIN", TagLib::StringList("0")); // 0 Q7.8 -> +5 dB vs -18 LUFS, peak == 0
        ref.file()->setProperties(pm);
        REQUIRE(ref.save());
    }
    const auto rg = local::read_local_replaygain(opus_pos);
    REQUIRE(rg.valid);
    CHECK(rg.gain == doctest::Approx(5.0f));
    CHECK(rg.peak == 0.f);

    rig.service.on_stream = [&](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "file://" + opus_pos.string(), .gain = rg.gain, .peak = rg.peak};
    };
    SavedState saved;
    audio::Player player(rig.env.loop, rig.env.http);
    Playback playback(rig.env, player, true, saved);
    playback.play({make_track("s1")}, 0);
    rig.env.loop.post([&] {
        rig.env.loop.quit();
    });
    rig.env.loop.run();

    // Positive gain without peak must actually boost (~1.778x for +5 dB), not clamp back to 1.0x.
    CHECK(playback.applied_gain() == doctest::Approx(std::pow(10.f, 5.f / 20.f)).epsilon(0.01));

    // Per-track playback speed survives unrelated config reloads.
    playback.set_speed(1.5f);
    CHECK(playback.speed() == doctest::Approx(1.5f));
    CHECK(playback.wall_seconds(6.0) == doctest::Approx(4.0));
    auto previous = rig.config.playback;
    rig.config.playback.crossfade = 4;
    playback.config_changed(&previous);
    CHECK(playback.speed() == doctest::Approx(1.5f));
    player.stop();
}

TEST_CASE("Playback track switches isolate previous position, transport state, and lyrics across callbacks") {
    ModelRig<> rig;
    rig.config.playback.lyric_fallback = false;
    test::Gate gate;
    bool delay_stream = false;
    rig.service.on_stream = [&](Track, Quality) -> Task<Result<Stream>> {
        if (delay_stream) {
            co_await gate;
        }
        co_return Stream{.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3"};
    };
    rig.service.on_lyrics = [](Track t) -> Task<Result<std::vector<LyricLine>>> {
        co_return std::vector<LyricLine>{{.time = 1.0, .text = "Lyric " + t.id}};
    };

    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);

    struct Observation {
        std::string track_id;
        std::string first_lyric;
        double position = 0;
        double song_time = 0;
        double file_duration = 0;
        bool advancing = false;
        bool lyrics_loading = false;
    };
    std::vector<Observation> lyrics_obs, publish_obs;
    std::vector<double> seeked_positions;
    auto capture = [&](std::vector<Observation> &out) {
        const Track *cur = playback.current();
        out.push_back({
            .track_id = cur ? cur->id : std::string{},
            .first_lyric = playback.lyrics().empty() ? std::string{} : playback.lyrics().front().text,
            .position = playback.position(),
            .song_time = playback.song_time(),
            .file_duration = playback.timeline().file_duration(),
            .advancing = playback.advancing(),
            .lyrics_loading = playback.lyrics_loading(),
        });
    };
    playback.on_lyrics = [&] {
        capture(lyrics_obs);
    };
    playback.on_publish = [&] {
        capture(publish_obs);
    };
    playback.on_seeked = [&](double song_at) {
        seeked_positions.push_back(song_at);
    };

    auto wait_until = [&](auto &&pred, std::chrono::milliseconds limit = 3000ms) {
        if (pred()) {
            return true;
        }
        bool expired = false;
        const auto guard = rig.loop.after(limit, [&] {
            expired = true;
            rig.loop.quit();
        });
        while (!expired && !pred()) {
            const auto tick = rig.loop.after(10ms, [&] {
                rig.loop.quit();
            });
            rig.loop.run();
            rig.loop.cancel(tick);
        }
        rig.loop.cancel(guard);
        return pred();
    };

    Track a{.id = "a", .title = "First", .artist = "Artist", .duration = 21};
    Track b{.id = "b", .title = "Second", .artist = "Artist", .duration = 21};
    playback.play({a, b}, 0);
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::playing || player.state() == audio::Player::State::failed;
    }));
    if (player.state() == audio::Player::State::failed && player.error() == "PipeWire is not running") {
        return;
    }
    REQUIRE(player.state() == audio::Player::State::playing);
    REQUIRE(wait_until([&] {
        return !playback.lyrics().empty() && playback.lyrics().front().text == "Lyric a";
    }));

    // Seek Track A deep into the song so its live player_.position() is well above zero.
    seeked_positions.clear();
    playback.seek(8.0);
    REQUIRE(wait_until([&] {
        return !seeked_positions.empty();
    }));
    REQUIRE(playback.position() >= 7.5);

    auto assert_no_foreign_lyrics = [](const std::vector<Observation> &obs, std::string_view expected_track, std::string_view forbidden_lyric) {
        for (const auto &o : obs) {
            if (o.track_id == expected_track) {
                CHECK(o.first_lyric != forbidden_lyric);
            }
        }
    };

    SUBCASE("switching tracks while playing does not inherit previous position or flash old lyrics") {
        lyrics_obs.clear();
        publish_obs.clear();
        seeked_positions.clear();
        delay_stream = true;
        playback.skip(1);

        REQUIRE(gate.waiting());
        REQUIRE_FALSE(lyrics_obs.empty());
        REQUIRE_FALSE(publish_obs.empty());
        assert_no_foreign_lyrics(lyrics_obs, "b", "Lyric a");
        assert_no_foreign_lyrics(publish_obs, "b", "Lyric a");
        for (const auto &o : lyrics_obs) {
            CHECK(o.track_id == "b");
            CHECK(o.position == doctest::Approx(0.0));
            CHECK(o.song_time == doctest::Approx(0.0));
            CHECK(o.file_duration == doctest::Approx(0.0));
            CHECK_FALSE(o.advancing);
            CHECK(o.lyrics_loading);
        }
        for (const auto &o : publish_obs) {
            CHECK(o.track_id == "b");
            CHECK(o.position == doctest::Approx(0.0));
            CHECK(o.file_duration == doctest::Approx(0.0));
            CHECK_FALSE(o.advancing);
        }
        CHECK(playback.position() == doctest::Approx(0.0));
        CHECK(player.format().rate == 0);
        CHECK(player.codec().empty());

        gate.release();
        REQUIRE(wait_until([&] {
            return player.state() == audio::Player::State::playing;
        }));
        CHECK(seeked_positions.empty());
        CHECK(playback.position() < 1.5);
        CHECK(playback.song_time() < 1.5);
    }

    SUBCASE("switching tracks while paused does not inherit paused position") {
        playback.toggle();
        REQUIRE(player.state() == audio::Player::State::paused);
        REQUIRE(playback.position() >= 7.5);

        lyrics_obs.clear();
        publish_obs.clear();
        seeked_positions.clear();
        playback.jump(1);

        assert_no_foreign_lyrics(lyrics_obs, "b", "Lyric a");
        assert_no_foreign_lyrics(publish_obs, "b", "Lyric a");
        for (const auto &o : lyrics_obs) {
            CHECK(o.track_id == "b");
            CHECK(o.position < 1.5);
        }
        REQUIRE(wait_until([&] {
            return player.state() == audio::Player::State::playing;
        }));
        CHECK(seeked_positions.empty());
        CHECK(playback.position() < 1.5);
    }

    SUBCASE("restore with playing snapshot preserves snapshot position instead of overwriting it with current track") {
        auto snap = playback.remove(0);
        REQUIRE(snap.playing);
        REQUIRE(snap.position >= 7.5);
        REQUIRE(wait_until([&] {
            return player.state() == audio::Player::State::playing && !playback.lyrics().empty() && playback.lyrics().front().text == "Lyric b";
        }));
        seeked_positions.clear();
        playback.seek(2.0);
        REQUIRE(wait_until([&] {
            return !seeked_positions.empty();
        }));
        REQUIRE(playback.position() < 4.0);

        lyrics_obs.clear();
        publish_obs.clear();
        seeked_positions.clear();
        delay_stream = true;
        playback.restore(std::move(snap));

        REQUIRE(gate.waiting());
        REQUIRE_FALSE(lyrics_obs.empty());
        assert_no_foreign_lyrics(lyrics_obs, "a", "Lyric b");
        assert_no_foreign_lyrics(publish_obs, "a", "Lyric b");
        for (const auto &o : lyrics_obs) {
            CHECK(o.track_id == "a");
            CHECK(o.position >= 7.5);
            CHECK_FALSE(o.advancing);
        }
        CHECK(playback.position() >= 7.5);

        gate.release();
        REQUIRE(wait_until([&] {
            return player.state() == audio::Player::State::playing && !seeked_positions.empty();
        }));
        CHECK(seeked_positions.back() >= 7.5);
        CHECK(playback.position() >= 7.5);
    }

    SUBCASE("paused remove, paused restore, and clear never flash previous lyrics on publish") {
        playback.toggle();
        REQUIRE(player.state() == audio::Player::State::paused);

        lyrics_obs.clear();
        publish_obs.clear();
        auto removed = playback.remove(0);
        REQUIRE_FALSE(removed.playing);
        REQUIRE(removed.position >= 7.5);
        assert_no_foreign_lyrics(publish_obs, "b", "Lyric a");
        assert_no_foreign_lyrics(lyrics_obs, "b", "Lyric a");
        REQUIRE(wait_until([&] {
            return !playback.lyrics().empty() && playback.lyrics().front().text == "Lyric b";
        }));

        lyrics_obs.clear();
        publish_obs.clear();
        playback.restore(std::move(removed));
        REQUIRE_FALSE(publish_obs.empty());
        assert_no_foreign_lyrics(publish_obs, "a", "Lyric b");
        assert_no_foreign_lyrics(lyrics_obs, "a", "Lyric b");
        CHECK(publish_obs.front().position >= 7.5);
        CHECK(playback.position() >= 7.5);

        REQUIRE(wait_until([&] {
            return !playback.lyrics().empty() && playback.lyrics().front().text == "Lyric a";
        }));
        lyrics_obs.clear();
        publish_obs.clear();
        playback.clear();
        REQUIRE_FALSE(publish_obs.empty());
        REQUIRE_FALSE(lyrics_obs.empty());
        for (const auto &o : publish_obs) {
            CHECK(o.track_id.empty());
            CHECK(o.first_lyric.empty());
        }
        CHECK(lyrics_obs.back().first_lyric.empty());
    }

    player.stop();
}

TEST_CASE("Playback retries once on HTTP 403 stream failure and releases spool when retries are exhausted") {
    std::ifstream input(LYREN_TEST_DATA "/tone.opus", std::ios::binary);
    const std::string opus{std::istreambuf_iterator<char>(input), {}};
    REQUIRE(opus.size() > 1024);

    test::Server server([&](std::string_view req) {
        if (req.starts_with("GET /ok")) {
            return test::ok(opus);
        }
        return std::string("HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    });

    ModelRig<> rig;
    bool allow_second = true;
    int stream_calls = 0;
    rig.service.on_stream = [&](Track, Quality) -> Task<Result<Stream>> {
        const int n = ++stream_calls;
        if (n == 2 && allow_second) {
            co_return Stream{.url = server.url() + "/ok"};
        }
        co_return Stream{.url = server.url() + "/expired"};
    };

    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);

    auto wait_until = [&](auto &&pred, std::chrono::milliseconds limit = 3000ms) {
        if (pred()) {
            return true;
        }
        bool expired = false;
        const auto guard = rig.loop.after(limit, [&] {
            expired = true;
            rig.loop.quit();
        });
        while (!expired && !pred()) {
            const auto tick = rig.loop.after(10ms, [&] {
                rig.loop.quit();
            });
            rig.loop.run();
            rig.loop.cancel(tick);
        }
        rig.loop.cancel(guard);
        return pred();
    };

    SUBCASE("a single HTTP 403 stream failure fetches a fresh URL and recovers") {
        playback.play({make_track("exp-1")}, 0);
        REQUIRE(wait_until([&] {
            const auto st = player.state();
            return stream_calls >= 2 && (st == audio::Player::State::playing || st == audio::Player::State::ended || st == audio::Player::State::failed);
        }));
        CHECK(stream_calls == 2);
        if (player.state() == audio::Player::State::failed && player.error() == "PipeWire is not running") {
            return;
        }
        CHECK((player.state() == audio::Player::State::playing || player.state() == audio::Player::State::ended));
        CHECK(rig.env.notices.empty());
    }

    SUBCASE("repeated HTTP 403 stops after one retry and surfaces a failure notice") {
        allow_second = false;
        playback.play({make_track("exp-2")}, 0);
        REQUIRE(wait_until([&] {
            return player.state() == audio::Player::State::failed && !rig.env.notices.empty();
        }));
        CHECK(stream_calls == 2);
        CHECK_FALSE(playback.playing());
        CHECK(player.spool() == nullptr);
    }

    player.stop();
}

TEST_CASE("Pins keeps an existing cached offline hash protected until a new quality download succeeds") {
    test::TempDir dir;
    test::ScopedEnv cache_home("XDG_CACHE_HOME", dir.path.c_str());
    struct RestorePinCache {
        uint64_t limit = audio::Spool::cache_limit();
        ~RestorePinCache() {
            audio::Spool::set_pinned_hashes({});
            audio::Spool::clear_cache(true);
            audio::Spool::set_cache_limit(limit);
        }
    } restore;

    ModelRig rig;
    Store store(":memory:");
    rig.env.store = &store;
    Pins pins(rig.env, true);

    const auto cache = paths::cache_dir() / "audio";
    std::filesystem::create_directories(cache);
    auto drain = [&] {
        rig.loop.post([&] {
            rig.loop.quit();
        });
        rig.loop.run();
    };

    const auto song = make_track("upgrade");
    const std::string h_low = audio::Spool::cache_hash("low");
    const std::string h_high = audio::Spool::cache_hash("high");
    pins.toggle_pin(song);
    {
        auto initial = pins.on_stream_download(song, "low");
        REQUIRE(initial);
        std::ofstream(cache / h_low).put('x');
        initial(true);
        drain();
    }
    REQUIRE(pins.is_cached(song));
    REQUIRE(pins.cached_hash(song) == h_low);
    REQUIRE(store.pinned_tracks().front().cache_hash == h_low);

    // Starting a higher-quality download must keep h_low cached, stored, and protected from eviction.
    auto upgrade = pins.on_stream_download(song, "high");
    REQUIRE(upgrade);
    CHECK(pins.is_cached(song));
    CHECK(pins.cached_hash(song) == h_low);
    CHECK(store.pinned_tracks().front().cache_hash == h_low);
    audio::Spool::clear_cache(false);
    CHECK(audio::Spool::is_hash_cached(h_low));

    // Dropping the callback (as Spool::close/~Spool does on skip) leaves h_low intact.
    upgrade = {};
    drain();
    CHECK(pins.is_cached(song));
    CHECK(pins.cached_hash(song) == h_low);
    CHECK(store.pinned_tracks().front().cache_hash == h_low);
    audio::Spool::clear_cache(false);
    CHECK(audio::Spool::is_hash_cached(h_low));

    // Explicit failure also keeps h_low intact.
    upgrade = pins.on_stream_download(song, "high");
    REQUIRE(upgrade);
    upgrade(false);
    drain();
    CHECK(pins.is_cached(song));
    CHECK(pins.cached_hash(song) == h_low);
    CHECK(store.pinned_tracks().front().cache_hash == h_low);

    // Reloading pins (pinning another track) keeps both h_low and pending h_high protected even with cache_limit == 0.
    upgrade = pins.on_stream_download(song, "high");
    REQUIRE(upgrade);
    pins.toggle_pin(make_track("second"));
    std::ofstream(cache / h_high).put('y');
    audio::Spool::set_cache_limit(0);
    CHECK(audio::Spool::is_hash_cached(h_low));
    CHECK(audio::Spool::is_hash_cached(h_high));

    // Completing h_high atomically swaps the pin to h_high and unpins h_low.
    upgrade(true);
    drain();
    CHECK(pins.is_cached(song));
    CHECK(pins.cached_hash(song) == h_high);
    const auto rows = store.pinned_tracks();
    const auto row = std::ranges::find_if(rows, [&](const Store::PinnedTrack &pt) {
        return same(pt.track, song);
    });
    REQUIRE(row != rows.end());
    CHECK(row->cache_hash == h_high);
    audio::Spool::clear_cache(false);
    CHECK(audio::Spool::is_hash_cached(h_high));
    CHECK_FALSE(audio::Spool::is_hash_cached(h_low));
}

TEST_CASE("Playback persists per-track quality, defaults untouched songs to highest available, and reloads seamlessly at live position") {
    ModelRig<> rig;
    Store store(":memory:");
    REQUIRE(store.open());
    rig.env.store = &store;
    rig.config.playback.lyric_fallback = false;
    rig.config.playback.trial = TrialMode::play;

    local::LocalLibrary local_lib(rig.loop);
    rig.env.local = &local_lib;
    test::Service kugou_srv;
    rig.env.providers.add(Source::kugou, kugou_srv);

    std::vector<Quality> netease_reqs;
    test::Gate netease_gate;
    bool delay_netease = true;
    Stream next_stream{.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "lossless"};
    rig.service.on_stream = [&](Track, Quality q) -> Task<Result<Stream>> {
        netease_reqs.push_back(q);
        if (delay_netease) {
            co_await netease_gate;
        }
        co_return next_stream;
    };
    kugou_srv.on_stream = [&](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3",
                         .level = "standard",
                         .available_qualities = static_cast<uint8_t>(quality_bit(Quality::standard) | quality_bit(Quality::exhigh) | quality_bit(Quality::lossless) |
                                                                     quality_bit(Quality::hires) | quality_bit(Quality::master))};
    };

    Library library(rig.env);
    audio::Player player(rig.loop, rig.http);
    SavedState saved;
    Playback playback(rig.env, player, true, saved);
    playback.connect(library);
    std::vector<double> seeked_positions;
    playback.on_seeked = [&](double song_at) {
        seeked_positions.push_back(song_at);
    };

    auto set_quality = [&](Quality q) {
        playback.set_track_quality(q);
    };

    // 1. Untouched tracks default to Quality::master; mid-fetch switch preserves pause/seek and toasts even on synchronous completion.
    const Track online{.id = "q1", .title = "Song", .artist = "Artist", .duration = 21};
    playback.play({online}, 0);
    REQUIRE(netease_reqs == std::vector{Quality::master});
    playback.seek(8.0);
    playback.toggle(); // pause while still fetching
    CHECK_FALSE(playback.playing());
    CHECK(playback.song_time() == doctest::Approx(8.0));

    set_quality(Quality::hires);
    CHECK(netease_reqs == std::vector{Quality::master, Quality::hires});
    CHECK_FALSE(playback.playing());
    CHECK(playback.song_time() == doctest::Approx(8.0));

    // Mid-fetch switch whose replacement stream resolves synchronously still notifies and persists the track quality.
    rig.env.notices.clear();
    delay_netease = false;
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "exhigh"};
    set_quality(Quality::exhigh);
    CHECK(store.track_quality(online) == Quality::exhigh);
    REQUIRE_FALSE(rig.env.notices.empty());
    CHECK(rig.env.notices.back().text.contains(quality_name("exhigh")));

    {
        const auto prev = rig.config.playback;
        rig.config.playback.crossfade = 3;
        playback.config_changed(&prev);
    }
    CHECK(netease_reqs.size() == 3);

    // 2. Idle/stopped tracks persist quality without reloading; active local tracks ignore quality changes.
    playback.stop();
    set_quality(Quality::lossless);
    CHECK(netease_reqs.size() == 3);
    CHECK(store.track_quality(online) == Quality::lossless);

    const Track local_track{.id = LYREN_TEST_DATA "/tone.flac", .title = "Local", .artist = "Artist", .duration = 1, .source = Source::local};
    playback.play({local_track}, 0);
    set_quality(Quality::standard);
    CHECK_FALSE(store.track_quality(local_track).has_value());
    playback.stop();

    // 2b. Lyric candidate lookup preserves a local track's own sibling LRC.
    test::TempDir local_dir;
    const auto lrc_audio = local_dir.path / "Midnight.flac";
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", lrc_audio);
    {
        std::ofstream lrc(local_dir.path / "Midnight.lrc");
        lrc << "[00:00.00]Local lyric line\n";
    }
    const Track local_lrc{.id = lrc_audio.string(), .title = "Midnight", .artist = "Artist", .duration = 1, .source = Source::local};
    {
        const auto cands = test::run(rig.loop, find_lyric_candidates(rig.env, local_lrc));
        REQUIRE_FALSE(cands.empty());
        CHECK(same(cands.front().track, local_lrc));
        CHECK(cands.front().lines.front().text == "Local lyric line");
    }

    // 3. KuGou track loaded with an unsupported tier (High 192k) must not wipe higher available tiers (320k..Master).
    const Track kg_song{.id = "kg-q", .title = "KuGou", .artist = "Artist", .duration = 21, .source = Source::kugou};
    store.set_track_quality(kg_song, Quality::higher);
    playback.play({kg_song}, 0);
    CHECK((playback.available_qualities() & quality_bit(Quality::exhigh)) != 0);
    CHECK((playback.available_qualities() & quality_bit(Quality::lossless)) != 0);
    CHECK((playback.available_qualities() & quality_bit(Quality::master)) != 0);
    playback.stop();

    // 4. Failed, ended, live, paused, per-song isolation, and trial-clip transitions.
    auto wait_until = [&](auto &&pred, std::chrono::milliseconds limit = 3000ms) {
        if (pred()) {
            return true;
        }
        bool expired = false;
        const auto guard = rig.loop.after(limit, [&] {
            expired = true;
            rig.loop.quit();
        });
        while (!expired && !pred()) {
            const auto tick = rig.loop.after(10ms, [&] {
                rig.loop.quit();
            });
            rig.loop.run();
            rig.loop.cancel(tick);
        }
        rig.loop.cancel(guard);
        return pred();
    };

    // Failed streams leave active_index() < 0; changing quality skips reload and clears stale stream_spec_.
    delay_netease = false;
    next_stream = {.url = "file://" LYREN_TEST_DATA "/missing-stream.mp3", .level = "lossless", .format = "flac", .bitrate = 1000};
    playback.play({online}, 0);
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::failed;
    }));
    CHECK(playback.active_index() < 0);
    CHECK(playback.level() == "lossless");
    const size_t reqs_before_failed = netease_reqs.size();
    set_quality(Quality::higher);
    CHECK(netease_reqs.size() == reqs_before_failed);
    CHECK(playback.level().empty());
    CHECK(playback.stream_spec().format.empty());
    CHECK(playback.stream_spec().bitrate == 0);

    netease_reqs.clear();
    store.set_track_quality(online, Quality::standard);
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "standard"};
    playback.play({online}, 0);
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::playing || player.state() == audio::Player::State::failed;
    }));
    if (player.state() == audio::Player::State::failed && player.error() == "PipeWire is not running") {
        player.stop();
        return;
    }
    REQUIRE(player.state() == audio::Player::State::playing);

    size_t seeks_before = seeked_positions.size();
    playback.seek(8.0);
    REQUIRE(wait_until([&] {
        return seeked_positions.size() > seeks_before;
    }));
    REQUIRE(playback.song_time() >= 7.5);

    // Switching quality while playing hot-swaps in the background without ever dropping into State::loading,
    // survives lyric changes, never snaps position back to 0:00, and keeps recent count intact.
    std::vector<double> observed_positions;
    bool saw_loading = false;
    playback.on_publish = [&] {
        observed_positions.push_back(playback.song_time());
        if (player.state() == audio::Player::State::loading) {
            saw_loading = true;
        }
    };
    const uint64_t recent_ver_before = playback.recent_version();
    delay_netease = true;
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "lossless"};
    seeks_before = seeked_positions.size();
    set_quality(Quality::lossless);
    REQUIRE(netease_gate.waiting());
    CHECK(playback.playing());
    CHECK(player.state() == audio::Player::State::playing);
    CHECK(playback.level() == "standard");
    // Changing/resetting lyrics while quality switch is in flight must not cancel the quality reload.
    playback.apply_lyric_candidate(Track{.id = "alt-lrc", .title = "Alt", .artist = "Artist"}, {{.time = 1.0, .text = "Line"}});
    playback.reset_lyric_candidate();
    delay_netease = false;
    netease_gate.release();
    REQUIRE(wait_until([&] {
        return seeked_positions.size() > seeks_before && player.state() == audio::Player::State::playing;
    }));
    CHECK_FALSE(saw_loading);
    CHECK(playback.playing());
    CHECK(playback.level() == "lossless");
    CHECK(playback.song_time() >= 7.5);
    CHECK(playback.recent_version() == recent_ver_before);
    CHECK(std::ranges::all_of(observed_positions, [](double pos) {
        return pos >= 7.0;
    }));
    CHECK(netease_reqs.back() == Quality::lossless);
    CHECK(store.track_quality(online) == Quality::lossless);
    playback.on_publish = {};

    // If the replacement quality stream fails to open/decode, the active quality keeps playing uninterrupted.
    rig.env.notices.clear();
    next_stream = {.url = "file:///nonexistent/lyren-bad-quality-swap.flac", .level = "hires"};
    set_quality(Quality::hires);
    REQUIRE(wait_until([&] {
        return !rig.env.notices.empty();
    }));
    CHECK(player.state() == audio::Player::State::playing);
    CHECK(playback.level() == "lossless");
    CHECK(store.track_quality(online) == Quality::lossless);

    // Downgrade to the same tier already playing skips audio reload, caps higher tiers, and notifies why it capped;
    // signing in later clears stale available_qualities_ so higher tiers can be selected again.
    rig.env.notices.clear();
    const size_t seeks_before_cap = seeked_positions.size();
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "lossless"};
    set_quality(Quality::master);
    CHECK(netease_reqs.back() == Quality::master);
    CHECK(player.state() == audio::Player::State::playing);
    CHECK(seeked_positions.size() == seeks_before_cap);
    CHECK(playback.level() == "lossless");
    CHECK((playback.available_qualities() & quality_bit(Quality::lossless)) != 0);
    CHECK((playback.available_qualities() & quality_bit(Quality::hires)) == 0);
    CHECK((playback.available_qualities() & quality_bit(Quality::master)) == 0);
    REQUIRE_FALSE(rig.env.notices.empty());
    CHECK(rig.env.notices.back().text.contains(quality_name("lossless")));

    rig.service.signed_in = true;
    spawn(library.load(Source::netease));
    CHECK(playback.available_qualities() == 0);

    // Per-song isolation: lowering song A to standard leaves untouched song B at highest available (master),
    // and jumping back to song A restores its saved standard tier.
    const Track song_b{.id = "q-other", .title = "Other", .artist = "Artist", .duration = 21};
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "standard"};
    seeks_before = seeked_positions.size();
    set_quality(Quality::standard);
    REQUIRE(wait_until([&] {
        return seeked_positions.size() > seeks_before && player.state() == audio::Player::State::playing;
    }));
    CHECK(store.track_quality(online) == Quality::standard);

    // Per-song playback speed isolation: speeding up song A persists only for song A,
    // switching to song B resets live speed to 1.0x, and returning to song A restores 1.5x.
    playback.set_speed(1.5f);
    CHECK(playback.speed() == doctest::Approx(1.5f));
    CHECK(store.track_speed(online).value_or(0.f) == doctest::Approx(1.5f));

    netease_reqs.clear();
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "master"};
    playback.play({online, song_b}, 1);
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::playing;
    }));
    CHECK(netease_reqs.back() == Quality::master);
    CHECK(playback.level() == "master");
    CHECK(playback.speed() == doctest::Approx(1.0f));
    CHECK_FALSE(store.track_speed(song_b).has_value());

    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "standard"};
    playback.jump(0);
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::playing && playback.level() == "standard";
    }));
    CHECK(netease_reqs.back() == Quality::standard);
    CHECK(playback.speed() == doctest::Approx(1.5f));
    playback.set_speed(1.0f);
    CHECK_FALSE(store.track_speed(online).has_value());

    // Switching quality while paused keeps the track paused at the same position.
    seeks_before = seeked_positions.size();
    playback.seek(8.0);
    REQUIRE(wait_until([&] {
        return seeked_positions.size() > seeks_before;
    }));
    playback.toggle();
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::paused;
    }));
    const double paused_at = playback.song_time();
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "hires"};
    seeks_before = seeked_positions.size();
    set_quality(Quality::hires);
    REQUIRE(wait_until([&] {
        return seeked_positions.size() > seeks_before && player.state() == audio::Player::State::paused;
    }));
    CHECK_FALSE(playback.playing());
    CHECK(player.state() == audio::Player::State::paused);
    CHECK(playback.level() == "hires");
    CHECK(playback.song_time() == doctest::Approx(paused_at).epsilon(0.5));

    // Trial clip (trial_start = 10s, file_pos = 5s -> song_time = 15s):
    // staying in the same clip window keeps file_pos = 5s; upgrading to a full stream seeks to song_time = 15s;
    // falling onto a different trial window restarts cleanly at clip start instead of jumping past EOF.
    const Track long_song{.id = "q2", .title = "Trial Song", .artist = "Artist", .duration = 180};
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "standard", .trial_start = 10.0, .trial = true};
    playback.play({long_song}, 0);
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::playing;
    }));
    playback.toggle();
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::paused;
    }));
    seeks_before = seeked_positions.size();
    playback.seek(15.0);
    REQUIRE(wait_until([&] {
        return seeked_positions.size() > seeks_before;
    }));
    CHECK(playback.position() == doctest::Approx(5.0).epsilon(0.5));
    CHECK(playback.song_time() == doctest::Approx(15.0).epsilon(0.5));

    // Rapid double quality switch on a trial clip supersedes the in-flight reload and preserves clip position.
    delay_netease = true;
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "exhigh", .trial_start = 10.0, .trial = true};
    seeks_before = seeked_positions.size();
    set_quality(Quality::standard);
    REQUIRE(netease_gate.waiting());
    CHECK(playback.song_time() == doctest::Approx(15.0).epsilon(0.5));
    set_quality(Quality::exhigh);
    REQUIRE(netease_gate.waiting());
    CHECK(playback.song_time() == doctest::Approx(15.0).epsilon(0.5));
    delay_netease = false;
    netease_gate.release();
    REQUIRE(wait_until([&] {
        return seeked_positions.size() > seeks_before && player.state() == audio::Player::State::paused;
    }));
    CHECK_FALSE(playback.playing());
    CHECK(playback.level() == "exhigh");
    CHECK(playback.position() == doctest::Approx(5.0).epsilon(0.5));
    CHECK(playback.song_time() == doctest::Approx(15.0).epsilon(0.5));

    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "lossless", .trial_start = 0.0, .trial = false};
    seeks_before = seeked_positions.size();
    set_quality(Quality::lossless);
    REQUIRE(wait_until([&] {
        return seeked_positions.size() > seeks_before && player.state() == audio::Player::State::paused;
    }));
    CHECK(playback.position() == doctest::Approx(15.0).epsilon(0.5));
    CHECK(playback.song_time() == doctest::Approx(15.0).epsilon(0.5));

    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "master", .trial_start = 30.0, .trial = true};
    set_quality(Quality::master);
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::paused && playback.level() == "master";
    }));
    CHECK(playback.position() == doctest::Approx(0.0).epsilon(0.25));
    CHECK(playback.song_time() == doctest::Approx(30.0).epsilon(0.25));

    // Ended streams (after_track sleep timer) leave active_index() < 0; changing quality skips reload and clears stale stream_spec_.
    next_stream = {.url = "file://" LYREN_TEST_DATA "/tone.flac", .level = "lossless", .format = "flac", .bitrate = 1000};
    playback.play({Track{.id = "q3", .title = "Short", .artist = "Artist", .duration = 1}}, 0);
    playback.set_sleep_after_track();
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::ended;
    }));
    CHECK(playback.active_index() < 0);
    CHECK(playback.level() == "lossless");
    const size_t reqs_before_ended = netease_reqs.size();
    set_quality(Quality::standard);
    CHECK(netease_reqs.size() == reqs_before_ended);
    CHECK(playback.level().empty());
    CHECK(playback.stream_spec().format.empty());
    CHECK(playback.stream_spec().bitrate == 0);

    // Default audio quality in config governs untouched tracks, hot-swaps active tracks without writing a per-track
    // override, preserves explicit per-track overrides, skips redundant reloads when already at the clamped tier, and
    // clears a track's override row once switched back to the current default.
    const Track def_track{.id = "q-default-a", .title = "Default A", .artist = "Artist", .duration = 21};
    const Track ovr_track{.id = "q-override-b", .title = "Override B", .artist = "Artist", .duration = 21};
    auto set_default_quality = [&](Quality q) {
        const Config::Playback prev = rig.config.playback;
        rig.config.playback.quality = q;
        playback.config_changed(&prev);
    };

    rig.config.playback.quality = Quality::exhigh;
    netease_reqs.clear();
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3",
                   .level = "exhigh",
                   .available_qualities =
                       static_cast<uint8_t>(quality_bit(Quality::standard) | quality_bit(Quality::higher) | quality_bit(Quality::exhigh) | quality_bit(Quality::lossless))};
    playback.play({def_track, ovr_track}, 0);
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::playing && playback.level() == "exhigh";
    }));
    CHECK(netease_reqs.back() == Quality::exhigh);
    CHECK_FALSE(store.track_quality(def_track).has_value());

    // Raising default quality hot-swaps the untouched track seamlessly without writing a per-track override or toasting.
    rig.env.notices.clear();
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3",
                   .level = "lossless",
                   .available_qualities =
                       static_cast<uint8_t>(quality_bit(Quality::standard) | quality_bit(Quality::higher) | quality_bit(Quality::exhigh) | quality_bit(Quality::lossless))};
    seeks_before = seeked_positions.size();
    set_default_quality(Quality::lossless);
    REQUIRE(wait_until([&] {
        return seeked_positions.size() > seeks_before && playback.level() == "lossless" && player.state() == audio::Player::State::playing;
    }));
    CHECK(netease_reqs.back() == Quality::lossless);
    CHECK_FALSE(store.track_quality(def_track).has_value());
    CHECK(rig.env.notices.empty());

    // Raising default further to master when the track only supports up to lossless skips redundant stream requests.
    const size_t reqs_at_cap = netease_reqs.size();
    set_default_quality(Quality::master);
    CHECK(netease_reqs.size() == reqs_at_cap);
    CHECK(playback.level() == "lossless");

    // Switching a track manually stores an override; switching it back to the current default clears that override row.
    set_default_quality(Quality::lossless);
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "standard"};
    seeks_before = seeked_positions.size();
    set_quality(Quality::standard);
    REQUIRE(wait_until([&] {
        return seeked_positions.size() > seeks_before && playback.level() == "standard";
    }));
    CHECK(store.track_quality(def_track) == Quality::standard);

    // While overridden, changing the global default must leave the active track untouched.
    const size_t reqs_with_override = netease_reqs.size();
    set_default_quality(Quality::exhigh);
    CHECK(netease_reqs.size() == reqs_with_override);
    CHECK(playback.level() == "standard");

    // Picking the current global default clears the per-track override so subsequent default changes apply again.
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "exhigh"};
    seeks_before = seeked_positions.size();
    set_quality(Quality::exhigh);
    REQUIRE(wait_until([&] {
        return seeked_positions.size() > seeks_before && playback.level() == "exhigh";
    }));
    CHECK_FALSE(store.track_quality(def_track).has_value());

    // Untouched pinned tracks follow config.playback.quality rather than hardcoding master.
    {
        Pins pins(rig.env, false);
        netease_reqs.clear();
        next_stream = {.url = "", .level = "exhigh"};
        pins.set_tracks({&ovr_track, 1}, true);
        REQUIRE_FALSE(netease_reqs.empty());
        CHECK(netease_reqs.back() == Quality::exhigh);
    }

    // Mixed online <-> local playback switches cleanly in both directions, loads local LRC, and records both in device recent history.
    next_stream = {.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "exhigh"};
    playback.play({def_track, local_lrc}, 0);
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::playing && playback.current() && same(*playback.current(), def_track);
    }));
    playback.skip(1);
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::playing && playback.current() && same(*playback.current(), local_lrc) && !playback.lyrics().empty();
    }));
    CHECK(playback.lyrics().front().text == "Local lyric line");
    REQUIRE(playback.recent().size() >= 2);
    CHECK(same(playback.recent()[0], local_lrc));
    CHECK(same(playback.recent()[1], def_track));
    playback.skip(1);
    REQUIRE(wait_until([&] {
        return player.state() == audio::Player::State::playing && playback.current() && same(*playback.current(), def_track);
    }));

    player.stop();
}
