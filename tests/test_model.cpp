#include <doctest/doctest.h>
#include <taglib/fileref.h>
#include <taglib/tag.h>
#include <taglib/tpropertymap.h>

#include <fstream>
#include <future>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "app/env.hpp"
#include "async.hpp"
#include "http_server.hpp"
#include "service.hpp"
#include "temp_dir.hpp"
#include "app/model/accounts.hpp"
#include "app/model/browser.hpp"
#include "app/model/comments.hpp"
#include "app/model/fetch.hpp"
#include "app/model/library.hpp"
#include "app/model/local_playlists.hpp"
#include "app/model/matcher.hpp"
#include "app/model/pins.hpp"
#include "app/model/playback.hpp"
#include "app/model/social.hpp"
#include "app/model/updates.hpp"
#include "app/state.hpp"
#include "app/store.hpp"
#include "local/local.hpp"
#include "sys/paths.hpp"

using namespace lyren;

namespace {

    struct LibraryService : test::Service {
        Account current_account{.id = "u1", .name = "Alice"};
        std::vector<Card> playlists;
        test::Gate write;
        bool fail_writes = false;
        int like_calls = 0;
        std::vector<std::string> deleted_playlists;
        std::vector<std::pair<std::string, bool>> collected_playlist_calls;
        std::optional<PlaylistInfo> playlist_detail;

        Task<Result<Account>> account() override {
            co_return current_account;
        }
        Task<Result<std::pair<Card, std::vector<Card>>>> user_playlists(std::string) override {
            co_return std::pair{Card{.id = "liked", .owned = true}, playlists};
        }
        Task<Result<PlaylistInfo>> playlist(Card card) override {
            if (playlist_detail) {
                co_return *playlist_detail;
            }
            co_return co_await test::Service::playlist(std::move(card));
        }
        Task<Result<void>> collect_playlist(std::string id, bool on) override {
            collected_playlist_calls.emplace_back(std::move(id), on);
            co_return Result<void>{};
        }
        Task<Result<std::vector<Card>>> collected_playlists() override {
            co_return std::vector<Card>{};
        }
        Task<Result<void>> like(Track, bool) override {
            ++like_calls;
            co_await write;
            if (fail_writes) {
                co_return std::unexpected("write rejected");
            }
            co_return Result<void>{};
        }
        Task<Result<void>> delete_playlist(std::string id) override {
            deleted_playlists.push_back(id);
            co_await write;
            if (fail_writes) {
                co_return std::unexpected("write rejected");
            }
            std::erase_if(playlists, [&](const Card &card) {
                return card.id == id;
            });
            co_return Result<void>{};
        }
    };

    template <class P = test::Service>
    struct ModelRig {
        Loop loop;
        net::Http http;
        Config config;
        double clock = 100.0;
        P service;
        test::Service other;
        Env env{.loop = loop,
                .http = http,
                .providers = {service, other, other, other, other},
                .config = config,
                .redraw = [] {},
                .now =
                    [this] {
                        return clock;
                    }};
    };

    Track make_track(std::string id) {
        return {.id = std::move(id), .title = "Song", .artist = "Artist", .duration = 180};
    }

} // namespace

TEST_CASE("Fetch, Paged, and LruCache maintain freshness, paging, and eviction") {
    Fetch f;
    f.begin();
    f.succeed(50.0, true);
    CHECK_FALSE(f.due(80.0, 60.0, 10.0));
    CHECK(f.due(110.0, 60.0, 10.0));
    f.stale = true;
    CHECK(f.due(60.0, 60.0, 10.0));
    f.begin(true);
    f.fail("timeout", 70.0, true, 15.0);
    CHECK(f.error.empty());
    CHECK_FALSE(f.due(80.0, 60.0, 10.0));
    CHECK(f.due(85.0, 60.0, 10.0));

    Paged<int> p;
    p.error = "first failed";
    CHECK_FALSE(p.open());
    CHECK(p.open(true));
    p.error.clear();
    p.append(std::vector{1, 2}, "c1", true, 10.0, 5);
    CHECK(p.page == 1);
    CHECK(p.items == std::vector{1, 2});
    p.append(std::vector{3}, "", false, 20.0, 0);
    CHECK(p.page == 2);
    CHECK(p.total == 5);
    CHECK_FALSE(p.open(true));

    LruCache<int, 3> cache;
    cache.push(1);
    cache.push(2);
    cache.push(3);
    REQUIRE(cache.find(
                [](int x) {
                    return x == 1;
                },
                true) != nullptr);
    cache.push(4); // evicts 2 (LRU), keeps 3, 1, 4
    CHECK(cache.find(
              [](int x) {
                  return x == 2;
              },
              false) == nullptr);
    CHECK(cache.find(
              [](int x) {
                  return x == 1;
              },
              false) != nullptr);
    CHECK(cache.find(
              [](int x) {
                  return x == 4;
              },
              false) != nullptr);
}

TEST_CASE("Library radio_loading never strands when account changes mid-fetch") {
    ModelRig<LibraryService> rig;
    Library lib(rig.env);
    test::Gate fm;
    rig.service.on_fm = [&]() -> Task<Result<std::vector<Track>>> {
        if (rig.service.current_account.id == "u1") {
            co_await fm;
        }
        co_return std::vector{make_track("fm1"), make_track("fm2")};
    };
    spawn(lib.load(Source::netease));
    REQUIRE(lib.shelf(Source::netease).account.has_value());
    CHECK(lib.shelf(Source::netease).account->id == "u1");

    // Start slow radio fetch, then switch account so Library::load triggers reset().
    spawn(lib.load_radio(Source::netease));
    CHECK(lib.shelf(Source::netease).radio_loading);
    rig.service.current_account = {.id = "u2", .name = "Bob"};
    spawn(lib.load(Source::netease));
    fm.release();

    // The old radio fetch belonged to u1 (old radio_gen) and was discarded; radio_loading must be false.
    CHECK(lib.shelf(Source::netease).account->id == "u2");
    CHECK_FALSE(lib.shelf(Source::netease).radio_loading);
    CHECK(lib.shelf(Source::netease).radio.empty());

    // A fresh radio fetch now succeeds cleanly.
    spawn(lib.load_radio(Source::netease));
    CHECK_FALSE(lib.shelf(Source::netease).radio_loading);
    CHECK(lib.shelf(Source::netease).radio.size() == 2);
}

TEST_CASE("Library optimistic likes roll back on failure and reconcile with server reads") {
    ModelRig<LibraryService> rig;
    Library lib(rig.env);
    const Track t = make_track("t1");

    lib.toggle_like(t);
    CHECK(lib.liked(t));
    CHECK(lib.liked_at(t) == rig.clock);
    rig.service.write.release();
    CHECK(lib.liked(t));
    CHECK(rig.service.like_calls == 1);

    // Server write failure rolls back the optimistic unlike.
    rig.service.fail_writes = true;
    lib.toggle_like(t);
    CHECK_FALSE(lib.liked(t));
    rig.service.write.release();
    CHECK(lib.liked(t));

    // Reconciling a stale read (older revision) does not overwrite a confirmed newer write.
    const uint64_t stale_rev = 0;
    CHECK(lib.reconcile(Source::netease, Library::Preference::song, t.id, false, stale_rev));
    CHECK(lib.liked(t));
    // Reconciling a newer read updates confirmed state.
    const uint64_t fresh_rev = lib.shelf(Source::netease).preference_gen;
    CHECK_FALSE(lib.reconcile(Source::netease, Library::Preference::song, t.id, false, fresh_rev));
    CHECK_FALSE(lib.liked(t));
}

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

TEST_CASE("Browser search_on and open_mention resolve profiles, fall back to search, and cancel stale lookups") {
    ModelRig rig;
    Library lib(rig.env);
    Social social(rig.env, lib);
    Browser browser(rig.env, lib, social, Source::netease);

    test::Gate gate;
    bool delay = false;
    std::vector<Card> users;
    rig.service.on_search = [&](std::string, SearchKind kind, int, int) -> Task<Result<Batch>> {
        if (delay) {
            co_await gate;
        }
        if (kind == SearchKind::users) {
            co_return Batch{.cards = users, .total = static_cast<int>(users.size())};
        }
        co_return Batch{};
    };

    // Exact case-insensitive match opens the user's profile directly.
    users = {
        {.kind = CardKind::user, .source = Source::netease, .id = "u-1", .title = "Other"},
        {.kind = CardKind::user, .source = Source::netease, .id = "u-ada", .title = "Ada"},
    };
    browser.open_mention(Source::netease, "ada");
    CHECK(browser.route().page == Page::profile);
    CHECK(browser.route().card.id == "u-ada");

    // Ambiguous non-exact results fall back to Search on the Users tab.
    users = {
        {.kind = CardKind::user, .source = Source::netease, .id = "u-1", .title = "Ada One"},
        {.kind = CardKind::user, .source = Source::netease, .id = "u-2", .title = "Ada Two"},
    };
    browser.open_mention(Source::netease, "Ada");
    CHECK(browser.route().page == Page::search);
    CHECK(browser.searched() == "Ada");
    REQUIRE(browser.route().search != nullptr);
    CHECK(browser.route().search->tab == 4);

    // Navigating away while a mention lookup is in flight cancels the stale navigation.
    delay = true;
    users = {{.kind = CardKind::user, .source = Source::netease, .id = "u-late", .title = "Late"}};
    browser.open_mention(Source::netease, "Late");
    browser.open(Page::settings);
    gate.release();
    CHECK(browser.route().page == Page::settings);

    // search_on switches platform and sets query + tab.
    delay = false;
    browser.search_on(Source::netease, "NightTrain", 0);
    CHECK(browser.route().page == Page::search);
    CHECK(browser.searched() == "NightTrain");
    REQUIRE(browser.route().search != nullptr);
    CHECK(browser.route().search->tab == 0);
}

TEST_CASE("Browser navigation, selection, playlist deletion, and async album collection") {
    ModelRig<LibraryService> rig;
    Library lib(rig.env);
    Social social(rig.env, lib);
    Browser browser(rig.env, lib, social, Source::netease);

    const Card pl{.kind = CardKind::playlist, .source = Source::netease, .id = "pl1", .title = "Mix", .owned = true};
    const Card alb{.kind = CardKind::album, .source = Source::netease, .id = "al1", .title = "Album"};
    rig.service.playlists = {pl};
    spawn(lib.load(Source::netease));

    browser.open(pl);
    CHECK(browser.route().page == Page::playlist);
    CHECK(browser.can_go_back());

    // Opening album triggers async collection load without blocking album() itself.
    test::Gate albums;
    int collection_reads = 0;
    rig.service.on_collected_albums = [&]() -> Task<Result<std::vector<Card>>> {
        ++collection_reads;
        co_await albums;
        co_return std::vector{alb};
    };
    browser.open(alb);
    CHECK(browser.route().page == Page::album);
    REQUIRE(browser.route().list != nullptr);
    REQUIRE(browser.route().list->album.artist == "Mira Chen");
    const auto reported = browser.route().list->album.collected;
    CHECK_FALSE(reported.has_value());
    CHECK_FALSE(lib.kept(Source::netease, Library::Preference::album, "al1", reported).has_value());
    albums.release();
    rig.service.on_collected_albums = nullptr;
    CHECK(collection_reads == 1);
    CHECK(lib.kept(Source::netease, Library::Preference::album, "al1", reported) == true);
    CHECK(lib.kept(Source::netease, Library::Preference::album, "other", std::nullopt) == false);

    // Back / forward navigation.
    CHECK(browser.back());
    CHECK(browser.route().page == Page::playlist);
    CHECK(browser.forward());
    CHECK(browser.route().page == Page::album);

    // Deleting a playlist purges it from history and forwards.
    CHECK(browser.back());
    CHECK(browser.route().page == Page::playlist);
    rig.service.fail_writes = true;
    browser.delete_playlist(pl);
    CHECK(browser.route().page == Page::playlist);
    rig.service.write.release();
    CHECK(browser.route().page == Page::playlist);
    CHECK(browser.can_go_forward());
    rig.service.fail_writes = false;
    browser.delete_playlist(pl);
    CHECK(browser.route().page == Page::playlist);
    rig.service.write.release();
    CHECK(browser.route().page == Page::recommend);
    REQUIRE(browser.forward());
    CHECK(browser.route().card.id == alb.id);
    CHECK_FALSE(browser.forward());
    CHECK(rig.service.deleted_playlists == std::vector<std::string>{"pl1", "pl1"});

    // Selection range & choose_all.
    const std::vector<Track> tracks{make_track("1"), make_track("2"), make_track("3"), make_track("4")};
    browser.selection().list = &tracks;
    browser.choose(tracks, 1, false);
    browser.choose(tracks, 3, true);
    auto picked = browser.selection().of(tracks);
    REQUIRE(picked.size() == 3);
    CHECK(picked[0].id == "2");
    CHECK(picked[2].id == "4");
    browser.choose_all(tracks);
    CHECK(browser.selection().chosen.size() == 4);

    // A mixed playlist may contain the same numeric ID from different services and servers.
    const std::vector<Track> mixed{{.id = "42"},
                                   {.id = "42", .source = Source::qq},
                                   {.id = "42", .source = Source::subsonic, .instance = "home"},
                                   {.id = "42", .source = Source::subsonic, .instance = "work"}};
    const std::vector<uint32_t> order{3, 1, 0, 2};
    const TrackView sorted(mixed, &order);
    browser.reset_selection();
    browser.choose(sorted, 0, false);
    browser.choose(sorted, 1, true);
    const auto selection = browser.selection().of(sorted);
    REQUIRE(selection.size() == 2);
    CHECK(selection.front().instance == "work");
    CHECK(selection.back().source == Source::qq);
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

TEST_CASE("route and shelf caches reuse data, preserve stale reads and retry after backoff") {
    ModelRig rig;
    Library library(rig.env);
    Social social(rig.env, library);
    Browser browser(rig.env, library, social, Source::netease);
    spawn(library.load(Source::netease));
    int track_fetches = 0, daily_fetches = 0, radar_fetches = 0, album_fetches = 0, artist_fetches = 0, profile_fetches = 0, collection_fetches = 0, recent_fetches = 0;
    bool fail_tracks = false, fail_collection = false;
    rig.service.on_tracks = [&](Card card) -> Task<Result<std::vector<Track>>> {
        ++track_fetches;
        if (fail_tracks) {
            co_return std::unexpected("Temporary error");
        }
        std::vector<Track> out;
        for (int i = 0; i < 24; ++i) {
            Track t = test::Service::song(i);
            t.id = card.id + "-s" + std::to_string(i);
            out.push_back(std::move(t));
        }
        co_return out;
    };
    rig.service.features.daily.songs = [&]() -> Task<Result<std::vector<Track>>> {
        ++daily_fetches;
        co_return std::vector<Track>{test::Service::song(0), test::Service::song(1), test::Service::song(2)};
    };
    rig.service.features.radar = [&]() -> Task<Result<std::vector<Track>>> {
        ++radar_fetches;
        co_return std::vector<Track>{test::Service::song(2), test::Service::song(3)};
    };
    rig.service.features.recent_plays = [&]() -> Task<Result<std::vector<Track>>> {
        ++recent_fetches;
        co_return std::vector<Track>{test::Service::song(4), test::Service::song(1)};
    };
    rig.service.on_album = [&](std::string) -> Task<Result<AlbumInfo>> {
        ++album_fetches;
        co_return AlbumInfo{.artist = "Mira Chen", .artist_id = "art-1", .date = "2026-01-01", .collected = false, .tracks = {test::Service::song(0), test::Service::song(1)}};
    };
    rig.service.on_artist = [&](std::string id) -> Task<Result<ArtistInfo>> {
        ++artist_fetches;
        co_return ArtistInfo{.name = "Artist " + id, .songs = 10, .albums = 2};
    };
    rig.service.on_profile = [&](std::string uid) -> Task<Result<Profile>> {
        ++profile_fetches;
        co_return Profile{.id = uid, .name = uid == test::Service::self ? "Mira Chen" : "Ada Lovelace", .follows = 10, .fans = 20};
    };
    rig.service.on_collected_albums = [&]() -> Task<Result<std::vector<Card>>> {
        ++collection_fetches;
        if (fail_collection) {
            co_return std::unexpected("Collection down");
        }
        co_return std::vector<Card>{
            {.kind = CardKind::album, .id = "alb-1", .title = "Harbour Tapes", .subtitle = "Mira Chen", .count = 10, .count_kind = Card::Count::songs},
        };
    };

    // 1. Built-in pages (liked, daily, radar), dynamic playlists, albums, artists, and profiles reuse caches via open().
    browser.open(Page::liked);
    const auto liked_list = browser.route().list;
    REQUIRE(liked_list != nullptr);
    CHECK(track_fetches == 1);
    browser.open(Page::daily);
    CHECK(daily_fetches == 1);
    REQUIRE(browser.back());
    CHECK(browser.route().list == liked_list);
    CHECK(track_fetches == 1);

    // Re-opening Liked songs via open() (sidebar) or via its playlist card reuses the exact cached TrackList.
    browser.open(Page::radar);
    CHECK(radar_fetches == 1);
    browser.open(Page::liked);
    CHECK(browser.route().list == liked_list);
    CHECK(track_fetches == 1);
    browser.open(Page::recommend);
    browser.open(Page::playlist, library.shelf(Source::netease).liked);
    CHECK(browser.route().page == Page::liked);
    CHECK(browser.route().list == liked_list);
    CHECK(track_fetches == 1);

    // Dynamic playlists, albums, and artists reuse LRU cache entries across open().
    const Card pl1{.kind = CardKind::playlist, .source = Source::netease, .id = "pl-1", .title = "Evening Mix"};
    const Card alb1{.kind = CardKind::album, .source = Source::netease, .id = "alb-1", .title = "Harbour Tapes"};
    const Card art1{.kind = CardKind::artist, .source = Source::netease, .id = "art-1", .title = "Mira Chen"};
    browser.open(pl1);
    const auto pl1_list = browser.route().list;
    CHECK(track_fetches == 2);
    browser.open(alb1);
    CHECK(album_fetches == 1);
    browser.open(art1);
    const auto art1_ptr = browser.route().artist;
    CHECK(artist_fetches == 1);
    browser.open(pl1);
    CHECK(browser.route().list == pl1_list);
    CHECK(track_fetches == 2);
    browser.open(alb1);
    CHECK(album_fetches == 1);
    browser.open(art1);
    CHECK(browser.route().artist == art1_ptr);
    CHECK(artist_fetches == 1);

    // 2. Collection 60s SWR keeps cached cards on transient refresh failure and Library::kept consults loaded collection.
    browser.open(Page::collection);
    CHECK(collection_fetches == 1);
    CHECK(library.kept(Source::netease, Library::Preference::album, "alb-1", false) == true);
    browser.open(Page::recommend);
    browser.open(Page::collection);
    CHECK(collection_fetches == 1);

    rig.clock += 65.0;
    fail_collection = true;
    browser.open(Page::recommend);
    browser.open(Page::collection);
    CHECK(collection_fetches == 2);
    // Transient background failure keeps previously cached album cards intact and backs off for 15s.
    CHECK(library.shelf(Source::netease).collection[0].cards.size() == 1);
    browser.open(Page::recommend);
    browser.open(Page::collection);
    CHECK(collection_fetches == 2);
    fail_collection = false;

    // 3. Cloud recent plays are shared between Page::recent (Cloud) and Own Profile, and note_cloud_play prepends optimistically.
    library.shelf(Source::netease).recent_tab = 1;
    browser.open(Page::recent);
    CHECK(recent_fetches == 1);
    browser.open_own_profile();
    const auto own_prof = browser.route().profile;
    CHECK(profile_fetches == 1);
    CHECK(recent_fetches == 1);
    browser.open(Page::recommend);
    browser.open_own_profile();
    CHECK(browser.route().profile == own_prof);
    CHECK(profile_fetches == 1);
    // Profile More -> Refresh creates a fresh Social::Page while preserving the active section tab.
    social.show(own_prof, Social::Section::collection);
    browser.reload_profile();
    CHECK(browser.route().profile != own_prof);
    CHECK(browser.route().profile->section == Social::Section::collection);
    CHECK(profile_fetches == 2);
    library.note_cloud_play(test::Service::song(0), false);
    REQUIRE_FALSE(library.shelf(Source::netease).recent_plays.tracks.empty());
    CHECK(library.shelf(Source::netease).recent_plays.tracks.front().id == "song-0");

    // 4. Playlist SWR after 300s preserves since & tracks on silent failure with 15s backoff, then refreshes calmly.
    const double pl1_since = pl1_list->since;
    rig.clock += 310.0;
    fail_tracks = true;
    browser.open(pl1);
    CHECK(track_fetches == 3);
    CHECK(pl1_list->tracks.size() == 24);
    CHECK(pl1_list->error.empty());
    CHECK(pl1_list->since == doctest::Approx(pl1_since));
    // Backoff prevents immediate retry on rapid switch-back.
    browser.open(Page::recommend);
    browser.open(pl1);
    CHECK(track_fetches == 3);
    // After 15s backoff, silent SWR succeeds without changing since.
    rig.clock += 20.0;
    fail_tracks = false;
    browser.open(Page::recommend);
    browser.open(pl1);
    CHECK(track_fetches == 4);
    CHECK(pl1_list->since == doctest::Approx(pl1_since));

    browser.reload_list();
    CHECK(track_fetches == 5);

    // 5. Off-screen Kind::liked + reload_after_edit marks cached Liked songs stale and updates tracks immediately.
    rig.service.reload_after_edit = true;
    browser.open(Page::recommend);
    Track added = test::Service::song(4);
    added.id = "brand-new-like";
    library.toggle_like(added);
    CHECK(liked_list->tracks.front().id == "brand-new-like");
    CHECK(liked_list->stale);
    browser.open(Page::liked);
    CHECK(track_fetches == 6);
    CHECK_FALSE(liked_list->stale);

    // 6. Failed initial load retries automatically on re-entry.
    const Card pl_err{.kind = CardKind::playlist, .source = Source::netease, .id = "pl-err", .title = "Flaky"};
    fail_tracks = true;
    browser.open(pl_err);
    CHECK(track_fetches == 7);
    CHECK_FALSE(browser.route().list->error.empty());
    fail_tracks = false;
    browser.open(Page::recommend);
    browser.open(pl_err);
    CHECK(track_fetches == 8);
    CHECK(browser.route().list->error.empty());
    CHECK(browser.route().list->tracks.size() == 24);

    // 7. Sign-out / account reset (Kind::left) flushes all cached lists, artists, and profiles.
    library.reset(Source::netease);
    browser.open(art1);
    CHECK(artist_fetches == 2);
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

TEST_CASE("Store persists search history, cross-platform listening stats, and reference-counted offline pins") {
    Store store(":memory:");
    REQUIRE(store.open());

    // Search history dedup, ordering, prefix filter, remove, and clear.
    store.record_search("Night Train", 100);
    store.record_search("Radiohead", 200);
    store.record_search("Night Train", 300);
    const auto all_hist = store.search_history();
    REQUIRE(all_hist.size() == 2);
    CHECK(all_hist[0].query == "Night Train");
    CHECK(all_hist[0].count == 2);
    CHECK(all_hist[1].query == "Radiohead");
    const auto pref = store.search_history("nig");
    REQUIRE(pref.size() == 1);
    CHECK(pref[0].query == "Night Train");
    store.remove_search("Night Train");
    REQUIRE(store.search_history().size() == 1);
    store.clear_search_history();
    CHECK(store.search_history().empty());

    // Cross-platform listening stats across week / month / all ranges with collab artist splitting.
    const int64_t now = 1'700'000'000;
    Track t_ncm{.id = "n1", .title = "Night Train", .artist = "Mira Chen / YOASOBI", .artist_id = "art-mira", .duration = 200, .source = Source::netease};
    Track t_qq{.id = "q1", .title = "Slow Radio", .artist = "YOASOBI", .artist_id = "art-yoa", .duration = 180, .source = Source::qq};
    Track t_sub{.id = "s1", .title = "Home Tape", .artist = "Low Tide", .duration = 240, .source = Source::subsonic, .instance = "home"};
    store.record_listen(t_ncm, 180, true, now - 3600);       // within 7d
    store.record_listen(t_qq, 120, true, now - 10 * 86400);  // within 30d, outside 7d
    store.record_listen(t_sub, 200, true, now - 60 * 86400); // all time only
    store.record_listen(t_ncm, 90, false, now - 1800);       // within 7d (second listen to t_ncm)

    const auto week = store.listening_stats(Store::StatsRange::week, now);
    CHECK(week.total_plays == 2);
    CHECK(week.total_seconds == 270);
    CHECK(week.unique_tracks == 1);
    CHECK(week.unique_artists == 2); // Mira Chen + YOASOBI
    REQUIRE(week.by_source.size() == 1);
    CHECK(week.by_source[0].source_id == "netease");
    int64_t hour_sec_sum = 0;
    int hour_play_sum = 0;
    for (size_t h = 0; h < 24; ++h) {
        hour_sec_sum += week.by_hour[h];
        hour_play_sum += week.plays_by_hour[h];
    }
    CHECK(hour_sec_sum == 270);
    CHECK(hour_play_sum == 2);
    CHECK(week.active_days >= 1);

    const auto month = store.listening_stats(Store::StatsRange::month, now);
    CHECK(month.total_plays == 3);
    CHECK(month.total_seconds == 390);
    CHECK(month.by_source.size() == 2);
    REQUIRE_FALSE(month.top_artists.empty());
    CHECK(month.top_artists[0].name == "YOASOBI"); // 270 + 120 = 390s across both platforms

    const auto all = store.listening_stats(Store::StatsRange::all, now);
    CHECK(all.total_plays == 4);
    CHECK(all.total_seconds == 590);
    CHECK(all.unique_tracks == 3);
    CHECK(all.by_source.size() == 3);
    CHECK(all.active_days >= 3);

    // Offline pins: unpinning a playlist preserves manually pinned tracks and tracks in other pinned playlists.
    Card pl_a{.kind = CardKind::playlist, .source = Source::netease, .id = "pl-a", .title = "List A"};
    Card pl_b{.kind = CardKind::playlist, .source = Source::netease, .id = "pl-b", .title = "List B"};
    const std::array list_a{t_ncm, t_qq};
    const std::array list_b{t_qq, t_sub};
    store.set_list_pin(pl_a, list_a, true, now);
    store.set_list_pin(pl_b, list_b, true, now + 1);
    store.set_track_pin(t_ncm, true, now + 2);
    CHECK(store.pinned_tracks().size() == 3);
    CHECK(store.pinned_lists().size() == 2);

    store.set_list_pin(pl_a, {}, false, now + 3);
    CHECK(store.pinned_tracks().size() == 3); // t_ncm stays manual, t_qq stays via pl_b
    store.set_list_pin(pl_b, {}, false, now + 4);
    REQUIRE(store.pinned_tracks().size() == 1);
    CHECK(store.pinned_tracks()[0].track.id == "n1");
    store.update_pinned_cache(t_ncm, "ckey", "abc123");
    REQUIRE(store.pinned_tracks().size() == 1);
    CHECK(store.pinned_tracks()[0].cache_hash == "abc123");
    store.set_track_pin(t_ncm, false, now + 5);
    CHECK(store.pinned_tracks().empty());
}

TEST_CASE("ProviderRegistry isolates accountless local and multi-instance subsonic sources") {
    Loop loop;
    net::Http http;
    Config config;
    Store store(":memory:");
    double clock = 100.0;

    test::Service ncm;
    int local_account_calls = 0;

    struct AccountlessService : test::Service {
        int *account_calls = nullptr;
        Task<Result<Account>> account() override {
            if (account_calls) {
                ++(*account_calls);
            }
            co_return std::unexpected("should not call account");
        }
    } local_srv;
    local_srv.capabilities.accounts = false;
    local_srv.signed_in = false;
    local_srv.account_calls = &local_account_calls;

    test::Service sub_home, sub_work;
    sub_home.on_search = [](std::string q, SearchKind, int, int) -> Task<Result<Batch>> {
        Track t{.id = "dup-1", .title = "Home " + q, .artist = "HomeNAS", .duration = 200, .source = Source::subsonic, .instance = "home"};
        co_return Batch{.tracks = {std::move(t)}, .total = 1};
    };
    sub_work.on_search = [](std::string q, SearchKind, int, int) -> Task<Result<Batch>> {
        Track t{.id = "dup-1", .title = "Work " + q, .artist = "OfficeNAS", .duration = 200, .source = Source::subsonic, .instance = "work"};
        co_return Batch{.tracks = {std::move(t)}, .total = 1};
    };

    ProviderRegistry reg;
    reg.add(Source::netease, ncm);
    reg.add(Source::local, local_srv);
    reg.add(Source::subsonic, sub_home, "home", "Home Subsonic", "Home");
    reg.add(Source::subsonic, sub_work, "work", "Work Subsonic", "Work");

    Env env{.loop = loop,
            .http = http,
            .providers = std::move(reg),
            .config = config,
            .redraw = [] {},
            .now =
                [&] {
                    return clock;
                },
            .store = &store};

    Library library(env);
    Social social(env, library);
    Browser browser(env, library, social, Source::local);

    spawn(library.load(Source::local));
    CHECK(local_account_calls == 0);

    // Multi-instance Subsonic sources isolate search results and track identity even for the same track ID.
    browser.switch_platform(Source::subsonic, "home");
    CHECK(browser.active_id() == "subsonic:home");
    browser.query = "jazz";
    browser.search();
    REQUIRE(browser.results(0).tracks.size() == 1);
    const Track home_track = browser.results(0).tracks[0];
    CHECK(home_track.title == "Home jazz");

    browser.switch_platform(Source::subsonic, "work");
    CHECK(browser.active_id() == "subsonic:work");
    REQUIRE(browser.results(0).tracks.size() == 1);
    const Track work_track = browser.results(0).tracks[0];
    CHECK(work_track.title == "Work jazz");
    CHECK_FALSE(same(home_track, work_track));
    CHECK(key(home_track) != key(work_track));

    sub_home.on_tracks = [&](Card) -> Task<Result<std::vector<Track>>> {
        co_return std::vector{home_track};
    };
    sub_work.on_tracks = [&](Card) -> Task<Result<std::vector<Track>>> {
        co_return std::vector{work_track};
    };
    const Card list{.source = Source::subsonic, .instance = "home", .id = "shared"};
    browser.open(list);
    REQUIRE(browser.route().list->tracks.size() == 1);
    CHECK(same(browser.route().list->tracks.front(), home_track));
    browser.open({.source = Source::subsonic, .instance = "work", .id = list.id});
    REQUIRE(browser.route().list->tracks.size() == 1);
    CHECK(same(browser.route().list->tracks.front(), work_track));
    REQUIRE(browser.back());
    CHECK(same(browser.route().list->tracks.front(), home_track));
}

TEST_CASE("Browser cancels an in-flight catalog warm-up on destruction") {
    struct CatalogService : test::Service {
        test::Gate request;
        Task<Result<std::vector<Card>>> recommended_playlists() override {
            co_await request;
            co_return std::vector<Card>{};
        }
    };
    ModelRig<CatalogService> rig;
    Library library(rig.env);
    Social social(rig.env, library);
    {
        Browser browser(rig.env, library, social, Source::netease);
        browser.warm(Source::netease);
        rig.loop.after(220ms, [&] {
            rig.loop.quit();
        });
        rig.loop.run();
        REQUIRE(rig.service.request.waiting());
    }
    CHECK_FALSE(rig.service.request.waiting());
}

TEST_CASE("Browser merges search history with debounced provider suggestions and cancels stale lookups") {
    ModelRig rig;
    Store store(":memory:");
    rig.env.store = &store;
    Library library(rig.env);
    Social social(rig.env, library);
    Browser browser(rig.env, library, social, Source::netease);

    browser.query = "Night Train";
    browser.search();
    browser.query = "Nocturne";
    browser.search();

    // Empty input surfaces recent history newest-first.
    browser.update_suggestions("");
    REQUIRE(browser.suggestions().size() == 2);
    CHECK(browser.suggestions()[0].text == "Nocturne");
    CHECK(browser.suggestions()[0].from_history);
    CHECK(browser.suggestions()[1].text == "Night Train");

    // Prefix filters history immediately and merges deduplicated remote suggestions after debounce.
    test::Gate first_suggest;
    int suggest_calls = 0;
    rig.service.on_search_suggest = [&](std::string q) -> Task<Result<std::vector<std::string>>> {
        ++suggest_calls;
        if (q == "ni") {
            co_await first_suggest;
            co_return std::vector<std::string>{"Stale Result"};
        }
        co_return std::vector<std::string>{"night train", "Nightfall"};
    };

    browser.update_suggestions("ni");
    const auto quit_after = rig.loop.after(220ms, [&] {
        rig.loop.quit();
    });
    rig.loop.run();
    rig.loop.cancel(quit_after);
    CHECK(suggest_calls == 1);

    // User types further before first request resolves; stale response must be ignored.
    browser.update_suggestions("nig");
    const auto quit_after2 = rig.loop.after(220ms, [&] {
        rig.loop.quit();
    });
    rig.loop.run();
    rig.loop.cancel(quit_after2);
    first_suggest.release();

    CHECK(suggest_calls == 2);
    REQUIRE(browser.suggestions().size() == 2); // "Night Train" (history, deduped against "night train") + "Nightfall" (remote)
    CHECK(browser.suggestions()[0].text == "Night Train");
    CHECK(browser.suggestions()[0].from_history);
    CHECK(browser.suggestions()[1].text == "Nightfall");
    CHECK_FALSE(browser.suggestions()[1].from_history);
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

TEST_CASE("Browser search source switcher caches results per provider and cancels stale responses") {
    Loop loop;
    net::Http http;
    Config config;
    double clock = 100.0;

    test::Service ncm, qq;
    test::Gate qq_gate;
    int qq_calls = 0;
    ncm.on_search = [](std::string q, SearchKind, int, int) -> Task<Result<Batch>> {
        Track t{.id = "n-" + q, .title = "NCM " + q, .artist = "Artist", .duration = 200, .source = Source::netease};
        co_return Batch{.tracks = {std::move(t)}, .total = 1};
    };
    qq.on_search = [&](std::string q, SearchKind, int, int) -> Task<Result<Batch>> {
        ++qq_calls;
        if (q == "first") {
            co_await qq_gate;
        }
        Track t{.id = "q-" + q, .title = "QQ " + q, .artist = "Artist", .duration = 200, .source = Source::qq};
        co_return Batch{.tracks = {std::move(t)}, .total = 1};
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

    Library library(env);
    Social social(env, library);
    Browser browser(env, library, social, Source::netease);

    browser.query = "first";
    browser.search();
    CHECK(browser.search_source().source == Source::netease);
    CHECK(browser.active() == Source::netease);
    REQUIRE(browser.results(0).tracks.size() == 1);
    CHECK(browser.results(0).tracks[0].id == "n-first");

    // Switching search source loads QQ results without disturbing the global active platform.
    browser.switch_search_source(Source::qq);
    CHECK(browser.search_source().source == Source::qq);
    CHECK(browser.active() == Source::netease);
    CHECK(browser.results(0).loading);

    // Submitting a new search preserves the chosen search source and discards late responses from the prior query.
    browser.query = "second";
    browser.search();
    CHECK(browser.search_source().source == Source::qq);
    CHECK(browser.active() == Source::netease);
    qq_gate.release();

    REQUIRE(browser.results(0).tracks.size() == 1);
    CHECK(browser.results(0).tracks[0].id == "q-second");

    // Switching back and forth caches each platform's results without redundant reloads.
    browser.switch_search_source(Source::netease);
    REQUIRE(browser.results(0).tracks.size() == 1);
    CHECK(browser.results(0).tracks[0].id == "n-second");
    const int calls_before = qq_calls;
    browser.switch_search_source(Source::qq);
    CHECK(qq_calls == calls_before);
    REQUIRE(browser.results(0).tracks.size() == 1);
    CHECK(browser.results(0).tracks[0].id == "q-second");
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

TEST_CASE("LocalPlaylists persist mixed-platform playlists and roundtrip M3U8, JSON, and plain text") {
    ModelRig rig;
    Store store(":memory:");
    rig.env.store = &store;
    LocalPlaylists playlists(rig.env);

    const Track t1{.id = "n1", .title = "晴天", .artist = "周杰伦", .album = "叶惠美", .duration = 269, .source = Source::netease};
    const Track t2{.id = "q2", .title = "夜に駆ける", .artist = "YOASOBI", .album = "THE BOOK", .duration = 261, .source = Source::qq};
    const Track t3{.id = "/tmp/local.flac", .title = "Local Demo", .artist = "Indies", .duration = 180, .source = Source::local};

    const std::array init_tracks{t1, t2};
    const std::string id = playlists.create("Road Trip", init_tracks);
    REQUIRE_FALSE(id.empty());
    CHECK(playlists.cards().size() == 1);
    CHECK(playlists.cards()[0].title == "Road Trip");
    CHECK(playlists.cards()[0].count == 2);

    // Duplicate add is ignored while new track is appended.
    const std::array more_tracks{t1, t3};
    CHECK(playlists.add_tracks(id, more_tracks) == 1);
    auto list = playlists.tracks(id);
    REQUIRE(list.size() == 3);
    CHECK(list[0].id == "n1");
    CHECK(list[1].id == "q2");
    CHECK(list[2].id == "/tmp/local.flac");

    // Reorder persists across reads.
    REQUIRE(playlists.move_track(id, 2, 0));
    list = playlists.tracks(id);
    REQUIRE(list.size() == 3);
    CHECK(list[0].id == "/tmp/local.flac");
    CHECK(list[1].id == "n1");
    CHECK(list[2].id == "q2");

    // M3U8 roundtrip preserves exact Lyren track metadata.
    const std::string m3u8 = export_playlist_m3u8("Road Trip", list);
    const auto parsed_m3u8 = parse_playlist_import(m3u8);
    CHECK(parsed_m3u8.name == "Road Trip");
    REQUIRE(parsed_m3u8.entries.size() == 3);
    REQUIRE(parsed_m3u8.entries[1].track.has_value());
    CHECK(parsed_m3u8.entries[1].track->source == Source::netease);
    CHECK(parsed_m3u8.entries[1].track->id == "n1");

    // Both a URI and a relative native path identify the literal percent escape in this filename.
    test::TempDir dir;
    const auto percent_file = dir.path / "Demo%20 + mix.flac";
    std::ofstream(percent_file).put('x');
    const auto paths =
        parse_playlist_import(std::format("#EXTM3U\nfile://localhost{}/Demo%2520%20+%20mix.flac\nDemo%20 + mix.flac\n", dir.path.string()), PlaylistFormat::m3u8, dir.path);
    REQUIRE(paths.entries.size() == 2);
    for (const auto &entry : paths.entries) {
        CHECK(entry.local_path == percent_file.string());
    }

    // JSON roundtrip preserves full mixed track list.
    const std::string json = export_playlist_json("Road Trip", list);
    const auto parsed_json = parse_playlist_import(json);
    CHECK(parsed_json.name == "Road Trip");
    REQUIRE(parsed_json.entries.size() == 3);
    REQUIRE(parsed_json.entries[2].track.has_value());
    CHECK(parsed_json.entries[2].track->source == Source::qq);

    // Plain text export/import parses "Artist - Title" lines cleanly.
    const std::string txt = export_playlist_text(list);
    const auto parsed_txt = parse_playlist_import(txt);
    REQUIRE(parsed_txt.entries.size() == 3);
    CHECK(parsed_txt.entries[1].artist == "周杰伦");
    CHECK(parsed_txt.entries[1].title == "晴天");

    // Rename, remove track, and delete playlist.
    REQUIRE(playlists.rename(id, "Late Night"));
    CHECK(playlists.card(id)->title == "Late Night");
    const std::array rem_tracks{t1};
    CHECK(playlists.remove_tracks(id, rem_tracks).size() == 1);
    CHECK(playlists.tracks(id).size() == 2);
    REQUIRE(playlists.remove(id));
    CHECK(playlists.cards().empty());
}

TEST_CASE("playlist undo preserves later additions, moved rows and a re-added song's new metadata") {
    Store store(":memory:");
    auto a = make_track("a"), b = make_track("b"), c = make_track("c"), d = make_track("d");
    a.cover = "first";
    const auto id = store.create_local_playlist("Mix", std::array{a, b, c, d});
    const auto removed = store.remove_local_playlist_tracks(id, std::array{d, a, c});
    REQUIRE(removed.size() == 3);
    c.title = "Re-added";
    c.cover = "new";
    REQUIRE(store.add_local_playlist_tracks(id, std::array{c, make_track("extra")}) == 2);
    REQUIRE(store.move_local_playlist_track(id, 0, 1));
    REQUIRE(store.restore_local_playlist_tracks(id, removed));
    const auto restored = store.local_playlist_tracks(id);
    REQUIRE(restored.size() == 5);
    CHECK(restored[0].id == "a");
    CHECK(restored[1].title == "Re-added");
    CHECK(restored[2].id == "b");
    CHECK(restored[3].id == "d");
    CHECK(restored[4].id == "extra");
    CHECK(store.local_playlists().front().cover == "first");
    REQUIRE(store.delete_local_playlist(id));
    CHECK_FALSE(store.restore_local_playlist_tracks(id, removed));
    CHECK(store.local_playlists().empty());
}

TEST_CASE("local playlists keep distinct instance and track IDs when appending overlapping batches") {
    Store store(":memory:");
    const Track first{.id = "archive:17", .source = Source::subsonic, .instance = "home"};
    const Track second{.id = "17", .cover = "second.jpg", .source = Source::subsonic, .instance = "home:archive"};
    Browser::Selection selection;
    selection.chosen.insert(key(first));
    CHECK(selection.contains(first));
    CHECK_FALSE(selection.contains(second));
    const std::string id = store.create_local_playlist("Mix", std::array{first});
    auto duplicate = first;
    duplicate.cover = "duplicate.jpg";
    const std::array batch{duplicate, second, second};
    REQUIRE(store.add_local_playlist_tracks(id, batch) == 1);
    CHECK(store.add_local_playlist_tracks(id, batch) == 0);
    const auto tracks = store.local_playlist_tracks(id);
    REQUIRE(tracks.size() == 2);
    CHECK(same(tracks[0], first));
    CHECK(same(tracks[1], second));
    const auto lists = store.local_playlists();
    REQUIRE(lists.size() == 1);
    CHECK(lists.front().cover == second.cover);
    const auto removed = store.remove_local_playlist_tracks(id, std::array{duplicate, first});
    REQUIRE(removed.size() == 1);
    REQUIRE(store.restore_local_playlist_tracks(id, removed));
    const auto restored = store.local_playlist_tracks(id);
    REQUIRE(restored.size() == 2);
    CHECK(same(restored[0], first));
    CHECK(restored[0].cover.empty());
    CHECK(same(restored[1], second));

    const Track third{.id = "3", .cover = "third.jpg"};
    REQUIRE(store.add_local_playlist_tracks(id, std::array{third}) == 1);
    REQUIRE(store.move_local_playlist_track(id, 2, 1));
    CHECK(store.local_playlists().front().cover == third.cover);
}

TEST_CASE("LocalProvider scans local audio files with TagLib, caches in SQLite, and loads sibling LRC") {
    test::TempDir dir;
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", dir.path / "Demo Song.flac");
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.mp3", dir.path / "Second.mp3");
    {
        std::ofstream lrc(dir.path / "Demo Song.lrc");
        lrc << "[00:00.50]Hello local world\n";
    }

    const auto single = local::read_local_track(dir.path / "Demo Song.flac", dir.path / "covers");
    REQUIRE(single.has_value());
    CHECK(single->source == Source::local);
    CHECK(single->duration >= 1);
    CHECK(single->title == "Demo Song");

    const auto lyrics = local::read_local_lyrics(dir.path / "Demo Song.flac");
    REQUIRE(lyrics.size() == 1);
    CHECK(lyrics[0].text == "Hello local world");

    Loop loop;
    Store store(":memory:");
    local::LocalProvider provider(loop, &store, dir.path / "covers");
    auto wait_for_scan = [&] {
        const auto guard = loop.after(5s, [&] {
            loop.quit();
        });
        loop.run();
        loop.cancel(guard);
        REQUIRE_FALSE(provider.scanning());
    };
    provider.on_change = [&] {
        loop.quit();
    };

    const auto mp3 = dir.path / "Second.mp3";
    const auto edit_title = [&](const char *title) {
        TagLib::FileRef file(mp3.c_str());
        REQUIRE(file.tag());
        file.tag()->setTitle(title);
        REQUIRE(file.save());
    };
    edit_title("Demo Take A");
    const auto second = std::chrono::floor<std::chrono::seconds>(std::filesystem::last_write_time(mp3));
    std::filesystem::last_write_time(mp3, second + 100ms);
    provider.set_folders({dir.path.string()});
    wait_for_scan();

    REQUIRE(provider.all_tracks().size() == 2);
    CHECK(test::run(loop, provider.resolve_paths({dir.path.string()})).size() == 2);

    test::TempDir external;
    const auto guest = external.path / "Guest.flac";
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", guest);
    std::filesystem::copy_file(LYREN_TEST_DATA "/cover.webp", external.path / "Cover.webp");
    const auto mixed = test::run(loop, provider.resolve_paths({mp3.string(), guest.string(), mp3.string(), single->id}));
    REQUIRE(mixed.size() == 3);
    CHECK(mixed[0].id == mp3.string());
    CHECK(mixed[1].id == guest.string());
    CHECK(mixed[1].cover == paths::file_uri(external.path / "Cover.webp"));
    CHECK(mixed[2].id == single->id);

    const auto page = test::run(loop, provider.search(" dEmO ", SearchKind::tracks, 0, 1));
    REQUIRE(page);
    REQUIRE(page->tracks.size() == 1);
    CHECK(page->tracks.front().title == "Demo Song");
    CHECK(page->total == 2);
    CHECK(page->next_offset == 1);
    const auto take = test::run(loop, provider.search("dEmO T", SearchKind::tracks, 0, 1));
    REQUIRE(take);
    REQUIRE(take->tracks.size() == 1);
    CHECK(take->tracks.front().title == "Demo Take A");
    const auto back = test::run(loop, provider.search("dEmO", SearchKind::tracks, 1, 1));
    REQUIRE(back);
    CHECK(back->total == 2);
    CHECK(back->next_offset == -1);
    const auto stream = test::run(loop, provider.stream(page->tracks.front(), Quality::lossless));
    REQUIRE(stream);
    CHECK(stream->url == paths::file_uri(single->id));
    CHECK(paths::expand_user_path(stream->url) == std::filesystem::path(single->id));

    // A tag edit can preserve both the file size and the whole-second timestamp.
    const auto size = std::filesystem::file_size(mp3);
    edit_title("Demo Take B");
    REQUIRE(std::filesystem::file_size(mp3) == size);
    std::filesystem::last_write_time(mp3, second + 200ms);
    provider.rescan();
    wait_for_scan();
    const auto next = test::run(loop, provider.search("Demo", SearchKind::tracks, page->next_offset, 1));
    REQUIRE(next);
    REQUIRE(next->tracks.size() == 1);
    CHECK(next->tracks.front().title == "Demo Take B");
    CHECK(next->next_offset == -1);

    std::ofstream(dir.path / "cover.jpg").put('x');
    std::filesystem::remove(dir.path / "Demo Song.flac");
    provider.rescan();
    wait_for_scan();
    REQUIRE(provider.all_tracks().size() == 1);
    CHECK(provider.all_tracks().front().cover == paths::file_uri(dir.path / "cover.jpg"));
    // The previous result set shrank while the next page was on its way.
    const auto stale = test::run(loop, provider.search("Demo", SearchKind::tracks, 2, 1));
    REQUIRE(stale);
    CHECK(stale->tracks.empty());
    CHECK(stale->total == 1);
    CHECK(stale->next_offset == -1);
    const auto remaining = test::run(loop, provider.search("Demo", SearchKind::tracks, 0, 1));
    REQUIRE(remaining);
    REQUIRE(remaining->tracks.size() == 1);
    CHECK(remaining->tracks.front().title == "Demo Take B");

    std::filesystem::remove(dir.path / "cover.jpg");
    provider.rescan();
    wait_for_scan();
    local::LocalProvider restored(loop, &store, dir.path / "covers");
    REQUIRE(restored.all_tracks().size() == 1);
    CHECK(restored.all_tracks().front().title == "Demo Take B");
    CHECK(restored.all_tracks().front().cover.empty());
}

TEST_CASE("Tagged local tracks and control characters survive state, SQLite playlist, and export round-trips") {
    test::TempDir dir;
    const auto flac_a = dir.path / "Midnight.flac";
    const auto flac_b = dir.path / "SplitA.flac";
    const auto flac_c = dir.path / "SplitB.flac";
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", flac_a);
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", flac_b);
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", flac_c);

    auto write_tags = [](const std::filesystem::path &path, const char *title, const char *artist, const char *album) {
        TagLib::FileRef ref(path.c_str());
        REQUIRE(ref.tag());
        ref.tag()->setTitle(TagLib::String(title, TagLib::String::UTF8));
        ref.tag()->setArtist(TagLib::String(artist, TagLib::String::UTF8));
        ref.tag()->setAlbum(TagLib::String(album, TagLib::String::UTF8));
        REQUIRE(ref.save());
    };
    write_tags(flac_a, "Midnight", "Test artist", "Night songs");
    write_tags(flac_b, "Split A", "C", "A:B");
    write_tags(flac_c, "Split B", "B:C", "A");

    const auto midnight = local::read_local_track(flac_a, dir.path / "covers");
    const auto split_a = local::read_local_track(flac_b, dir.path / "covers");
    const auto split_b = local::read_local_track(flac_c, dir.path / "covers");
    REQUIRE(midnight.has_value());
    REQUIRE(split_a.has_value());
    REQUIRE(split_b.has_value());
    REQUIRE_FALSE(midnight->album_id.empty());
    CHECK(std::ranges::none_of(midnight->album_id, [](unsigned char c) {
        return c < 0x20;
    }));
    CHECK(split_a->album_id != split_b->album_id);

    Track ctrl = *midnight;
    ctrl.id += ".ctrl";
    ctrl.title = std::string("Bell\x01Title\x1f"
                             "End");
    ctrl.album = std::string("Album\x02Name");

    // 1. state.json serialization (both uncached and cached queue/recent JSON paths).
    const std::vector<Track> queue{*midnight, ctrl};
    SavedStateView view{
        .source = Source::local,
        .queue = queue,
        .current = 0,
        .position = 12.5,
        .recent = queue,
    };
    StateCache cache;
    for (const std::string &text : {format_state(view), format_state(view, &cache, 1, 1)}) {
        const auto parsed = parse_state(text);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->queue.size() == 2);
        CHECK(parsed->queue[0].album_id == midnight->album_id);
        CHECK(parsed->queue[1].title == ctrl.title);
        CHECK(parsed->current == 0);
        CHECK(parsed->position == doctest::Approx(12.5));
    }

    // 2. SQLite local playlist and local_tracks cache round-trips.
    Store store(":memory:");
    const std::string pid = store.create_local_playlist("Album archive", queue, 1000);
    REQUIRE_FALSE(pid.empty());
    const auto pl_tracks = store.local_playlist_tracks(pid);
    REQUIRE(pl_tracks.size() == 2);
    CHECK(pl_tracks[0].album_id == midnight->album_id);
    CHECK(pl_tracks[1].title == ctrl.title);

    Loop loop;
    local::LocalProvider provider(loop, &store, dir.path / "covers");
    provider.on_change = [&] {
        loop.quit();
    };
    provider.set_folders({dir.path.string()});
    const auto guard = loop.after(5s, [&] {
        loop.quit();
    });
    loop.run();
    loop.cancel(guard);
    REQUIRE_FALSE(provider.scanning());
    local::LocalProvider reloaded(loop, &store, dir.path / "covers");
    REQUIRE(reloaded.all_tracks().size() == 3);
    CHECK(reloaded.all_albums().size() == 3);
    REQUIRE_FALSE(reloaded.all_artists().empty());
    const auto past_end = test::run(loop, reloaded.artist_songs(reloaded.all_artists().front().id, 100));
    REQUIRE(past_end);
    CHECK(past_end->tracks.empty());
    CHECK(past_end->next_offset == -1);

    // 3. Playlist JSON & M3U8 export/import round-trip.
    const auto from_json = parse_playlist_import(export_playlist_json("Export", queue), PlaylistFormat::json);
    REQUIRE(from_json.entries.size() == 2);
    REQUIRE(from_json.entries[1].track.has_value());
    CHECK(from_json.entries[1].track->title == ctrl.title);

    const auto from_m3u8 = parse_playlist_import(export_playlist_m3u8("Export", queue), PlaylistFormat::m3u8);
    REQUIRE(from_m3u8.entries.size() == 2);
    REQUIRE(from_m3u8.entries[1].track.has_value());
    CHECK(from_m3u8.entries[1].track->title == ctrl.title);
}

TEST_CASE("file_uri and expand_user_path distinguish literal percent from percent-encoded filenames") {
    test::TempDir dir;
    const auto sub = dir.path / "Album %231 + Live";
    std::filesystem::create_directory(sub);
    const auto literal = sub / "Live%231.flac";
    const auto hash = sub / "Live#1.flac";
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", literal);
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", hash);
    std::ofstream(sub / "cover.jpg").put('x');

    const std::string literal_uri = paths::file_uri(literal);
    const std::string hash_uri = paths::file_uri(hash);
    CHECK(literal_uri != hash_uri);
    CHECK(literal_uri.contains("Live%25231.flac"));
    CHECK(hash_uri.contains("Live%231.flac"));
    CHECK(paths::expand_user_path(literal_uri) == literal);
    CHECK(paths::expand_user_path(hash_uri) == hash);
    CHECK(paths::expand_user_path(literal.string()) == literal);

    Loop loop;
    local::LocalProvider provider(loop, nullptr, dir.path / "covers");
    const auto resolved = test::run(loop, provider.resolve_paths({literal_uri}));
    REQUIRE(resolved.size() == 1);
    CHECK(resolved.front().id == literal.string());
    CHECK(resolved.front().title == "Live%231");
    CHECK(paths::expand_user_path(resolved.front().cover) == sub / "cover.jpg");

    const auto stream = test::run(loop, provider.stream(resolved.front(), Quality::lossless));
    REQUIRE(stream);
    CHECK(paths::expand_user_path(stream->url) == literal);
}

TEST_CASE("LocalProvider reads ReplayGain/R128 tags into Stream and auto-rescans subdirectories via inotify") {
    test::TempDir dir;
    const auto album_dir = dir.path / "Album";
    std::filesystem::create_directory(album_dir);
    const auto flac_track = album_dir / "track_rg.flac";
    const auto flac_album = dir.path / "album_rg.flac";
    const auto opus_r128 = dir.path / "r128.opus";
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", flac_track);
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", flac_album);
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.opus", opus_r128);

    {
        TagLib::FileRef f(flac_track.c_str());
        TagLib::PropertyMap p = f.file()->properties();
        p.replace("REPLAYGAIN_TRACK_GAIN", TagLib::StringList("-6.50 dB"));
        p.replace("REPLAYGAIN_TRACK_PEAK", TagLib::StringList("0.85"));
        p.replace("REPLAYGAIN_ALBUM_GAIN", TagLib::StringList("-2.00 dB"));
        f.file()->setProperties(p);
        REQUIRE(f.save());
    }
    {
        TagLib::FileRef f(flac_album.c_str());
        TagLib::PropertyMap p = f.file()->properties();
        p.replace("REPLAYGAIN_ALBUM_GAIN", TagLib::StringList("+2.25 dB"));
        p.replace("REPLAYGAIN_ALBUM_PEAK", TagLib::StringList("0.91"));
        f.file()->setProperties(p);
        REQUIRE(f.save());
    }
    {
        TagLib::FileRef f(opus_r128.c_str());
        TagLib::PropertyMap p = f.file()->properties();
        p.replace("R128_TRACK_GAIN", TagLib::StringList("-2560")); // -10 dB at -23 LUFS => -5 dB at -18 LUFS
        f.file()->setProperties(p);
        REQUIRE(f.save());
    }

    const auto rg1 = local::read_local_replaygain(flac_track);
    REQUIRE(rg1.valid);
    CHECK(rg1.gain == doctest::Approx(-6.5f));
    CHECK(rg1.peak == doctest::Approx(0.85f));

    const auto rg2 = local::read_local_replaygain(flac_album);
    REQUIRE(rg2.valid);
    CHECK(rg2.gain == doctest::Approx(2.25f));
    CHECK(rg2.peak == doctest::Approx(0.91f));

    const auto rg3 = local::read_local_replaygain(opus_r128);
    REQUIRE(rg3.valid);
    CHECK(rg3.gain == doctest::Approx(-5.0f));
    CHECK(rg3.peak == 0.f);

    Loop loop;
    Store store(":memory:");
    local::LocalProvider provider(loop, &store, dir.path / "covers");
    auto wait_change = [&](std::chrono::milliseconds timeout = 3s) {
        bool fired = false;
        provider.on_change = [&] {
            fired = true;
            loop.quit();
        };
        const auto guard = loop.after(timeout, [&] {
            loop.quit();
        });
        loop.run();
        loop.cancel(guard);
        provider.on_change = {};
        return fired;
    };

    // This subdirectory serves both as a library directory and as the ancestor of a missing root.
    provider.set_folders({dir.path.string(), (album_dir / "Disc 2").string()});
    REQUIRE(wait_change());
    REQUIRE(provider.all_tracks().size() == 3);

    const auto st = test::run(loop, provider.stream({.id = flac_track.string(), .source = Source::local}, Quality::lossless));
    REQUIRE(st);
    CHECK(st->gain == doctest::Approx(-6.5f));
    CHECK(st->peak == doctest::Approx(0.85f));

    // Scanning a writable library and reading playback metadata must not start another scan after the watch debounce.
    const auto embedded = test::run(loop, provider.lyrics({.id = flac_track.string(), .source = Source::local}));
    REQUIRE(embedded);
    CHECK_FALSE(wait_change(650ms));

    // Create a new subdirectory and drop an Opus file into it without calling rescan(): inotify updates automatically.
    const auto sub = dir.path / "New Album";
    std::filesystem::create_directory(sub);
    const auto added = sub / "Fresh.opus";
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.opus", added);
    REQUIRE(wait_change());
    CHECK(provider.all_tracks().size() == 4);

    // Deleting the newly added file also triggers an automatic incremental update.
    std::filesystem::remove(added);
    REQUIRE(wait_change());
    CHECK(provider.all_tracks().size() == 3);

    // Modifying a single file in place updates its metadata incrementally.
    {
        TagLib::FileRef ref(flac_track.c_str(), false);
        REQUIRE_FALSE(ref.isNull());
        ref.tag()->setTitle("Updated Track Title");
        REQUIRE(ref.save());
    }
    REQUIRE(wait_change());
    const auto updated = std::ranges::find(provider.all_tracks(), flac_track.string(), &Track::id);
    REQUIRE(updated != provider.all_tracks().end());
    CHECK(updated->title == "Updated Track Title");

    // Removing and later recreating a watched root folder automatically recovers inotify via ancestor watch.
    const auto root_dir = dir.path / "removable_root";
    std::filesystem::create_directory(root_dir);
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.opus", root_dir / "one.opus");
    provider.set_folders({root_dir.string()});
    REQUIRE(wait_change());
    REQUIRE(provider.all_tracks().size() == 1);

    std::filesystem::remove_all(root_dir);
    REQUIRE(wait_change());
    CHECK(provider.all_tracks().empty());

    std::filesystem::create_directory(root_dir);
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.opus", root_dir / "two.opus");
    REQUIRE(wait_change());
    REQUIRE(provider.all_tracks().size() == 1);
    CHECK(provider.all_tracks().front().id == (root_dir / "two.opus").string());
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

TEST_CASE("Browser playlist load backfills share-link cards on fetch and cache hit, updates on refresh, and reconciles collected state") {
    ModelRig<LibraryService> rig;
    rig.service.playlist_detail = PlaylistInfo{
        .title = "Night Drive",
        .cover = "https://example.com/playlist.jpg",
        .creator = "DJ",
        .creator_id = "77",
        .about = "Late night tracks",
        .tags = {"Indie", "Synth"},
        .play_count = 123456,
        .count = 1,
        .collected = true,
        .commentable = true,
        .collectable = true,
        .tracks = {make_track("s1")},
    };
    Library library(rig.env);
    Social social(rig.env, library);
    Browser browser(rig.env, library, social, Source::netease);

    // 1) Open via bare share-link card -> backfills full card fields.
    browser.open(Page::playlist, {.kind = CardKind::playlist, .source = Source::netease, .id = "p42", .commentable = false, .collectable = false});
    REQUIRE(browser.route().list);
    CHECK(browser.route().list->loaded);
    REQUIRE(browser.route().list->playlist);
    CHECK(browser.route().card.title == "Night Drive");
    CHECK(browser.route().card.cover == "https://example.com/playlist.jpg");
    CHECK(browser.route().card.collectable);
    CHECK(browser.route().card.commentable);

    const auto saved = library.kept(Source::netease, Library::Preference::playlist, "p42", browser.route().list->playlist->collected);
    REQUIRE(saved == true);
    library.set_collected(browser.route().card, !*saved);
    REQUIRE(rig.service.collected_playlist_calls.size() == 1);
    CHECK(rig.service.collected_playlist_calls[0] == std::pair<std::string, bool>{"p42", false});

    // 2) Leave and re-open within 5 minutes via another bare share-link card -> cache hit still backfills route.card.
    browser.open(Page::recommend);
    browser.open(Page::playlist, {.kind = CardKind::playlist, .source = Source::netease, .id = "p42", .commentable = false, .collectable = false});
    CHECK(browser.route().card.title == "Night Drive");
    CHECK(browser.route().card.cover == "https://example.com/playlist.jpg");
    CHECK(browser.route().card.collectable);
    CHECK(browser.route().card.commentable);

    // 3) Remote rename / cover change updates non-empty card fields on manual refresh.
    rig.service.playlist_detail->title = "Night Drive v2";
    rig.service.playlist_detail->cover = "https://example.com/playlist-v2.jpg";
    browser.reload_list();
    CHECK(browser.route().card.title == "Night Drive v2");
    CHECK(browser.route().card.cover == "https://example.com/playlist-v2.jpg");

    // A newer directory read must survive leaving and reopening the cached detail page.
    rig.service.playlists = {{.id = "p42", .title = "Renamed", .count = 2, .count_kind = Card::Count::songs, .owned = true}};
    spawn(library.load(Source::netease));
    browser.open(Page::recommend);
    browser.open({.id = "p42"});
    CHECK(browser.route().card.title == "Renamed");
    CHECK(browser.route().card.count == 2);
    CHECK(browser.route().card.cover == "https://example.com/playlist-v2.jpg");

    // 4) Liked songs page fetches PlaylistInfo, keeps built-in title, backfills shelf liked cover, and syncs count on like.
    rig.service.playlist_detail = PlaylistInfo{
        .title = "听友喜欢的音乐",
        .cover = "https://example.com/liked-cover.jpg",
        .creator = "听友",
        .creator_id = "u1",
        .about = "红心歌单",
        .play_count = 8888,
        .subscribed_count = 12,
        .count = 1,
        .commentable = true,
        .tracks = {make_track("l1")},
    };
    browser.open(Page::liked);
    REQUIRE(browser.route().list);
    REQUIRE(browser.route().list->playlist);
    CHECK(browser.route().card.title == "Liked songs");
    CHECK(browser.route().list->playlist->cover == "https://example.com/liked-cover.jpg");
    CHECK(browser.route().list->playlist->play_count == 8888);
    CHECK(browser.route().list->playlist->subscribed_count == 12);
    CHECK(library.shelf(Source::netease).liked.cover == "https://example.com/liked-cover.jpg");

    library.toggle_like(make_track("l2"));
    CHECK(browser.route().list->tracks.size() == 2);
    CHECK(browser.route().list->playlist->count == 2);
    rig.service.write.release();
}

TEST_CASE("paginated listings deduplicate overlapping batches while preserving order") {
    ModelRig<test::Service> rig;
    Library library(rig.env);
    Social social(rig.env, library);
    Browser browser(rig.env, library, social, Source::netease);

    rig.service.on_search = [](std::string, SearchKind kind, int offset, int) -> Task<Result<Batch>> {
        if (kind == SearchKind::playlists) {
            if (offset == 0) {
                co_return Batch{.cards = {Card{.id = "c1", .title = "One"}, Card{.id = "c2", .title = "Two"}}, .total = 4, .next_offset = 2};
            }
            co_return Batch{.cards = {Card{.id = "c2", .title = "Two"}, Card{.id = "c3", .title = "Three"}}, .total = 4, .next_offset = 4};
        }
        if (kind == SearchKind::tracks) {
            if (offset == 0) {
                co_return Batch{.tracks = {make_track("t1"), make_track("t2")}, .total = 4, .next_offset = 2};
            }
            co_return Batch{.tracks = {make_track("t2"), make_track("t3")}, .total = 4, .next_offset = 4};
        }
        co_return Batch{};
    };

    browser.query = "night";
    browser.search();
    browser.load_results(0);
    const auto &tracks = browser.results(0).tracks;
    REQUIRE(tracks.size() == 3);
    CHECK(tracks[0].id == "t1");
    CHECK(tracks[1].id == "t2");
    CHECK(tracks[2].id == "t3");

    browser.search_tab() = 3; // playlists
    browser.load_results(3);
    browser.load_results(3);
    const auto &cards = browser.results(3).cards;
    REQUIRE(cards.size() == 3);
    CHECK(cards[0].id == "c1");
    CHECK(cards[1].id == "c2");
    CHECK(cards[2].id == "c3");

    // A failed page can be retried. Keep the first metadata for duplicates across non-adjacent pages.
    Listing listing;
    Track home{.id = "archive:42", .title = "Original", .source = Source::subsonic, .instance = "home"};
    Track work{.id = "42", .source = Source::subsonic, .instance = "home:archive"};
    library.arrived(listing, Batch{.tracks = {home, home}, .next_offset = 2});
    library.arrived(listing, std::unexpected("offline"));
    library.arrived(listing, Batch{.tracks = {make_track("42")}, .next_offset = 3});
    home.title = "Repeat";
    library.arrived(listing, Batch{.tracks = {work, home}});
    REQUIRE(listing.tracks.size() == 3);
    CHECK(listing.tracks.front().title == "Original");
    CHECK(same(listing.tracks.back(), work));
    CHECK_FALSE(listing.more());
}

TEST_CASE("version comparison, release tag extraction, update checks, and state persistence") {
    // SemVer parsing and ordering, including numeric multi-digit components and prerelease precedence.
    REQUIRE(parse_version(app_version()).has_value());
    const auto v019 = parse_version("v0.1.9"), v0110 = parse_version("0.1.10"), v020 = parse_version("V0.2.0+build.4");
    const auto v100_a2 = parse_version("1.0.0-alpha.2"), v100_a10 = parse_version("1.0.0-alpha.10"), v100 = parse_version("1.0.0");
    REQUIRE((v019 && v0110 && v020 && v100_a2 && v100_a10 && v100));
    CHECK(*v019 < *v0110);
    CHECK(*v0110 < *v020);
    CHECK(*v100_a2 < *v100_a10);
    CHECK(*v100_a10 < *v100);
    CHECK_FALSE(parse_version("0.1").has_value());
    CHECK_FALSE(parse_version("v0.1.2-").has_value());
    CHECK_FALSE(parse_version("abc").has_value());

    CHECK(extract_release_tag("https://github.com/huxint/lyren/releases/tag/v0.1.3") == "v0.1.3");
    CHECK(extract_release_tag("/huxint/lyren/releases/tag/v1.2.0?foo=bar") == "v1.2.0");
    CHECK_FALSE(extract_release_tag("https://github.com/huxint/lyren/releases").has_value());

    // State persistence for notified_version.
    {
        SavedStateView view;
        view.notified_version = "0.2.0";
        const auto parsed = parse_state(format_state(view));
        REQUIRE(parsed.has_value());
        CHECK(parsed->notified_version == "0.2.0");
    }

    // End-to-end Updates check against loopback HTTP server: 302 redirect, deduplicated startup toast, prerelease skip, and silent vs manual errors.
    std::string response;
    test::Server server([&](std::string_view) {
        return response;
    });
    ModelRig<test::Service> rig;
    auto run_check = [&](Updates &upd, bool automatic) {
        upd.check(automatic);
        auto timeout = rig.loop.after(2s, [&] {
            rig.loop.quit();
        });
        rig.env.redraw = [&] {
            if (upd.status() != Updates::Status::checking) {
                rig.loop.quit();
            }
        };
        rig.loop.run();
        rig.loop.cancel(timeout);
    };

    Updates upd(rig.env, "0.1.2", {}, server.url() + "/releases/latest");
    int saved_calls = 0;
    std::string opened_url;
    upd.on_change = [&] {
        ++saved_calls;
    };
    upd.on_open = [&](std::string_view url) {
        opened_url.assign(url);
    };

    // 1. Automatic check discovers v0.2.0 via 302 redirect -> emits one actionable toast and records notified_version.
    response = "HTTP/1.1 302 Found\r\nLocation: https://evil.example/huxint/lyren/releases/tag/v0.2.0\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    run_check(upd, true);
    CHECK(upd.status() == Updates::Status::available);
    CHECK(upd.latest() == "0.2.0");
    // Release URL is always anchored to the official GitHub repo regardless of redirect host.
    CHECK(upd.release_url() == "https://github.com/huxint/lyren/releases/tag/v0.2.0");
    CHECK(upd.notified_version() == "0.2.0");
    CHECK(saved_calls == 1);
    REQUIRE(rig.env.notices.size() == 1);
    REQUIRE(rig.env.notices[0].on_action);
    rig.env.notices[0].on_action();
    CHECK(opened_url == "https://github.com/huxint/lyren/releases/tag/v0.2.0");
    rig.env.notices.clear();

    // 2. Repeating automatic check for the same version does not spam another toast.
    run_check(upd, true);
    CHECK(upd.status() == Updates::Status::available);
    CHECK(rig.env.notices.empty());

    // 3. Prerelease tags are ignored and treated as up-to-date.
    response = test::ok(R"({"tag_name":"v0.3.0-rc.1"})");
    run_check(upd, false);
    CHECK(upd.status() == Updates::Status::up_to_date);
    CHECK_FALSE(upd.has_update());

    // 4. Failure is silent on automatic checks and surfaced as failed on manual checks.
    response = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    run_check(upd, true);
    CHECK(upd.status() == Updates::Status::idle);
    run_check(upd, false);
    CHECK(upd.status() == Updates::Status::failed);
}

TEST_CASE("Library::load skips cover prefetches for background platforms") {
    struct PrefetchService : test::Service {
        PrefetchService() {
            features.daily.playlists = []() -> Task<Result<std::vector<Card>>> {
                co_return std::vector<Card>{{.id = "daily-1", .title = "Daily", .cover = "https://p1.music.126.net/daily.jpg"}};
            };
        }
        Task<Result<Account>> account() override {
            co_return Account{.id = "u1", .name = "Alice", .avatar = "https://p1.music.126.net/avatar.jpg"};
        }
        Task<Result<std::pair<Card, std::vector<Card>>>> user_playlists(std::string) override {
            co_return std::pair{Card{.id = "liked", .title = "Liked", .cover = "https://p1.music.126.net/liked.jpg"},
                                std::vector<Card>{{.id = "p1", .title = "Mix", .cover = "https://p1.music.126.net/p1.jpg"}}};
        }
        Task<Result<std::vector<std::string>>> liked_ids(std::string) override {
            co_return std::vector<std::string>{"s1"};
        }
    };
    ModelRig<PrefetchService> rig;
    std::vector<std::string> prefetched;
    rig.env.prefetch_image = [&](std::string_view url, uint32_t, bool) {
        prefetched.emplace_back(url);
    };
    Library library(rig.env);
    auto run_load = [&](bool prefetch) {
        spawn(library.load(Source::netease, prefetch));
        rig.loop.defer([&] {
            rig.loop.quit();
        });
        rig.loop.run();
    };
    run_load(false);
    CHECK(prefetched.empty());
    CHECK(library.shelf(Source::netease).account.has_value());
    CHECK(library.shelf(Source::netease).playlists.size() == 1);
    CHECK(library.shelf(Source::netease).daily_lists.size() == 1);

    run_load(true);
    CHECK(std::ranges::contains(prefetched, std::string_view("https://p1.music.126.net/avatar.jpg")));
    CHECK(std::ranges::contains(prefetched, std::string_view("https://p1.music.126.net/liked.jpg")));
    CHECK(std::ranges::contains(prefetched, std::string_view("https://p1.music.126.net/p1.jpg")));
    CHECK(std::ranges::contains(prefetched, std::string_view("https://p1.music.126.net/daily.jpg")));
}

TEST_CASE("Multi-instance Subsonic sources isolate likes, playlists, releases, and removal") {
    struct SubsonicStub : LibraryService {
        std::string inst;
        explicit SubsonicStub(std::string id)
        : inst(std::move(id)) {
            capabilities.session_import = true;
            capabilities.collect_albums = true;
            capabilities.follow_artists = true;
            capabilities.radio = true;
            release_categories[1] = {{"newest", "Newest"}};
            current_account = {.id = "user-" + inst, .name = "User " + inst};
            playlists = {Card{.kind = CardKind::playlist, .source = Source::subsonic, .instance = inst, .id = "pl-1", .title = "Mix " + inst, .owned = true}};
        }
        Task<Result<std::pair<Card, std::vector<Card>>>> user_playlists(std::string) override {
            co_return std::pair{Card{.kind = CardKind::playlist, .source = Source::subsonic, .instance = inst, .id = "starred", .title = "Liked songs"}, playlists};
        }
        Task<Result<std::vector<std::string>>> liked_ids(std::string) override {
            co_return std::vector<std::string>{"shared-id-" + inst};
        }
        Task<Result<void>> follow(std::string, bool) override {
            co_await write;
            co_return Result<void>{};
        }
        Task<Result<std::vector<Card>>> recommended_playlists() override {
            co_return std::vector<Card>{Card{.kind = CardKind::album, .source = Source::subsonic, .instance = inst, .id = "al-1", .title = "Album " + inst}};
        }
        Task<Result<Batch>> new_albums(std::string, int) override {
            co_return Batch{.cards = {Card{.kind = CardKind::album, .source = Source::subsonic, .instance = inst, .id = "rel-1", .title = "Release " + inst}}, .total = 1};
        }
    };

    ModelRig<> rig;
    SubsonicStub srv_a("home"), srv_b("work");
    rig.env.providers.add({.source = Source::subsonic, .instance = "home", .name = "Home NAS", .short_name = "Home NAS", .provider = &srv_a});
    rig.env.providers.add({.source = Source::subsonic, .instance = "work", .name = "Work", .short_name = "Work", .provider = &srv_b});

    Library library(rig.env);
    Social social(rig.env, library);
    Browser browser(rig.env, library, social, Source::subsonic, "home");

    const SourceKey key_a{Source::subsonic, "home"};
    const SourceKey key_b{Source::subsonic, "work"};
    test::run(rig.loop, [&]() -> Task<int> {
        co_await library.load(key_a);
        co_await library.load(key_b);
        co_return 0;
    }());

    // Accounts, likes, and playlists remain isolated across two Subsonic instances.
    REQUIRE(library.shelf(key_a).account.has_value());
    REQUIRE(library.shelf(key_b).account.has_value());
    CHECK(library.shelf(key_a).account->name == "User home");
    CHECK(library.shelf(key_b).account->name == "User work");
    CHECK(library.shelf(key_a).playlists.front().title == "Mix home");
    CHECK(library.shelf(key_b).playlists.front().title == "Mix work");

    auto pump = [&] {
        rig.loop.defer([&] {
            rig.loop.quit();
        });
        rig.loop.run();
    };
    const Track track_a{.id = "t1", .title = "One", .source = Source::subsonic, .instance = "home"};
    const Track track_b{.id = "t1", .title = "One", .source = Source::subsonic, .instance = "work"};
    library.toggle_like(track_a);
    CHECK(library.liked(track_a));
    CHECK_FALSE(library.liked(track_b));
    srv_a.write.release();
    pump();

    test::Gate stream;
    srv_a.on_stream = [&](Track, Quality) -> Task<Result<Stream>> {
        co_await stream;
        co_return std::unexpected("Stopped");
    };
    {
        audio::Player player(rig.loop, rig.http);
        SavedState saved;
        Playback playback(rig.env, player, true, saved);
        playback.play({track_a}, 0);
        playback.forget(key_b);
        REQUIRE(stream.waiting());
        playback.forget(key_a);
        CHECK_FALSE(stream.waiting());
        CHECK_FALSE(playback.playing());
        playback.toggle();
        REQUIRE(stream.waiting());
    }
    CHECK_FALSE(stream.waiting());

    // An older artist detail must respect a pending follow on this server. A fresh read can then supersede it.
    const Card artist{.kind = CardKind::artist, .source = Source::subsonic, .instance = "home", .id = "singer"};
    srv_a.on_artist = [](std::string) -> Task<Result<ArtistInfo>> {
        co_return ArtistInfo{.followed = false};
    };
    library.set_followed(artist, true);
    REQUIRE(srv_a.write.waiting());
    browser.open(artist);
    REQUIRE(browser.route().artist->info);
    CHECK(browser.route().artist->info->followed == true);
    CHECK(library.kept(key_b, Library::Preference::artist, artist.id, false) == false);
    srv_a.write.release();
    browser.reload_artist();
    CHECK(library.kept(key_a, Library::Preference::artist, artist.id, true) == false);

    // Albums-only release categories auto-select the Albums tab (tab 1) and load cleanly.
    browser.open(Page::releases);
    pump();
    CHECK(library.shelf(key_a).release_tab == 1);
    REQUIRE(library.shelf(key_a).releases[1].cards.size() == 1);
    CHECK(library.shelf(key_a).releases[1].cards.front().title == "Release home");
    CHECK(library.shelf(key_b).releases[1].cards.empty());

    // Switching between two Subsonic instances stays on Releases for the new server, then opening Recommend loads its own recommendation shelf.
    browser.switch_platform(Source::subsonic, "work");
    pump();
    CHECK(browser.active_key() == key_b);
    REQUIRE(library.shelf(key_b).releases[1].cards.size() == 1);
    CHECK(library.shelf(key_b).releases[1].cards.front().title == "Release work");
    browser.open(Page::recommend);
    pump();
    REQUIRE(library.shelf(key_b).recommended.cards.size() == 1);
    CHECK(library.shelf(key_b).recommended.cards.front().title == "Album work");

    // Removing the active Subsonic server falls back cleanly to a remaining registered provider.
    library.reset(key_b);
    REQUIRE(rig.env.providers.remove(Source::subsonic, "work"));
    browser.on_source_removed(key_b);
    CHECK(browser.active_key() != key_b);
    CHECK(rig.env.providers.contains(browser.active_key().source, browser.active_key().instance));
}

TEST_CASE("Store v2 lyric preferences persist per-track timing offsets and custom lyric candidates across tracks") {
    lyren::test::TempDir dir;
    const auto db_path = dir.path / "library.db";
    {
        Store store(db_path);
        REQUIRE(store.open());
        const Track s1 = make_track("s1");
        store.set_lyric_offset(s1, 1500);
        store.set_lyric_candidate(s1, "qq", "004Z8Ihr0JIu5s");
        const auto pref = store.lyric_pref(s1);
        CHECK(pref.offset_ms == 1500);
        CHECK(pref.cand_source_id == "qq");
        CHECK(pref.cand_track_id == "004Z8Ihr0JIu5s");
    }
    // Re-open on disk and verify Playback restores offset, shifts line_at(), and loads persisted lyric candidate.
    Store reopened(db_path);
    REQUIRE(reopened.open());
    ModelRig<> rig;
    rig.env.store = &reopened;

    test::Service qq_srv;
    qq_srv.on_lyrics = [](Track t) -> Task<Result<std::vector<LyricLine>>> {
        if (t.id == "004Z8Ihr0JIu5s") {
            co_return std::vector<LyricLine>{{.time = 5.0, .text = "QQ Early"}, {.time = 10.0, .text = "QQ Chorus"}};
        }
        co_return std::vector<LyricLine>{};
    };
    rig.env.providers.add({.source = Source::qq, .name = "QQ Music", .short_name = "QQ", .provider = &qq_srv});
    rig.service.on_lyrics = [](Track) -> Task<Result<std::vector<LyricLine>>> {
        co_return std::vector<LyricLine>{{.time = 5.0, .text = "Default Line"}};
    };
    rig.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{
            .url = "file://" LYREN_TEST_DATA "/tone.opus", .format = "opus", .bitrate = 128, .sample_rate = 48000, .bit_depth = 16, .highlight_from = 0.2, .highlight_to = 0.8};
    };

    SavedState saved;
    audio::Player player(rig.env.loop, rig.env.http);
    Playback playback(rig.env, player, true, saved);
    const Track s1 = make_track("s1");
    playback.play({s1}, 0);
    rig.env.loop.defer([&] {
        rig.env.loop.quit();
    });
    rig.env.loop.run();

    CHECK(playback.lyric_offset_ms() == 1500);
    CHECK(playback.has_custom_lyric_candidate());
    REQUIRE(playback.lyrics().size() == 2);
    CHECK(playback.lyrics()[1].text == "QQ Chorus");
    // At song_time = 8.6 s, +1.5 s offset reaches 10.1 s -> matches the 10.0 s line.
    const LyricLine *at_86 = playback.line_at(s1, 8.6);
    REQUIRE(at_86 != nullptr);
    CHECK(at_86->text == "QQ Chorus");
    CHECK(playback.stream_spec().bit_depth == 16);
    CHECK(playback.seek_chorus());

    playback.reset_lyric_offset();
    CHECK(playback.lyric_offset_ms() == 0);
    CHECK(reopened.lyric_pref(s1).offset_ms == 0);
    playback.reset_lyric_candidate();
    rig.env.loop.defer([&] {
        rig.env.loop.quit();
    });
    rig.env.loop.run();
    CHECK_FALSE(playback.has_custom_lyric_candidate());
    REQUIRE(playback.lyrics().size() == 1);
    CHECK(playback.lyrics()[0].text == "Default Line");
    player.stop();

    // Matcher rejects unplayable candidates even when title, artist, and duration match identically.
    Track target{.id = "1", .title = "Nocturne", .artist = "Jay Chou", .duration = 226, .source = Source::netease};
    Track blocked = target;
    blocked.source = Source::qq;
    blocked.entitlement = Entitlement::unplayable;
    CHECK_FALSE(score_match(target, blocked).acceptable);
    blocked.entitlement = Entitlement::free;
    CHECK(score_match(target, blocked).acceptable);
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

TEST_CASE("resolve_import_entries resolves song share links without preferred_target and matches when target differs") {
    ModelRig<> rig;
    int search_calls = 0;
    rig.service.on_track_detail = [](std::string id) -> Task<Result<Track>> {
        co_return Track{.id = std::move(id), .title = "Night Train", .artist = "Mira Chen", .duration = 200, .source = Source::netease};
    };
    rig.service.on_search = [&](std::string, SearchKind, int, int) -> Task<Result<Batch>> {
        ++search_calls;
        co_return Batch{};
    };
    rig.other.on_search = [&](std::string, SearchKind, int, int) -> Task<Result<Batch>> {
        ++search_calls;
        co_return Batch{.tracks = {Track{.id = "qq-42", .title = "Night Train", .artist = "Mira Chen", .duration = 200, .source = Source::qq}}, .total = 1};
    };

    const ImportEntry entry{.link = ShareLink{.source = Source::netease, .kind = ShareLink::Kind::song, .id = "42"}};
    const auto kept = test::run(rig.loop, resolve_import_entries(rig.env, {entry}, std::nullopt));
    REQUIRE(kept.size() == 1);
    CHECK(kept[0].source == Source::netease);
    CHECK(kept[0].id == "42");
    CHECK(search_calls == 0);

    const auto migrated = test::run(rig.loop, resolve_import_entries(rig.env, {entry}, SourceKey{Source::qq}));
    REQUIRE(migrated.size() == 1);
    CHECK(migrated[0].source == Source::qq);
    CHECK(migrated[0].id == "qq-42");
    CHECK(search_calls == 1);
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

TEST_CASE("Comments::open preserves a loaded Newest tab on re-open and retries when active tab failed") {
    ModelRig<> rig;
    int hot_calls = 0, newest_calls = 0;
    bool fail_newest = false;
    rig.service.on_comments = [&](Subject, std::string, bool hot, int, std::string) -> Task<Result<CommentPage>> {
        if (hot) {
            ++hot_calls;
            co_return CommentPage{.comments = {{.id = "hot-1", .text = "Hot"}}, .total = 1};
        }
        ++newest_calls;
        if (fail_newest) {
            co_return std::unexpected("Temporary error");
        }
        co_return CommentPage{.comments = {{.id = "new-1", .text = "Newest"}}, .total = 1};
    };

    Library library(rig.env);
    Comments comments(rig.env, library);
    comments.open(Source::netease, Subject::song, "s1", "Song", "", false);
    REQUIRE(hot_calls == 1);

    comments.set_tab(1);
    comments.refresh();
    REQUIRE(comments.thread().tab == 1);
    REQUIRE(comments.thread().feeds[0]->page == 0);
    REQUIRE(comments.thread().feeds[1]->page == 1);
    REQUIRE(newest_calls == 2);

    // Re-opening the same thread while Newest is loaded must not reset to Hot or wipe feeds[1].
    comments.open(Source::netease, Subject::song, "s1", "Song", "", false);
    CHECK(hot_calls == 1);
    CHECK(newest_calls == 2);
    CHECK(comments.thread().tab == 1);
    REQUIRE(comments.thread().feeds[1]->items.size() == 1);
    CHECK(comments.thread().feeds[1]->items[0].id == "new-1");

    // If the active tab failed to load its first page, re-opening retries.
    fail_newest = true;
    comments.refresh();
    REQUIRE(comments.thread().feeds[1]->page == 0);
    REQUIRE_FALSE(comments.thread().feeds[1]->error.empty());
    fail_newest = false;
    comments.open(Source::netease, Subject::song, "s1", "Song", "", false);
    CHECK(hot_calls == 2);
    CHECK(comments.thread().tab == 0);
    CHECK(comments.thread().feeds[0]->page == 1);
}

TEST_CASE("Updates::check handles teardown while an HTTP response is completing") {
    std::promise<void> reached, release;
    auto reached_f = reached.get_future();
    auto release_f = release.get_future();
    test::Server server([&](std::string_view) {
        reached.set_value();
        static_cast<void>(release_f.wait_for(2s));
        return test::ok(R"({"tag_name":"v9.9.9"})");
    });

    Loop loop;
    {
        net::Http http;
        {
            Config config;
            test::Service service;
            Env env{.loop = loop,
                    .http = http,
                    .providers = {service, service, service, service, service},
                    .config = config,
                    .redraw = [] {},
                    .now =
                        [] {
                            return 0.0;
                        }};
            Updates upd(env, "0.1.2", {}, server.url() + "/releases/latest");
            upd.check(false);
            REQUIRE(reached_f.wait_for(2s) == std::future_status::ready);
            release.set_value();
        }
        // Http joins its worker thread after Updates and Env are destroyed.
    }
    loop.post([&] {
        loop.quit();
    });
    loop.run();
}

TEST_CASE("Accounts keeps importing active across arrived and erases credentials on provider removal") {
    test::TempDir state_dir;
    test::ScopedEnv state_home("XDG_STATE_HOME", state_dir.path.c_str());

    test::Server server([](std::string_view req) {
        if (req.starts_with("GET /rest/ping.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","version":"1.16.1","type":"navidrome","serverVersion":"0.55.0","openSubsonic":true}})");
        }
        return test::ok(R"({"subsonic-response":{"status":"failed","error":{"code":70,"message":"not found"}}})");
    });

    struct SubsonicStub : test::Service {
        Loop *loop = nullptr;
        test::Gate *gate = nullptr;
        bool session_detached = false;
        bool login_cancelled = false;

        SubsonicStub() {
            capabilities.session_import = true;
        }
        void on_session_changed(std::move_only_function<void()> cb) override {
            if (!cb) {
                session_detached = true;
            }
        }
        void cancel_login() override {
            login_cancelled = true;
        }
        Task<Result<Account>> account() override {
            if (gate) {
                if (loop) {
                    loop->quit();
                }
                co_await *gate;
            }
            co_return Account{.id = "alice", .name = "alice @ nas"};
        }
    };

    ModelRig<> rig;
    test::Gate load_gate;
    SubsonicStub sub_stub;
    SubsonicStub readded;
    sub_stub.loop = &rig.loop;
    sub_stub.gate = &load_gate;
    int upsert_calls = 0;

    Library library(rig.env);
    Social social(rig.env, library);
    Browser browser(rig.env, library, social, Source::netease);
    Accounts accounts(rig.env, library, browser);

    accounts.on_upsert_subsonic = [&](Config::SubsonicServer) -> Result<std::string> {
        ++upsert_calls;
        rig.env.providers.add({.source = Source::subsonic, .instance = "home", .name = "Home NAS", .short_name = "Home NAS", .provider = &sub_stub});
        accounts.on_provider_added({Source::subsonic, "home"}, false);
        return std::string("home");
    };

    accounts.begin_add_subsonic();
    accounts.sign_in().subsonic_name = "Home NAS";
    accounts.sign_in().subsonic_url = server.url();
    accounts.sign_in().subsonic_username = "alice";
    accounts.sign_in().subsonic_password = "s3cret";
    accounts.import_settings();

    const auto timeout = rig.loop.after(2s, [&] {
        rig.loop.quit();
    });
    rig.loop.run();
    rig.loop.cancel(timeout);

    // arrived() is suspended in library.load(); importing stays true so a repeat click cannot duplicate the server.
    REQUIRE(load_gate.waiting());
    CHECK(upsert_calls == 1);
    CHECK(accounts.sign_in().importing);
    accounts.import_settings();
    CHECK(upsert_calls == 1);

    load_gate.release();
    CHECK_FALSE(accounts.sign_in().importing);
    CHECK_FALSE(accounts.sign_in().source.has_value());
    CHECK(get(sub_stub.session(), "password") == "s3cret");

    // Ensure credentials_ holds the saved Subsonic session and write_task_ is idle before removal.
    accounts.flush();

    // Removing the server erases its credentials instead of snapshot() re-inserting them from the live provider.
    const SourceKey sk{Source::subsonic, "home"};
    accounts.on_provider_removed(sk, true);
    CHECK(sub_stub.session_detached);
    CHECK(sub_stub.login_cancelled);
    CHECK_FALSE(rig.env.providers.contains(Source::subsonic, "home"));

    readded.signed_in = false;
    rig.env.providers.add({.source = Source::subsonic, .instance = "home", .name = "Home NAS", .short_name = "Home NAS", .provider = &readded});
    accounts.on_provider_added(sk, false);
    CHECK(get(readded.session(), "password").empty());
    CHECK(get(readded.session(), "url").empty());
}

TEST_CASE("Browser move_track and reorder disown stale load_list and guard reload_list during saves") {
    struct ReorderService : test::Service {
        std::vector<Track> server_tracks = {make_track("t1"), make_track("t2"), make_track("t3")};
        test::Gate *playlist_gate = nullptr;
        test::Gate *reorder_gate = nullptr;
        test::Gate *tracks_gate = nullptr;
        int playlist_calls = 0;

        Task<Result<PlaylistInfo>> playlist(Card) override {
            ++playlist_calls;
            auto snapshot = server_tracks;
            if (playlist_gate) {
                co_await *playlist_gate;
            }
            co_return PlaylistInfo{.title = "Mix", .tracks = std::move(snapshot)};
        }
        Task<Result<void>> reorder_playlist(std::string, std::vector<Track> tracks) override {
            if (reorder_gate) {
                co_await *reorder_gate;
            }
            server_tracks = std::move(tracks);
            co_return Result<void>{};
        }
        Task<Result<std::vector<Track>>> tracks(Card) override {
            if (tracks_gate) {
                co_await *tracks_gate;
            }
            co_return server_tracks;
        }
    };

    ModelRig<ReorderService> rig;
    Library library(rig.env);
    spawn(library.load(Source::netease));
    REQUIRE(library.shelf(Source::netease).account.has_value());
    Social social(rig.env, library);
    Browser browser(rig.env, library, social, Source::netease);

    const Card card{.kind = CardKind::playlist, .source = Source::netease, .id = "pl-1", .title = "Mix", .owned = true};
    browser.open(Page::playlist, card);
    auto list = browser.route().list;
    REQUIRE(list != nullptr);
    REQUIRE(list->tracks.size() == 3);
    CHECK(rig.service.playlist_calls == 1);

    // Start a background SWR refresh that captures the pre-reorder order.
    test::Gate stale_load, save_gate, readback_gate;
    rig.service.playlist_gate = &stale_load;
    list->stale = true;
    browser.ensure();
    REQUIRE(stale_load.waiting());
    CHECK(list->refreshing);
    CHECK(rig.service.playlist_calls == 2);

    // Reorder track 0 to 2 while SWR is in flight; reload_list() must be ignored while saving_order is active.
    rig.service.reorder_gate = &save_gate;
    rig.service.tracks_gate = &readback_gate;
    browser.move_track(list, card, 0, 2);
    REQUIRE(save_gate.waiting());
    CHECK(list->saving_order);
    CHECK_FALSE(list->refreshing);
    CHECK(std::ranges::equal(list->tracks, std::array{"t2", "t3", "t1"}, {}, &Track::id));

    browser.reload_list();
    CHECK(rig.service.playlist_calls == 2);

    // Stale SWR finishes with pre-reorder tracks; bumped list->gen discards it.
    stale_load.release();
    CHECK(std::ranges::equal(list->tracks, std::array{"t2", "t3", "t1"}, {}, &Track::id));

    save_gate.release();
    REQUIRE(readback_gate.waiting());
    readback_gate.release();
    CHECK_FALSE(list->saving_order);
    CHECK(std::ranges::equal(list->tracks, std::array{"t2", "t3", "t1"}, {}, &Track::id));

    // reload_list() is also guarded while library.writing() is active for this playlist.
    rig.service.playlist_gate = nullptr;
    REQUIRE(library.begin_write(card));
    browser.reload_list();
    CHECK(rig.service.playlist_calls == 2);
    library.finish_write(card);
    browser.reload_list();
    CHECK(rig.service.playlist_calls == 3);
}

TEST_CASE("Browser close_local_playlist purges forward stack after stepping back") {
    ModelRig<> rig;
    Library library(rig.env);
    Social social(rig.env, library);
    Browser browser(rig.env, library, social, Source::netease);

    browser.open(Page::recommend);
    browser.open(Page::local_playlist, Card{.kind = CardKind::playlist, .source = Source::local, .id = "local:1", .title = "Local Mix", .owned = true});
    REQUIRE(browser.route().page == Page::local_playlist);
    REQUIRE(browser.can_go_back());

    browser.close_local_playlist("local:1");
    CHECK(browser.route().page == Page::recommend);
    CHECK_FALSE(browser.can_go_forward());
    CHECK_FALSE(browser.forward());
}

TEST_CASE("Playback persists per-track quality, defaults untouched songs to highest available, and reloads seamlessly at live position") {
    ModelRig<> rig;
    Store store(":memory:");
    REQUIRE(store.open());
    rig.env.store = &store;
    rig.config.playback.lyric_fallback = false;
    rig.config.playback.trial = TrialMode::play;

    test::Service local_srv, kugou_srv;
    rig.env.providers.add(Source::local, local_srv);
    rig.env.providers.add(Source::kugou, kugou_srv);

    std::vector<Quality> netease_reqs;
    int local_reqs = 0;
    test::Gate netease_gate, local_gate;
    bool delay_netease = true;
    Stream next_stream{.url = "file://" LYREN_TEST_DATA "/seek-vbr.mp3", .level = "lossless"};
    rig.service.on_stream = [&](Track, Quality q) -> Task<Result<Stream>> {
        netease_reqs.push_back(q);
        if (delay_netease) {
            co_await netease_gate;
        }
        co_return next_stream;
    };
    local_srv.on_stream = [&](Track, Quality) -> Task<Result<Stream>> {
        ++local_reqs;
        co_await local_gate;
        co_return Stream{.url = "file://" LYREN_TEST_DATA "/tone.flac"};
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
    REQUIRE(local_reqs == 1);
    set_quality(Quality::standard);
    CHECK(local_reqs == 1);
    playback.stop();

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

    player.stop();
}
