#include <doctest/doctest.h>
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
