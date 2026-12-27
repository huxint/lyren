#include <doctest/doctest.h>

#include <atomic>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "async.hpp"
#include "core/crypto.hpp"
#include "core/encoding.hpp"
#include "core/loop.hpp"
#include "http_server.hpp"
#include "net/http.hpp"
#include "subsonic/subsonic.hpp"

namespace {
    std::string query_param(std::string_view req, std::string_view key) {
        const auto line_end = req.find("\r\n");
        auto line = req.substr(0, line_end);
        const auto sp1 = line.find(' ');
        if (sp1 == line.npos) {
            return {};
        }
        line.remove_prefix(sp1 + 1);
        const auto sp2 = line.find(' ');
        if (sp2 != line.npos) {
            line = line.substr(0, sp2);
        }
        const auto q = line.find('?');
        if (q == line.npos) {
            return {};
        }
        line.remove_prefix(q + 1);
        while (!line.empty()) {
            const auto amp = line.find('&');
            const auto part = line.substr(0, amp);
            if (const auto eq = part.find('='); eq != part.npos && part.substr(0, eq) == key) {
                return lyren::encoding::url_decode(part.substr(eq + 1));
            }
            if (amp == line.npos) {
                break;
            }
            line.remove_prefix(amp + 1);
        }
        return {};
    }

    std::vector<std::string> query_params(std::string_view req, std::string_view key) {
        std::vector<std::string> out;
        const auto line_end = req.find("\r\n");
        auto line = req.substr(0, line_end);
        const auto sp1 = line.find(' ');
        if (sp1 == line.npos) {
            return out;
        }
        line.remove_prefix(sp1 + 1);
        const auto sp2 = line.find(' ');
        if (sp2 != line.npos) {
            line = line.substr(0, sp2);
        }
        const auto q = line.find('?');
        if (q == line.npos) {
            return out;
        }
        line.remove_prefix(q + 1);
        while (!line.empty()) {
            const auto amp = line.find('&');
            const auto part = line.substr(0, amp);
            if (const auto eq = part.find('='); eq != part.npos && part.substr(0, eq) == key) {
                out.push_back(lyren::encoding::url_decode(part.substr(eq + 1)));
            }
            if (amp == line.npos) {
                break;
            }
            line.remove_prefix(amp + 1);
        }
        return out;
    }
} // namespace

TEST_CASE("subsonic normalize_base_url handles trailing slashes and /rest") {
    using lyren::subsonic::normalize_base_url;
    CHECK(normalize_base_url("  https://music.example.com/  ") == "https://music.example.com");
    CHECK(normalize_base_url("http://127.0.0.1:4533/rest/") == "http://127.0.0.1:4533");
    CHECK(normalize_base_url("https://host/navidrome/rest") == "https://host/navidrome");
    CHECK(normalize_base_url("ftp://host").empty());
    CHECK(normalize_base_url("https:///only-path").empty());
    CHECK(normalize_base_url("").empty());
}

TEST_CASE("subsonic auth modes, check_session, import_session, and logout") {
    using namespace lyren;
    std::string last_ping;
    bool reject_auth = false;
    test::Server server([&](std::string_view req) {
        if (req.starts_with("GET /rest/ping.view?")) {
            last_ping = std::string(req);
            if (reject_auth) {
                return test::ok(R"({"subsonic-response":{"status":"failed","version":"1.16.1","error":{"code":40,"message":"Wrong username or password"}}})");
            }
            return test::ok(R"({"subsonic-response":{"status":"ok","version":"1.16.1","type":"navidrome","serverVersion":"0.55.0","openSubsonic":true}})");
        }
        return test::ok(R"({"subsonic-response":{"status":"failed","error":{"code":70,"message":"not found"}}})");
    });

    Loop loop;
    net::Http http;
    subsonic::Subsonic provider(loop, http, "home");

    // Salted MD5 token auth (default)
    const std::string salted_json = std::format(R"({{"url":"{}/rest","username":"alice","password":"s3cret"}})", server.url());
    auto check = test::run(loop, provider.check_session(salted_json));
    CHECK(check.ok());
    CHECK(check.identity.detail == "navidrome 0.55.0");
    CHECK(check.account.detail == "alice");
    const std::string salt = query_param(last_ping, "s");
    REQUIRE_FALSE(salt.empty());
    CHECK(query_param(last_ping, "u") == "alice");
    CHECK(query_param(last_ping, "t") == crypto::md5_hex("s3cret" + salt));
    CHECK(query_param(last_ping, "c") == "Lyren");
    CHECK(query_param(last_ping, "f") == "json");

    // Failed credentials report server reachable and account failed
    reject_auth = true;
    auto bad_check = test::run(loop, provider.check_session(salted_json));
    CHECK_FALSE(bad_check.ok());
    CHECK(bad_check.signer.state == SessionCheck::State::ok);
    CHECK(bad_check.account.state == SessionCheck::State::failed);
    CHECK(bad_check.account.detail.contains("Wrong username or password"));

    // Legacy hex password auth
    reject_auth = false;
    const std::string legacy_json = std::format(R"({{"url":"{}","username":"bob","password":"pw!","legacy_auth":"1"}})", server.url());
    REQUIRE(test::run(loop, provider.import_session(legacy_json)));
    CHECK(provider.logged_in());
    CHECK(query_param(last_ping, "u") == "bob");
    CHECK(query_param(last_ping, "p") == "enc:" + encoding::hex("pw!"));
    CHECK(query_param(last_ping, "t").empty());

    // OpenSubsonic API key auth
    const std::string key_json = std::format(R"({{"url":"{}","api_key":"nav_key_123"}})", server.url());
    REQUIRE(test::run(loop, provider.import_session(key_json)));
    CHECK(query_param(last_ping, "apiKey") == "nav_key_123");
    CHECK(query_param(last_ping, "u").empty());
    auto acct = test::run(loop, provider.account());
    REQUIRE(acct);
    CHECK(acct->id == "api-key");

    // Logout strips secrets while preserving url for reconnect convenience
    test::run(loop, [&]() -> Task<int> {
        co_await provider.logout();
        co_return 0;
    }());
    CHECK_FALSE(provider.logged_in());
    CHECK(provider.session().contains("url"));
    CHECK_FALSE(provider.session().contains("api_key"));
    CHECK_FALSE(provider.session().contains("password"));
}

TEST_CASE("subsonic search, streaming quality, replay gain, and lyrics") {
    using namespace lyren;
    bool structured_available = true;
    std::vector<std::string> scrobbles;
    test::Server server([&](std::string_view req) {
        if (req.starts_with("GET /rest/ping.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","version":"1.16.1","openSubsonic":true}})");
        }
        if (req.starts_with("GET /rest/search3.view?")) {
            if (query_param(req, "songCount") != "0") {
                return test::ok(R"({"subsonic-response":{"status":"ok","searchResult3":{"song":[
                    {"id":"s1","title":"Nightfall","artist":"A / B","album":"Dusk","albumId":"al1","coverArt":"cov1","duration":245,
                     "artists":[{"id":"ar1","name":"Alpha"},{"id":"ar2","name":"Beta"}]}
                ]}}})");
            }
            if (query_param(req, "albumCount") != "0") {
                return test::ok(R"({"subsonic-response":{"status":"ok","searchResult3":{"album":[
                    {"id":"al1","name":"Dusk","artist":"Alpha","coverArt":"cov1","songCount":10}
                ]}}})");
            }
            return test::ok(R"({"subsonic-response":{"status":"ok","searchResult3":{"artist":[
                {"id":"ar1","name":"Alpha","coverArt":"cov_ar1","albumCount":3}
            ]}}})");
        }
        if (req.starts_with("GET /rest/getSong.view?")) {
            const auto id = query_param(req, "id");
            if (id == "s1") {
                return test::ok(R"({"subsonic-response":{"status":"ok","song":{
                    "id":"s1","title":"Nightfall","artist":"Alpha","album":"Dusk","albumId":"al1","coverArt":"cov1","duration":245,
                    "suffix":"flac","bitRate":1411,"bitDepth":24,"samplingRate":96000,
                    "replayGain":{"trackGain":-7.25,"trackPeak":0.985}
                }}})");
            }
            return test::ok(R"({"subsonic-response":{"status":"ok","song":{
                "id":"s2","title":"LoFi","artist":"Beta","suffix":"mp3","bitRate":128
            }}})");
        }
        if (req.starts_with("GET /rest/getLyricsBySongId.view?")) {
            if (!structured_available) {
                return test::ok(R"({"subsonic-response":{"status":"ok","lyricsList":{}}})");
            }
            return test::ok(R"({"subsonic-response":{"status":"ok","lyricsList":{"structuredLyrics":[
                {"lang":"ja","synced":true,"offset":100,"line":[{"start":2100,"value":"夢ならば"},{"start":5100,"value":"どれほど"}]},
                {"lang":"zh","synced":true,"offset":100,"line":[{"start":2100,"value":"若这一切"},{"start":5100,"value":"有多好"}]}
            ]}}})");
        }
        if (req.starts_with("GET /rest/getLyrics.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","lyrics":{"value":"[00:01.50]Legacy line\n[00:04.00]Second line"}}})");
        }
        if (req.starts_with("GET /rest/scrobble.view?")) {
            scrobbles.emplace_back(req);
            return test::ok(R"({"subsonic-response":{"status":"ok"}})");
        }
        return test::ok(R"({"subsonic-response":{"status":"failed","error":{"code":70,"message":"not found"}}})");
    });

    Loop loop;
    net::Http http;
    subsonic::Subsonic provider(loop, http, "studio");
    REQUIRE(test::run(loop, provider.import_session(std::format(R"({{"url":"{}","username":"u","password":"p"}})", server.url()))));

    auto songs = test::run(loop, provider.search("Night", SearchKind::tracks, 0, 20));
    REQUIRE(songs);
    REQUIRE(songs->tracks.size() == 1);
    const Track &t = songs->tracks.front();
    CHECK(t.source == Source::subsonic);
    CHECK(t.instance == "studio");
    CHECK(t.artist == "Alpha / Beta");
    CHECK(t.artists.size() == 2);
    CHECK(t.cover == "subsonic://studio/cov1");
    CHECK_FALSE(t.cover.contains("u="));
    CHECK_FALSE(t.cover.contains("t="));
    const auto parsed_cov = subsonic::parse_cover_uri(t.cover);
    REQUIRE(parsed_cov.has_value());
    CHECK(parsed_cov->first == "studio");
    CHECK(parsed_cov->second == "cov1");
    const std::string resolved_cov = provider.resolve_cover_url(parsed_cov->second, 240);
    CHECK(resolved_cov.starts_with(server.url() + "/rest/getCoverArt.view?"));
    CHECK(resolved_cov.contains("size=240"));
    auto again = test::run(loop, provider.track_detail("s1"));
    REQUIRE(again);
    CHECK(again->cover == t.cover);

    auto albums = test::run(loop, provider.search("Dusk", SearchKind::albums, 0, 20));
    REQUIRE(albums);
    REQUIRE(albums->cards.size() == 1);
    CHECK(albums->cards.front().instance == "studio");

    auto artists = test::run(loop, provider.search("Alpha", SearchKind::artists, 0, 20));
    REQUIRE(artists);
    REQUIRE(artists->cards.size() == 1);
    CHECK(artists->cards.front().kind == CardKind::artist);

    // Hi-Res FLAC requested at hires -> original stream, no transcode, ReplayGain populated, and only real tiers marked available (no fake lossless)
    auto hires = test::run(loop, provider.stream(t, Quality::hires));
    REQUIRE(hires);
    CHECK(hires->level == "hires");
    CHECK(hires->available_qualities == (quality_bit(Quality::standard) | quality_bit(Quality::higher) | quality_bit(Quality::exhigh) | quality_bit(Quality::hires)));
    CHECK(hires->gain == doctest::Approx(-7.25f));
    CHECK(hires->peak == doctest::Approx(0.985f));
    CHECK_FALSE(hires->url.contains("maxBitRate="));

    // Hi-Res FLAC requested at higher -> transcoded to 192 kbps mp3
    auto trans = test::run(loop, provider.stream(t, Quality::higher));
    REQUIRE(trans);
    CHECK(trans->level == "higher");
    CHECK(trans->url.contains("maxBitRate=192"));
    CHECK(trans->url.contains("format=mp3"));

    // 128 kbps MP3 requested at exhigh (320) -> skip redundant transcode
    auto low = test::run(loop, provider.stream(Track{.id = "s2", .source = Source::subsonic, .instance = "studio"}, Quality::exhigh));
    REQUIRE(low);
    CHECK(low->level == "standard");
    CHECK(low->available_qualities == quality_bit(Quality::standard));
    CHECK_FALSE(low->url.contains("maxBitRate="));

    // OpenSubsonic structured lyrics + translation merge with offset adjustment
    auto lrc = test::run(loop, provider.lyrics(t));
    REQUIRE(lrc);
    REQUIRE(lrc->size() == 2);
    CHECK((*lrc)[0].time == doctest::Approx(2.0));
    CHECK((*lrc)[0].text == "夢ならば");
    CHECK((*lrc)[0].translation == "若这一切");

    // Fallback to legacy getLyrics when getLyricsBySongId returns empty
    structured_available = false;
    auto legacy_lrc = test::run(loop, provider.lyrics(t));
    REQUIRE(legacy_lrc);
    REQUIRE(legacy_lrc->size() == 2);
    CHECK((*legacy_lrc)[0].time == doctest::Approx(1.5));
    CHECK((*legacy_lrc)[0].text == "Legacy line");

    // Scrobble start (now playing) and play (submission)
    test::run(loop, [&]() -> Task<int> {
        co_await provider.features.reporting.start("s1", "");
        co_await provider.features.reporting.play("s1", "", 180);
        co_return 0;
    }());
    REQUIRE(scrobbles.size() == 2);
    CHECK(query_param(scrobbles[0], "submission") == "false");
    CHECK(query_param(scrobbles[1], "submission") == "true");
    CHECK_FALSE(query_param(scrobbles[1], "time").empty());
}

TEST_CASE("subsonic library, playlists, starring, discovery, and artist fallback") {
    using namespace lyren;
    std::string last_update, last_create, last_star;
    test::Server server([&](std::string_view req) {
        if (req.starts_with("GET /rest/ping.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","version":"1.16.1"}})");
        }
        if (req.starts_with("GET /rest/getPlaylists.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","playlists":{"playlist":[
                {"id":"pl1","name":"Roadtrip","owner":"alice","songCount":3,"coverArt":"pl_cov"}
            ]}}})");
        }
        if (req.starts_with("GET /rest/getStarred2.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","starred2":{
                "song":[{"id":"s1","title":"Star Song","artist":"Alpha","duration":200}],
                "album":[{"id":"al1","name":"Star Album","artist":"Alpha","songCount":8}],
                "artist":[{"id":"ar1","name":"Alpha","albumCount":2}]
            }}})");
        }
        if (req.starts_with("GET /rest/getPlaylist.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","playlist":{"id":"pl1","name":"Roadtrip","owner":"alice","songCount":3,"entry":[
                {"id":"s1","title":"One","artist":"Alpha","duration":100},
                {"id":"s2","title":"Two","artist":"Beta","duration":110},
                {"id":"s1","title":"One","artist":"Alpha","duration":100}
            ]}}})");
        }
        if (req.starts_with("GET /rest/createPlaylist.view?")) {
            last_create = std::string(req);
            return test::ok(R"({"subsonic-response":{"status":"ok","playlist":{"id":"pl2","name":"Private Mix","owner":"alice","songCount":0}}})");
        }
        if (req.starts_with("GET /rest/updatePlaylist.view?")) {
            last_update = std::string(req);
            return test::ok(R"({"subsonic-response":{"status":"ok"}})");
        }
        if (req.starts_with("GET /rest/deletePlaylist.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok"}})");
        }
        if (req.starts_with("GET /rest/star.view?") || req.starts_with("GET /rest/unstar.view?")) {
            last_star = std::string(req);
            return test::ok(R"({"subsonic-response":{"status":"ok"}})");
        }
        if (req.starts_with("GET /rest/getGenres.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","genres":{"genre":[
                {"value":"Ambient","songCount":5,"albumCount":1},
                {"value":"Jazz","songCount":40,"albumCount":4}
            ]}}})");
        }
        if (req.starts_with("GET /rest/getAlbumList2.view?")) {
            const auto type = query_param(req, "type");
            if (type == "recent" || type == "frequent") {
                return test::ok(R"({"subsonic-response":{"status":"ok","albumList2":{}}})");
            }
            return test::ok(R"({"subsonic-response":{"status":"ok","albumList2":{"album":[
                {"id":"al9","name":"Fresh Album","artist":"Gamma","songCount":6}
            ]}}})");
        }
        if (req.starts_with("GET /rest/getArtist.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","artist":{
                "id":"ar1","name":"Alpha","albumCount":1,"starred":"2026-01-01T00:00:00Z",
                "album":[{"id":"al1","name":"Dusk","artist":"Alpha","songCount":2}]
            }}})");
        }
        if (req.starts_with("GET /rest/getTopSongs.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","topSongs":{}}})");
        }
        if (req.starts_with("GET /rest/getAlbum.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","album":{
                "id":"al1","name":"Dusk","artist":"Alpha","artistId":"ar1","year":2024,"starred":"2026-01-01",
                "song":[{"id":"s1","title":"One","artist":"Alpha","duration":180},{"id":"s2","title":"Two","artist":"Alpha","duration":200}]
            }}})");
        }
        if (req.starts_with("GET /rest/getAlbumInfo2.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","albumInfo":{"notes":"<p>Recorded live.</p>"}}})");
        }
        if (req.starts_with("GET /rest/getArtistInfo2.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","artistInfo2":{"biography":"<b>Indie</b> band."}}})");
        }
        if (req.starts_with("GET /rest/getRandomSongs.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","randomSongs":{"song":[{"id":"s9","title":"Rand","artist":"Z"}]}}})");
        }
        if (req.starts_with("GET /rest/getSimilarSongs2.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","similarSongs2":{"song":[{"id":"s8","title":"Sim","artist":"Y"}]}}})");
        }
        return test::ok(R"({"subsonic-response":{"status":"failed","error":{"code":70,"message":"not found"}}})");
    });

    Loop loop;
    net::Http http;
    subsonic::Subsonic provider(loop, http, "nas");
    REQUIRE(test::run(loop, provider.import_session(std::format(R"({{"url":"{}","username":"alice","password":"pw"}})", server.url()))));

    auto lib = test::run(loop, provider.user_playlists("alice"));
    REQUIRE(lib);
    CHECK(lib->first.id == "starred");
    CHECK(lib->first.count == 1);
    REQUIRE(lib->second.size() == 1);
    CHECK(lib->second.front().owned);

    auto likes = test::run(loop, provider.liked_ids("alice"));
    REQUIRE(likes);
    CHECK(*likes == std::vector<std::string>{"s1"});

    auto starred_tracks = test::run(loop, provider.tracks(lib->first));
    REQUIRE(starred_tracks);
    REQUIRE(starred_tracks->size() == 1);
    CHECK(starred_tracks->front().id == "s1");

    // Star / unstar routes id / albumId / artistId cleanly
    REQUIRE(test::run(loop, provider.like(Track{.id = "s1"}, true)));
    CHECK(last_star.starts_with("GET /rest/star.view?"));
    CHECK(query_param(last_star, "id") == "s1");
    REQUIRE(test::run(loop, provider.collect("al1", false)));
    CHECK(last_star.starts_with("GET /rest/unstar.view?"));
    CHECK(query_param(last_star, "albumId") == "al1");
    REQUIRE(test::run(loop, provider.follow("ar1", true)));
    CHECK(query_param(last_star, "artistId") == "ar1");

    auto col_albums = test::run(loop, provider.collected_albums());
    REQUIRE(col_albums);
    CHECK(col_albums->size() == 1);
    auto fol_artists = test::run(loop, provider.followed_artists());
    REQUIRE(fol_artists);
    CHECK(fol_artists->size() == 1);

    // Create private playlist issues createPlaylist + updatePlaylist(public=false)
    auto created = test::run(loop, provider.create_playlist("Private Mix", true));
    REQUIRE(created);
    CHECK(created->id == "pl2");
    CHECK(query_param(last_update, "public") == "false");

    // Removing one copy of duplicate "s1" + "s2" resolves 0-based indices [0, 1] without removing index 2
    REQUIRE(test::run(loop, provider.edit_playlist("pl1", {Track{.id = "s1"}, Track{.id = "s2"}}, false)));
    CHECK(query_params(last_update, "songIndexToRemove") == std::vector<std::string>{"0", "1"});

    // Reordering replaces playlist via createPlaylist?playlistId=...&songId=...
    REQUIRE(test::run(loop, provider.reorder_playlist("pl1", {Track{.id = "s2"}, Track{.id = "s1"}})));
    CHECK(query_param(last_create, "playlistId") == "pl1");
    CHECK(query_params(last_create, "songId") == std::vector<std::string>{"s2", "s1"});

    // Genres sorted by popularity; square by genre; album/artist info strip HTML
    auto cats = test::run(loop, provider.categories());
    REQUIRE(cats);
    REQUIRE(cats->hot.size() == 2);
    CHECK(cats->hot[0].name == "Jazz");

    auto sq = test::run(loop, provider.square("Jazz", 0));
    REQUIRE(sq);
    REQUIRE(sq->cards.size() == 1);
    CHECK(sq->cards[0].id == "al9");

    auto alb = test::run(loop, provider.album("al1"));
    REQUIRE(alb);
    CHECK(alb->collected);
    CHECK(alb->about == "Recorded live.");
    CHECK(alb->tracks.size() == 2);

    auto art = test::run(loop, provider.artist("ar1"));
    REQUIRE(art);
    CHECK(art->followed);
    CHECK(art->songs == 2);

    // Empty getTopSongs falls back to tracks from the artist's albums
    auto art_songs = test::run(loop, provider.artist_songs("ar1", 0));
    REQUIRE(art_songs);
    CHECK(art_songs->tracks.size() == 2);

    auto intro = test::run(loop, provider.artist_intro("ar1"));
    REQUIRE(intro);
    REQUIRE(intro->size() == 1);
    CHECK(intro->front().second == "Indie band.");

    auto fm = test::run(loop, provider.fm());
    REQUIRE(fm);
    CHECK(fm->size() == 1);

    auto sim = test::run(loop, provider.similar("s1"));
    REQUIRE(sim);
    CHECK(sim->size() == 1);
}

TEST_CASE("subsonic liked songs and playlists derive cover art from first track with coverArt") {
    using namespace lyren;
    test::Server server([](std::string_view req) {
        if (req.starts_with("GET /rest/ping.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","version":"1.16.1"}})");
        }
        if (req.starts_with("GET /rest/getPlaylists.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","playlists":{"playlist":[
                {"id":"pl1","name":"No Cover List","owner":"alice","songCount":2}
            ]}}})");
        }
        if (req.starts_with("GET /rest/getStarred2.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","starred2":{"song":[
                {"id":"s1","title":"No Art","artist":"Alpha","duration":180},
                {"id":"s2","title":"Has Art","artist":"Beta","coverArt":"cov_star","duration":200}
            ]}}})");
        }
        if (req.starts_with("GET /rest/getPlaylist.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","playlist":{"id":"pl1","name":"No Cover List","owner":"alice","songCount":2,"entry":[
                {"id":"s1","title":"No Art","artist":"Alpha","duration":180},
                {"id":"s3","title":"Has Art","artist":"Gamma","coverArt":"cov_pl","duration":210}
            ]}}})");
        }
        return test::ok(R"({"subsonic-response":{"status":"failed","error":{"code":70,"message":"not found"}}})");
    });

    Loop loop;
    net::Http http;
    subsonic::Subsonic provider(loop, http, "nas");
    REQUIRE(test::run(loop, provider.import_session(std::format(R"({{"url":"{}","username":"alice","password":"pw"}})", server.url()))));

    auto lib = test::run(loop, provider.user_playlists("alice"));
    REQUIRE(lib);
    CHECK(lib->first.cover == "subsonic://nas/cov_star");
    REQUIRE(lib->second.size() == 1);

    auto liked = test::run(loop, provider.playlist(lib->first));
    REQUIRE(liked);
    CHECK(liked->cover == "subsonic://nas/cov_star");

    auto pl = test::run(loop, provider.playlist(lib->second.front()));
    REQUIRE(pl);
    CHECK(pl->cover == "subsonic://nas/cov_pl");
}

TEST_CASE("subsonic guards stream auth across logout and session change, parses recordLabels, and syncs playlist privacy") {
    using namespace lyren;
    std::atomic<int> get_song_calls = 0;
    std::atomic<int> update_calls = 0;
    std::atomic<bool> logout_in_flight = false;
    std::string last_update;
    Loop loop;
    net::Http http;
    subsonic::Subsonic provider(loop, http, "nas");

    test::Server server([&](std::string_view req) {
        if (req.starts_with("GET /rest/ping.view?")) {
            return test::ok(R"({"subsonic-response":{"status":"ok","version":"1.16.1","openSubsonic":true}})");
        }
        if (req.starts_with("GET /rest/getSong.view?")) {
            ++get_song_calls;
            if (logout_in_flight.exchange(false)) {
                loop.post([&] {
                    spawn(provider.logout());
                });
            }
            const auto id = query_param(req, "id");
            if (id == "s-obj") {
                return test::ok(R"({"subsonic-response":{"status":"ok","song":{
                    "id":"s-obj","title":"Track","recordLabels":[{"name":"Warp"},{"name":""},{"name":"Ninja Tune"}]
                }}})");
            }
            return test::ok(R"({"subsonic-response":{"status":"ok","song":{
                "id":"s-str","title":"Track","recordLabels":["Sub Pop","Matador"]
            }}})");
        }
        if (req.starts_with("GET /rest/createPlaylist.view?")) {
            const auto name = query_param(req, "name");
            if (name == "Public Mix") {
                return test::ok(R"({"subsonic-response":{"status":"ok","playlist":{"id":"pl-pub","name":"Public Mix","owner":"alice","public":false}}})");
            }
            if (name == "Secret Mix") {
                return test::ok(R"({"subsonic-response":{"status":"ok","playlist":{"id":"pl-priv","name":"Secret Mix","owner":"alice","public":true}}})");
            }
            return test::ok(R"({"subsonic-response":{"status":"ok","playlist":{"id":"pl-same","name":"Already Public","owner":"alice","public":true}}})");
        }
        if (req.starts_with("GET /rest/updatePlaylist.view?")) {
            ++update_calls;
            last_update = std::string(req);
            return test::ok(R"({"subsonic-response":{"status":"ok"}})");
        }
        return test::ok(R"({"subsonic-response":{"status":"failed","error":{"code":70,"message":"not found"}}})");
    });

    REQUIRE(test::run(loop, provider.import_session(std::format(R"({{"url":"{}","username":"alice","password":"pw"}})", server.url()))));

    // OpenSubsonic recordLabels array of objects and fallback string array.
    auto obj_credits = test::run(loop, provider.song_credits(Track{.id = "s-obj", .source = Source::subsonic, .instance = "nas"}));
    REQUIRE(obj_credits);
    REQUIRE(obj_credits->entries.size() == 1);
    CHECK(obj_credits->entries[0] == std::pair<std::string, std::string>{"Label", "Warp / Ninja Tune"});

    auto str_credits = test::run(loop, provider.song_credits(Track{.id = "s-str", .source = Source::subsonic, .instance = "nas"}));
    REQUIRE(str_credits);
    REQUIRE(str_credits->entries.size() == 1);
    CHECK(str_credits->entries[0] == std::pair<std::string, std::string>{"Label", "Sub Pop / Matador"});

    // create_playlist reconciles public/private mismatch and updates card.hidden.
    auto pub = test::run(loop, provider.create_playlist("Public Mix", false));
    REQUIRE(pub);
    CHECK(pub->hidden == std::optional<bool>{false});
    CHECK(update_calls == 1);
    CHECK(query_param(last_update, "public") == "true");

    auto priv = test::run(loop, provider.create_playlist("Secret Mix", true));
    REQUIRE(priv);
    CHECK(priv->hidden == std::optional<bool>{true});
    CHECK(update_calls == 2);
    CHECK(query_param(last_update, "public") == "false");

    auto same = test::run(loop, provider.create_playlist("Already Public", false));
    REQUIRE(same);
    CHECK(same->hidden == std::optional<bool>{false});
    CHECK(update_calls == 2);

    // Session change mid-getSong aborts stream() instead of returning a URL signed with stale credentials.
    logout_in_flight = true;
    auto stale_stream = test::run(loop, provider.stream(Track{.id = "s-obj", .source = Source::subsonic, .instance = "nas"}, Quality::lossless));
    CHECK_FALSE(stale_stream);
    CHECK_FALSE(provider.logged_in());

    // Calling stream() while logged out (url kept, secrets cleared) fails up front without hitting getSong.
    const int calls_after_logout = get_song_calls.load();
    auto unauth_stream = test::run(loop, provider.stream(Track{.id = "s-obj", .source = Source::subsonic, .instance = "nas"}, Quality::lossless));
    CHECK_FALSE(unauth_stream);
    CHECK(get_song_calls == calls_after_logout);
}
