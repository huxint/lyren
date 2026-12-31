#include <doctest/doctest.h>
#include <sqlite3.h>
#include <taglib/fileref.h>
#include <taglib/tag.h>
#include <taglib/tpropertymap.h>

#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "app/model/browser.hpp"
#include "app/model/library.hpp"
#include "app/model/local_playlists.hpp"
#include "app/model/matcher.hpp"
#include "app/model/social.hpp"
#include "app/state.hpp"
#include "app/store.hpp"
#include "core/i18n.hpp"
#include "language_guard.hpp"
#include "local/local.hpp"
#include "model_rig.hpp"
#include "sys/paths.hpp"
#include "temp_dir.hpp"

using namespace lyren;
using test::LibraryService;
using test::make_track;
using test::ModelRig;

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

TEST_CASE("LocalLibrary scans local audio files with TagLib, caches in SQLite, and loads sibling LRC") {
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
    local::LocalLibrary provider(loop, &store, dir.path / "covers");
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

    const auto page = provider.search(" dEmO ", SearchKind::tracks, 0, 1);
    REQUIRE(page.tracks.size() == 1);
    CHECK(page.tracks.front().title == "Demo Song");
    CHECK(page.total == 2);
    CHECK(page.next_offset == 1);
    const auto take = provider.search("dEmO T", SearchKind::tracks, 0, 1);
    REQUIRE(take.tracks.size() == 1);
    CHECK(take.tracks.front().title == "Demo Take A");
    const auto back = provider.search("dEmO", SearchKind::tracks, 1, 1);
    CHECK(back.total == 2);
    CHECK(back.next_offset == -1);
    const auto stream = test::run(loop, provider.stream(page.tracks.front()));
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
    const auto next = provider.search("Demo", SearchKind::tracks, page.next_offset, 1);
    REQUIRE(next.tracks.size() == 1);
    CHECK(next.tracks.front().title == "Demo Take B");
    CHECK(next.next_offset == -1);

    std::ofstream(dir.path / "cover.jpg").put('x');
    std::filesystem::remove(dir.path / "Demo Song.flac");
    provider.rescan();
    wait_for_scan();
    REQUIRE(provider.all_tracks().size() == 1);
    CHECK(provider.all_tracks().front().cover == paths::file_uri(dir.path / "cover.jpg"));
    // The previous result set shrank while the next page was on its way.
    const auto stale = provider.search("Demo", SearchKind::tracks, 2, 1);
    CHECK(stale.tracks.empty());
    CHECK(stale.total == 1);
    CHECK(stale.next_offset == -1);
    const auto remaining = provider.search("Demo", SearchKind::tracks, 0, 1);
    REQUIRE(remaining.tracks.size() == 1);
    CHECK(remaining.tracks.front().title == "Demo Take B");

    std::filesystem::remove(dir.path / "cover.jpg");
    provider.rescan();
    wait_for_scan();
    local::LocalLibrary restored(loop, &store, dir.path / "covers");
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
    local::LocalLibrary provider(loop, &store, dir.path / "covers");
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
    local::LocalLibrary reloaded(loop, &store, dir.path / "covers");
    REQUIRE(reloaded.all_tracks().size() == 3);
    CHECK(reloaded.all_albums().size() == 3);
    REQUIRE_FALSE(reloaded.all_artists().empty());
    const auto past_end = reloaded.artist_songs(reloaded.all_artists().front().id, 100);
    CHECK(past_end.tracks.empty());
    CHECK(past_end.next_offset == -1);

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
    local::LocalLibrary provider(loop, nullptr, dir.path / "covers");
    const auto resolved = test::run(loop, provider.resolve_paths({literal_uri}));
    REQUIRE(resolved.size() == 1);
    CHECK(resolved.front().id == literal.string());
    CHECK(resolved.front().title == "Live%231");
    CHECK(paths::expand_user_path(resolved.front().cover) == sub / "cover.jpg");

    const auto stream = test::run(loop, provider.stream(resolved.front()));
    REQUIRE(stream);
    CHECK(paths::expand_user_path(stream->url) == literal);
}

TEST_CASE("LocalLibrary reads ReplayGain/R128 tags into Stream and auto-rescans subdirectories via inotify") {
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
    local::LocalLibrary provider(loop, &store, dir.path / "covers");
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

    const auto st = test::run(loop, provider.stream({.id = flac_track.string(), .source = Source::local}));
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

TEST_CASE("LocalLibrary groups multi-artist albums across modes, sorts by date/mtime, and resolves live album cards") {
    const test::LanguageGuard lang_guard;
    set_language(Language::en);

    test::TempDir dir;
    auto make_flac = [&](const std::filesystem::path &rel, const char *title, const char *artist, const char *album, const char *album_artist = "", const char *date = "",
                         unsigned track_no = 0, const char *disc = "", const char *compilation = "") {
        const auto path = dir.path / rel;
        std::filesystem::create_directories(path.parent_path());
        std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", path);
        TagLib::FileRef f(path.c_str());
        REQUIRE(f.tag());
        f.tag()->setTitle(TagLib::String(title, TagLib::String::UTF8));
        f.tag()->setArtist(TagLib::String(artist, TagLib::String::UTF8));
        f.tag()->setAlbum(TagLib::String(album, TagLib::String::UTF8));
        if (track_no > 0) {
            f.tag()->setTrack(track_no);
        }
        TagLib::PropertyMap props = f.file()->properties();
        if (*album_artist) {
            props.replace("ALBUMARTIST", TagLib::StringList(TagLib::String(album_artist, TagLib::String::UTF8)));
        }
        if (*date) {
            props.replace("DATE", TagLib::StringList(date));
        }
        if (*disc) {
            props.replace("DISCNUMBER", TagLib::StringList(disc));
        }
        if (*compilation) {
            props.replace("COMPILATION", TagLib::StringList(compilation));
        }
        f.file()->setProperties(props);
        REQUIRE(f.save());
        return path;
    };

    const auto ost_d1_t2 = make_flac("OST/CD1/02.flac", "End Theme", "Artist B", "Spirited OST", "", "2024-05-10", 2, "1/2");
    const auto ost_d1_t1 = make_flac("OST/CD1/01.flac", "Opening", "Artist A", "Spirited OST", "", "2024-05-10", 1, "1/2");
    const auto ost_d2_t1 = make_flac("OST/CD2/01.flac", "Encore", "Artist C", "Spirited OST", "", "2024-05-10", 1, "2/2");
    const auto queen_gh = make_flac("Queen/Greatest Hits/01.flac", "Bohemian", "Queen", "Greatest Hits", "", "1981", 1);
    const auto eagles_gh = make_flac("Eagles/Greatest Hits/01.flac", "Hotel", "Eagles", "Greatest Hits", "", "1976", 1);
    const auto dirty_a = make_flac("DirtyFlat/01.flac", "Mix A", "Singer X", "Dirty Comp", "Singer X", "2025-01-01", 1);
    const auto dirty_b = make_flac("DirtyFlat/02.flac", "Mix B", "Singer Y", "Dirty Comp", "Singer Y", "2025-01-01", 2);
    const auto partial_a = make_flac("PartialAA/01.flac", "Part 1", "Solo", "Partial", "Solo Band", "2024-11-01", 1);
    const auto partial_b = make_flac("PartialAA/02.flac", "Part 2", "Solo / Guest", "Partial", "", "2024-11-01", 2);
    const auto untagged = make_flac("Untagged/01.flac", "Loose", "", "", "", "");

    // Give PartialAA the newest mtime among tagged albums, and Untagged the newest overall.
    const auto now = std::filesystem::file_time_type::clock::now();
    for (const auto &p : {ost_d1_t2, ost_d1_t1, ost_d2_t1, queen_gh, eagles_gh, dirty_a, dirty_b}) {
        std::filesystem::last_write_time(p, now - 2h);
    }
    std::filesystem::last_write_time(partial_a, now - 30min);
    std::filesystem::last_write_time(partial_b, now - 30min);
    std::filesystem::last_write_time(untagged, now);

    Loop loop;
    Store store(":memory:");
    local::LocalLibrary lib(loop, &store, dir.path / "covers");
    lib.on_change = [&] {
        loop.quit();
    };
    lib.set_folders({dir.path.string()});
    const auto guard = loop.after(5s, [&] {
        loop.quit();
    });
    loop.run();
    loop.cancel(guard);
    REQUIRE_FALSE(lib.scanning());
    lib.on_change = {};

    auto find_album = [&](std::string_view title, std::string_view subtitle = {}) -> const Card * {
        for (const auto &c : lib.all_albums()) {
            if (c.title == title && (subtitle.empty() || c.subtitle == subtitle)) {
                return &c;
            }
        }
        return nullptr;
    };

    // 1. Default tag mode: multi-artist OST across CD1/CD2 stays merged and ordered by (disc, track_no);
    //    same-named albums in separate folders stay separate; partial ALBUMARTIST merges; untagged stays out.
    REQUIRE(lib.all_albums().size() == 6); // Dirty Comp x2, Greatest Hits x2, Partial, Spirited OST
    const Card *ost = find_album("Spirited OST");
    REQUIRE(ost != nullptr);
    CHECK(ost->count == 3);
    CHECK(ost->subtitle == "Various Artists");
    const auto ost_info = lib.album(ost->id);
    REQUIRE(ost_info);
    CHECK(ost_info->artist == "Various Artists");
    CHECK(ost_info->artist_id.empty());
    CHECK(ost_info->date == "2024-05-10");
    REQUIRE(ost_info->tracks.size() == 3);
    CHECK(ost_info->tracks[0].title == "Opening");
    CHECK(ost_info->tracks[1].title == "End Theme");
    CHECK(ost_info->tracks[2].title == "Encore");

    CHECK(find_album("Greatest Hits", "Queen") != nullptr);
    CHECK(find_album("Greatest Hits", "Eagles") != nullptr);
    const Card *partial = find_album("Partial");
    REQUIRE(partial != nullptr);
    CHECK(partial->count == 2);
    CHECK(partial->subtitle == "Solo Band");
    CHECK(lib.album_card_for_track(untagged.string()) == nullptr);

    // 2. Date sort orders newest first and builds year sections.
    lib.set_album_sort(LocalAlbumSort::date);
    REQUIRE(lib.all_albums().size() == 6);
    CHECK(lib.all_albums()[0].title == "Dirty Comp");
    CHECK(lib.all_albums()[2].title == "Partial");
    CHECK(lib.all_albums()[3].title == "Spirited OST");
    CHECK(lib.all_albums()[4].subtitle == "Queen");
    CHECK(lib.all_albums()[5].subtitle == "Eagles");
    REQUIRE(lib.album_sections().size() == 4);
    CHECK(lib.album_sections()[0].label == "2025");
    CHECK(lib.album_sections()[0].count == 2);
    CHECK(lib.album_sections()[1].label == "2024");
    CHECK(lib.album_sections()[1].count == 2);
    CHECK(lib.album_sections()[2].label == "1981");
    CHECK(lib.album_sections()[3].label == "1976");

    // 3. Album-title mode merges conflicting ALBUMARTIST and same-named albums.
    lib.set_album_group(LocalAlbumGroup::album);
    REQUIRE(lib.all_albums().size() == 4);
    const Card *dirty = find_album("Dirty Comp");
    REQUIRE(dirty != nullptr);
    CHECK(dirty->count == 2);
    CHECK(dirty->subtitle == "Various Artists");

    // 4. Folder mode turns each folder into one album (including Untagged and disc folders),
    //    and album_card_for_track resolves tracks dynamically to the active folder album.
    lib.set_album_group(LocalAlbumGroup::folder);
    CHECK(find_album("OST / CD1") != nullptr);
    CHECK(find_album("OST / CD2") != nullptr);
    CHECK(find_album("DirtyFlat") != nullptr);
    const Card *untagged_card = find_album("Untagged");
    REQUIRE(untagged_card != nullptr);
    const Card *resolved_untagged = lib.album_card_for_track(untagged.string());
    REQUIRE(resolved_untagged != nullptr);
    CHECK(resolved_untagged->id == untagged_card->id);
    const Card *resolved_ost = lib.album_card_for_track(ost_d1_t1.string());
    REQUIRE(resolved_ost != nullptr);
    CHECK(resolved_ost->title == "OST / CD1");

    // Last section in date sort holds undated folders.
    REQUIRE_FALSE(lib.album_sections().empty());
    CHECK(lib.album_sections().back().label.empty());

    // 5. Modified sort places the most recently touched folder first.
    lib.set_album_sort(LocalAlbumSort::modified);
    CHECK(lib.album_sections().empty());
    REQUIRE_FALSE(lib.all_albums().empty());
    CHECK(lib.all_albums()[0].title == "Untagged");
    CHECK(lib.all_albums()[1].title == "PartialAA");

    // 6. SQLite reload preserves LocalMeta (disc, track_no, date, album_artist) and language refresh updates Various Artists.
    local::LocalLibrary reloaded(loop, &store, dir.path / "covers", LocalAlbumGroup::tag, LocalAlbumSort::title);
    const Card *reloaded_ost = reloaded.album_card_for_track(ost_d1_t1.string());
    REQUIRE(reloaded_ost != nullptr);
    const auto reloaded_info = reloaded.album(reloaded_ost->id);
    REQUIRE(reloaded_info);
    CHECK(reloaded_info->date == "2024-05-10");
    REQUIRE(reloaded_info->tracks.size() == 3);
    CHECK(reloaded_info->tracks[0].title == "Opening");
    CHECK(reloaded_info->tracks[2].title == "Encore");
    set_language(Language::zh);
    reloaded.refresh_labels();
    CHECK(reloaded.album(reloaded_ost->id)->artist == "群星");
}

TEST_CASE("LocalLibrary rebuilds cached album groups after configured roots load") {
    test::TempDir dir;
    const auto cd1 = dir.path / "CD1";
    const auto cd2 = dir.path / "CD2";
    auto add_track = [](const std::filesystem::path &path, const char *title, const char *artist) {
        std::filesystem::create_directories(path.parent_path());
        std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", path);
        TagLib::FileRef file(path.c_str());
        REQUIRE(file.tag());
        file.tag()->setTitle(TagLib::String(title, TagLib::String::UTF8));
        file.tag()->setArtist(TagLib::String(artist, TagLib::String::UTF8));
        file.tag()->setAlbum(TagLib::String("Same album", TagLib::String::UTF8));
        REQUIRE(file.save());
    };
    add_track(cd1 / "01.flac", "First", "Artist A");
    add_track(cd2 / "01.flac", "Second", "Artist B");

    Loop loop;
    Store store(":memory:");
    const std::vector roots{cd1.string(), cd2.string()};
    auto scan = [&](local::LocalLibrary &library) {
        library.on_change = [&] {
            loop.quit();
        };
        library.set_folders(roots);
        if (library.scanning()) {
            const auto guard = loop.after(5s, [&] {
                loop.quit();
            });
            loop.run();
            loop.cancel(guard);
        }
        REQUIRE_FALSE(library.scanning());
        library.on_change = {};
    };

    {
        local::LocalLibrary first(loop, &store);
        scan(first);
        REQUIRE(first.all_albums().size() == 2);
    }
    local::LocalLibrary reloaded(loop, &store);
    scan(reloaded);
    REQUIRE(reloaded.all_albums().size() == 2);
    const auto first = reloaded.album(reloaded.all_albums()[0].id);
    const auto second = reloaded.album(reloaded.all_albums()[1].id);
    REQUIRE(first);
    REQUIRE(second);
    CHECK(first->tracks.size() == 1);
    CHECK(second->tracks.size() == 1);
}

TEST_CASE("Local album artist does not link to a different track artist") {
    test::TempDir dir;
    const auto path = dir.path / "Solo.flac";
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", path);
    {
        TagLib::FileRef file(path.c_str());
        REQUIRE(file.tag());
        file.tag()->setTitle(TagLib::String("Solo track", TagLib::String::UTF8));
        file.tag()->setArtist(TagLib::String("Solo", TagLib::String::UTF8));
        file.tag()->setAlbum(TagLib::String("Concert", TagLib::String::UTF8));
        auto props = file.file()->properties();
        props.replace("ALBUMARTIST", TagLib::StringList(TagLib::String("Solo Band", TagLib::String::UTF8)));
        file.file()->setProperties(props);
        REQUIRE(file.save());
    }
    Loop loop;
    local::LocalLibrary library(loop);
    library.on_change = [&] {
        loop.quit();
    };
    library.set_folders({dir.path.string()});
    const auto guard = loop.after(5s, [&] {
        loop.quit();
    });
    loop.run();
    loop.cancel(guard);
    REQUIRE_FALSE(library.scanning());
    REQUIRE(library.all_albums().size() == 1);
    const auto info = library.album(library.all_albums().front().id);
    REQUIRE(info);
    CHECK(info->artist == "Solo Band");
    CHECK(info->artist_id.empty());
}

TEST_CASE("Local search matches title and artist words across separate fields") {
    test::TempDir dir;
    const auto path = dir.path / "Moonlight.flac";
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", path);
    {
        TagLib::FileRef file(path.c_str());
        REQUIRE(file.tag());
        file.tag()->setTitle(TagLib::String("Moonlight", TagLib::String::UTF8));
        file.tag()->setArtist(TagLib::String("Alex", TagLib::String::UTF8));
        file.tag()->setAlbum(TagLib::String("Night", TagLib::String::UTF8));
        REQUIRE(file.save());
    }
    Loop loop;
    local::LocalLibrary library(loop);
    library.on_change = [&] {
        loop.quit();
    };
    library.set_folders({dir.path.string()});
    const auto guard = loop.after(5s, [&] {
        loop.quit();
    });
    loop.run();
    loop.cancel(guard);
    REQUIRE_FALSE(library.scanning());
    const auto page = library.search("Moonlight Alex", SearchKind::tracks, 0, 10);
    REQUIRE(page.tracks.size() == 1);
    CHECK(page.tracks.front().title == "Moonlight");
}

TEST_CASE("Local playback fallback finds a track by separate title and artist tags") {
    test::TempDir dir;
    const auto path = dir.path / "Moonlight.flac";
    std::filesystem::copy_file(LYREN_TEST_DATA "/tone.flac", path);
    {
        TagLib::FileRef file(path.c_str());
        REQUIRE(file.tag());
        file.tag()->setTitle(TagLib::String("Moonlight", TagLib::String::UTF8));
        file.tag()->setArtist(TagLib::String("Alex", TagLib::String::UTF8));
        file.tag()->setAlbum(TagLib::String("Night", TagLib::String::UTF8));
        REQUIRE(file.save());
    }
    test::ModelRig rig;
    rig.other.capabilities.search.fill(false);
    local::LocalLibrary library(rig.loop);
    rig.env.local = &library;
    library.on_change = [&] {
        rig.loop.quit();
    };
    library.set_folders({dir.path.string()});
    const auto guard = rig.loop.after(5s, [&] {
        rig.loop.quit();
    });
    rig.loop.run();
    rig.loop.cancel(guard);
    REQUIRE_FALSE(library.scanning());
    REQUIRE(library.all_tracks().size() == 1);
    Track target = library.all_tracks().front();
    target.source = Source::netease;
    target.id = "online-moonlight";
    const auto match = test::run(rig.loop, find_fallback_stream(rig.env, target, Quality::lossless, true));
    REQUIRE(match.has_value());
    CHECK(match->track.id == path.string());
    CHECK(match->track.source == Source::local);
}

TEST_CASE("Store v4 to v5 migration preserves playlists and listening history while upgrading local_tracks") {
    test::TempDir dir;
    const auto db_path = dir.path / "lyren.db";
    {
        sqlite3 *raw = nullptr;
        REQUIRE(sqlite3_open(db_path.c_str(), &raw) == SQLITE_OK);
        const char *v4_sql = R"SQL(
            CREATE TABLE local_playlists (id TEXT PRIMARY KEY, name TEXT NOT NULL, cover TEXT NOT NULL DEFAULT '', created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL);
            CREATE TABLE local_playlist_tracks (playlist_id TEXT NOT NULL, position INTEGER NOT NULL, source_id TEXT NOT NULL, track_id TEXT NOT NULL, track_json TEXT NOT NULL, PRIMARY KEY (playlist_id, position));
            CREATE TABLE listen_tracks (source_id TEXT NOT NULL, track_id TEXT NOT NULL, artist TEXT NOT NULL, artist_id TEXT NOT NULL, cover TEXT NOT NULL, track_json TEXT NOT NULL, PRIMARY KEY (source_id, track_id));
            CREATE TABLE listen_events (id INTEGER PRIMARY KEY AUTOINCREMENT, source_id TEXT NOT NULL, track_id TEXT NOT NULL, seconds INTEGER NOT NULL, ended INTEGER NOT NULL, played_at INTEGER NOT NULL);
            CREATE TABLE local_tracks (path TEXT PRIMARY KEY, mtime INTEGER NOT NULL, size INTEGER NOT NULL, track_json TEXT NOT NULL);
            INSERT INTO local_playlists(id, name, cover, created_at, updated_at) VALUES('p1', 'Keep Me', '', 100, 100);
            INSERT INTO local_tracks(path, mtime, size, track_json) VALUES('/old.flac', 1, 2, '{}');
            PRAGMA user_version = 4;
        )SQL";
        REQUIRE(sqlite3_exec(raw, v4_sql, nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(raw);
    }

    Store store(db_path);
    REQUIRE(store.open());
    const auto playlists = store.local_playlists();
    REQUIRE(playlists.size() == 1);
    CHECK(playlists[0].name == "Keep Me");
    CHECK(store.local_track_count() == 0);

    const std::array fresh{Store::LocalTrackCache{
        .track = {.id = "/new.flac", .title = "Fresh", .source = Source::local},
        .stamp = {123, 456},
        .meta = {.album_artist = "Band", .date = "2025-02-03", .disc = 2, .track_no = 7, .compilation = true},
    }};
    REQUIRE(store.update_local_tracks(fresh, {}));
    int loaded = 0;
    store.load_local_tracks([&](Track t, Store::FileStamp s, Store::LocalMeta m) {
        ++loaded;
        CHECK(t.id == "/new.flac");
        CHECK(s.mtime == 123);
        CHECK(m.album_artist == "Band");
        CHECK(m.date == "2025-02-03");
        CHECK(m.disc == 2);
        CHECK(m.track_no == 7);
        CHECK(m.compilation);
    });
    CHECK(loaded == 1);
}
