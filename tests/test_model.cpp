#include <doctest/doctest.h>

#include <future>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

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
#include "audio/player.hpp"
#include "http_server.hpp"
#include "local/local.hpp"
#include "model_rig.hpp"
#include "subsonic/subsonic.hpp"
#include "temp_dir.hpp"

using namespace lyren;
using test::LibraryService;
using test::make_track;
using test::ModelRig;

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

TEST_CASE("LocalLibrary stays resident outside ProviderRegistry while multi-instance subsonic sources stay isolated") {
    Loop loop;
    net::Http http;
    Config config;
    Store store(":memory:");
    double clock = 100.0;

    test::TempDir dir;
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", dir.path / "Vinyl Demo.flac");
    local::LocalLibrary local_lib(loop, &store, dir.path / "covers");
    local_lib.on_change = [&] {
        loop.quit();
    };
    local_lib.set_folders({dir.path.string()});
    const auto guard = loop.after(5s, [&] {
        loop.quit();
    });
    loop.run();
    loop.cancel(guard);
    REQUIRE(local_lib.all_tracks().size() == 1);

    test::Service ncm;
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
    reg.add(Source::subsonic, sub_home, "home", "Home Subsonic", "Home");
    reg.add(Source::subsonic, sub_work, "work", "Work Subsonic", "Work");

    CHECK(reg.size() == 3);
    CHECK_FALSE(reg.contains(Source::local));

    Env env{.loop = loop,
            .http = http,
            .providers = std::move(reg),
            .config = config,
            .redraw = [] {},
            .now =
                [&] {
                    return clock;
                },
            .store = &store,
            .local = &local_lib};

    Library library(env);
    Social social(env, library);
    Browser browser(env, library, social, Source::local);

    CHECK(browser.active() == Source::netease);
    CHECK(browser.route().page == Page::recommend);

    // Local library and local detail routes keep the active online platform unchanged, searching from Page::local targets
    // local files, and on_local_changed refreshes cached local search results after a rescan.
    browser.open(Page::local);
    CHECK(browser.route().page == Page::local);
    CHECK(browser.active() == Source::netease);
    browser.query = "vinyl";
    browser.search();
    CHECK(browser.active() == Source::netease);
    CHECK(browser.search_source().source == Source::local);
    REQUIRE(browser.results(0).tracks.size() == 1);
    CHECK(browser.results(0).tracks[0].title == "Vinyl Demo");
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", dir.path / "Vinyl Bonus.flac");
    local_lib.on_change = [&] {
        browser.on_local_changed();
        loop.quit();
    };
    local_lib.rescan();
    const auto guard2 = loop.after(5s, [&] {
        loop.quit();
    });
    loop.run();
    loop.cancel(guard2);
    CHECK(browser.results(0).tracks.size() == 2);
    browser.open(Card{.kind = CardKind::album, .source = Source::local, .id = "local_album:vinyl", .title = "Vinyl"});
    CHECK(browser.route().page == Page::album);
    CHECK(browser.active() == Source::netease);
    browser.switch_platform(Source::local);
    CHECK(browser.active() == Source::netease);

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
    local::LocalLibrary local(rig.loop);
    rig.env.local = &local;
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

    browser.open(Page::local);
    browser.update_suggestions("private local query");
    const auto quit_after_local = rig.loop.after(220ms, [&] {
        rig.loop.quit();
    });
    rig.loop.run();
    rig.loop.cancel(quit_after_local);
    CHECK(suggest_calls == 2);
    CHECK(std::ranges::none_of(browser.suggestions(), [](const auto &s) {
        return s.text == "Online suggestion" || s.text == "Nightfall";
    }));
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

    accounts.on_probe_subsonic = [&]() -> std::unique_ptr<Provider> {
        return std::make_unique<subsonic::Subsonic>(rig.env.loop, rig.env.http, std::string{});
    };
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
