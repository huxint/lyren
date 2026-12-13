#include <doctest/doctest.h>

#include <format>
#include <string>

#include "async.hpp"
#include "http_server.hpp"
#include "spotify/client.hpp"
#include "spotify/spotify.hpp"

using namespace lyren;

namespace {
    using test::run;

    constexpr std::string_view track_id = "4uLU6hMCjMI75M1A2tKUQC";
    constexpr std::string_view key_hex = "d05ce1c0fb396e603be0e7c15934941f";

    std::string resolve_body() {
        return std::string(R"({"ok":true,"data":{"track":{)") + R"("id":")" + std::string(track_id) + R"(","uri":"spotify:track:)" + std::string(track_id) +
               R"(","title":"Never Gonna Give You Up","artist":"Rick Astley","artists":[{"id":"artist","name":"Rick Astley"}],"album":{"id":"album","name":"Whenever You Need Somebody"},"cover":"https://i.scdn.co/image/x","duration_ms":213560,"explicit":false,"playable":true},)" +
               R"("stream":{"url":"https://audio.example/x","key_hex":")" + std::string(key_hex) + R"(","format":"OGG_VORBIS_320","skip":167}}})";
    }
} // namespace

TEST_CASE("Spotify client maps the local service resolve response") {
    test::Server server([](std::string_view request) {
        CHECK(request.starts_with("POST /resolve HTTP/1.1"));
        CHECK(request.contains("Authorization: Bearer test-token"));
        return test::ok(resolve_body());
    });
    Loop loop;
    net::Http http;
    spotify::Client client{loop, http};
    auto result = run(loop, client.resolve("spotify:track:4uLU6hMCjMI75M1A2tKUQC", 320, server.url(), "test-token"));
    REQUIRE(result);
    CHECK(result->track.source == Source::spotify);
    CHECK(result->track.id == track_id);
    CHECK(result->track.title == "Never Gonna Give You Up");
    CHECK(result->track.artist == "Rick Astley");
    CHECK(result->track.album == "Whenever You Need Somebody");
    CHECK(result->track.duration == 213);
    CHECK(result->stream.url == "https://audio.example/x");
    CHECK(result->stream.level == "OGG_VORBIS_320");
    CHECK(result->stream.cipher == Cipher::spotify_ogg);
    CHECK(result->stream.skip == 167);
    REQUIRE(result->stream.decrypt_key);
    CHECK(std::format("{:02x}", (*result->stream.decrypt_key)[0]) == "d0");
}

TEST_CASE("Spotify client reports a service error") {
    test::Server server([](std::string_view) {
        return test::ok(R"({"ok":false,"error":{"code":"auth_required","message":"Spotify session expired"}})");
    });
    Loop loop;
    net::Http http;
    spotify::Client client{loop, http};
    auto result = run(loop, client.resolve("spotify:track:4uLU6hMCjMI75M1A2tKUQC", 320, server.url(), ""));
    REQUIRE_FALSE(result);
    CHECK(result.error() == "Spotify session expired");
}

TEST_CASE("Spotify client maps capabilities and the home feed") {
    test::Server server([](std::string_view request) {
        if (request.starts_with("GET /capabilities")) {
            return test::ok(
                R"({"ok":true,"data":{"search":{"tracks":true,"albums":true,"artists":true,"playlists":true,"users":false},"library":true,"likes":true,"lyrics":true,"artist_intro":true,"collect":true,"follow":true,"playlist_edit":true,"playlist_order":true,"private_playlists":true,"recommendations":true,"session_import":true,"qr_login":false}})");
        }
        if (request.starts_with("GET /home")) {
            return test::ok(
                R"({"ok":true,"data":{"sections":[{"id":"daily","title":"Daily Mixes","items":[{"kind":"playlist","id":"d1","title":"Daily 1","subtitle":"Spotify","cover":"","count":0,"count_kind":"none","owned":false,"collectable":false}]},{"id":"s1","title":"Made for you","items":[{"kind":"album","id":"a1","title":"Discovery","subtitle":"2001","cover":"","count":0,"count_kind":"none","owned":false,"collectable":true}]},{"id":"s2","title":"Top mixes","items":[{"kind":"album","id":"a1","title":"Discovery","subtitle":"2001","cover":"","count":0,"count_kind":"none","owned":false,"collectable":true},{"kind":"artist","id":"ar1","title":"Daft Punk","subtitle":"","cover":"","count":0,"count_kind":"none","owned":false,"collectable":false}]}]}})");
        }
        return test::ok(R"({"ok":false,"error":{"code":"not_found","message":"not found"}})");
    });

    Loop loop;
    net::Http http;
    spotify::Client client{loop, http};
    auto caps = run(loop, client.capabilities(server.url(), ""));
    REQUIRE(caps);
    CHECK(caps->search[0]);
    CHECK(caps->search[3]);
    CHECK_FALSE(caps->search[4]);
    CHECK(caps->library);
    CHECK(caps->lyrics);
    CHECK(caps->recommendations);

    auto home = run(loop, client.home(server.url(), ""));
    REQUIRE(home);
    REQUIRE(home->daily.size() == 1);
    CHECK(home->daily[0].kind == CardKind::playlist);
    REQUIRE(home->recommended.size() == 2);
    CHECK(home->recommended[0].kind == CardKind::album);
    CHECK(home->recommended[1].kind == CardKind::artist);
}

TEST_CASE("Spotify client writes follows and collections and reads them back") {
    test::Server server([](std::string_view request) {
        if (request.starts_with("POST /follow")) {
            CHECK(request.contains("\"artist\":\"ar\""));
            CHECK(request.contains("\"on\":true"));
            return test::ok(R"({"ok":true,"data":{"on":true}})");
        }
        if (request.starts_with("POST /collect")) {
            CHECK(request.contains("\"kind\":\"playlist\""));
            CHECK(request.contains("\"id\":\"p\""));
            CHECK(request.contains("\"on\":false"));
            return test::ok(R"({"ok":true,"data":{"on":false}})");
        }
        if (request.starts_with("GET /library/collected/albums")) {
            return test::ok(
                R"({"ok":true,"data":{"items":[{"kind":"album","id":"a","title":"Discovery","subtitle":"2001","cover":"","count":0,"count_kind":"none","owned":false,"collectable":true}]}})");
        }
        if (request.starts_with("GET /library/collected/playlists")) {
            return test::ok(
                R"({"ok":true,"data":{"items":[{"kind":"playlist","id":"p","title":"Hits","subtitle":"Spotify","cover":"","count":0,"count_kind":"none","owned":false,"collectable":true}]}})");
        }
        if (request.starts_with("GET /library/followed-artists")) {
            return test::ok(
                R"({"ok":true,"data":{"items":[{"kind":"artist","id":"ar","title":"Daft Punk","subtitle":"","cover":"","count":0,"count_kind":"none","owned":false,"collectable":false}]}})");
        }
        return test::ok(R"({"ok":false,"error":{"code":"not_found","message":"not found"}})");
    });

    Loop loop;
    net::Http http;
    spotify::Client client{loop, http};
    REQUIRE(run(loop, client.follow("ar", true, server.url(), "")));
    REQUIRE(run(loop, client.collect("playlist", "p", false, server.url(), "")));

    auto albums = run(loop, client.collected_albums(server.url(), ""));
    REQUIRE(albums);
    REQUIRE(albums->size() == 1);
    CHECK(albums->front().kind == CardKind::album);

    auto playlists = run(loop, client.collected_playlists(server.url(), ""));
    REQUIRE(playlists);
    REQUIRE(playlists->size() == 1);
    CHECK(playlists->front().title == "Hits");

    auto artists = run(loop, client.followed_artists(server.url(), ""));
    REQUIRE(artists);
    REQUIRE(artists->size() == 1);
    CHECK(artists->front().kind == CardKind::artist);
}

TEST_CASE("Spotify client writes playlist changes") {
    test::Server server([](std::string_view request) {
        if (request.starts_with("POST /playlists HTTP/1.1")) {
            CHECK(request.contains("\"name\":\"New mix\""));
            CHECK(request.contains("\"private\":true"));
            return test::ok(
                R"({"ok":true,"data":{"kind":"playlist","id":"p","title":"New mix","subtitle":"","cover":"","count":0,"count_kind":"songs","owned":true,"collectable":false}})");
        }
        if (request.starts_with("PATCH /playlists/p HTTP/1.1")) {
            CHECK(request.contains("\"name\":\"Renamed\""));
            return test::ok(
                R"({"ok":true,"data":{"kind":"playlist","id":"p","title":"Renamed","subtitle":"","cover":"","count":0,"count_kind":"songs","owned":true,"collectable":false}})");
        }
        if (request.starts_with("DELETE /playlists/p HTTP/1.1")) {
            return test::ok(R"({"ok":true,"data":{"deleted":true}})");
        }
        if (request.starts_with("POST /playlists/p/tracks HTTP/1.1")) {
            CHECK(request.contains("spotify:track:4uLU6hMCjMI75M1A2tKUQC"));
            return test::ok(R"({"ok":true,"data":{"written":1}})");
        }
        if (request.starts_with("DELETE /playlists/p/tracks HTTP/1.1")) {
            CHECK(request.contains("spotify:track:4uLU6hMCjMI75M1A2tKUQC"));
            return test::ok(R"({"ok":true,"data":{"removed":1}})");
        }
        if (request.starts_with("POST /playlists/p/reorder HTTP/1.1")) {
            CHECK(request.contains("spotify:track:4uLU6hMCjMI75M1A2tKUQC"));
            return test::ok(R"({"ok":true,"data":{"moved":1}})");
        }
        return test::ok(R"({"ok":false,"error":{"code":"not_found","message":"not found"}})");
    });

    Loop loop;
    net::Http http;
    spotify::Client client{loop, http};
    auto created = run(loop, client.create_playlist("New mix", true, server.url(), ""));
    REQUIRE(created);
    CHECK(created->id == "p");
    CHECK(created->title == "New mix");
    CHECK(created->owned);
    REQUIRE(run(loop, client.rename_playlist("p", "Renamed", server.url(), "")));
    REQUIRE(run(loop, client.delete_playlist("p", server.url(), "")));
    Track track{.id = "4uLU6hMCjMI75M1A2tKUQC", .source = Source::spotify};
    std::vector<Track> tracks{track};
    REQUIRE(run(loop, client.edit_playlist("p", tracks, true, server.url(), "")));
    REQUIRE(run(loop, client.edit_playlist("p", tracks, false, server.url(), "")));
    REQUIRE(run(loop, client.reorder_playlist("p", tracks, server.url(), "")));
}

TEST_CASE("Spotify rejects non-loopback service URLs") {
    Loop loop;
    net::Http http;
    spotify::Spotify provider{loop, http};
    auto result = run(loop, provider.import_session(R"({"service_url":"http://example.com","service_token":""})"));
    REQUIRE_FALSE(result);
    CHECK(result.error().find("loopback") != std::string::npos);
}

TEST_CASE("Spotify provider pages through playlists and liked songs") {
    const std::string a =
        R"({"id":"a","uri":"spotify:track:a","title":"A","artist":"X","artists":[],"album":{"id":"al","name":"Al"},"cover":"","duration_ms":1000,"explicit":false,"playable":true})";
    const std::string b =
        R"({"id":"b","uri":"spotify:track:b","title":"B","artist":"X","artists":[],"album":{"id":"al","name":"Al"},"cover":"","duration_ms":1000,"explicit":false,"playable":true})";
    test::Server server([&](std::string_view request) {
        if (request.starts_with("GET /health")) {
            return test::ok(R"({"ok":true,"data":{"service":"spotify-local","version":"0.1.0","logged_in":true,"device_name":"spotify-local"}})");
        }
        if (request.starts_with("GET /capabilities")) {
            return test::ok(R"({"ok":true,"data":{"search":{"tracks":true},"library":true,"likes":true,"lyrics":true}})");
        }
        if (request.starts_with("GET /playlists/p?offset=0")) {
            return test::ok(std::format(
                R"({{"ok":true,"data":{{"playlist":{{"id":"p","uri":"spotify:playlist:p","title":"P","creator":"","creator_id":"","cover":"","about":"","tags":[],"play_count":-1,"subscribed_count":-1,"count":2,"collected":false,"commentable":false,"collectable":true,"owned":true}},"tracks":{{"items":[{}],"next":1,"total":2}}}}}}}})",
                a));
        }
        if (request.starts_with("GET /playlists/p?offset=1")) {
            return test::ok(std::format(
                R"({{"ok":true,"data":{{"playlist":{{"id":"p","uri":"spotify:playlist:p","title":"P","creator":"","creator_id":"","cover":"","about":"","tags":[],"play_count":-1,"subscribed_count":-1,"count":2,"collected":false,"commentable":false,"collectable":true,"owned":true}},"tracks":{{"items":[{}],"next":null,"total":2}}}}}}}})",
                b));
        }
        if (request.starts_with("GET /library/liked?offset=0")) {
            return test::ok(std::format(R"({{"ok":true,"data":{{"items":[{}],"next":1,"total":2}}}})", a));
        }
        if (request.starts_with("GET /library/liked?offset=1")) {
            return test::ok(std::format(R"({{"ok":true,"data":{{"items":[{}],"next":null,"total":2}}}})", b));
        }
        return test::ok(R"({"ok":false,"error":{"code":"not_found","message":"not found"}})");
    });

    Loop loop;
    net::Http http;
    spotify::Spotify provider{loop, http};
    const std::string settings = std::format(R"({{"service_url":"{}","service_token":""}})", server.url());
    REQUIRE(run(loop, provider.import_session(settings)));

    auto playlist = run(loop, provider.tracks({.kind = CardKind::playlist, .source = Source::spotify, .id = "p"}));
    REQUIRE(playlist);
    REQUIRE(playlist->size() == 2);
    CHECK(playlist->at(0).id == "a");
    CHECK(playlist->at(1).id == "b");

    auto liked = run(loop, provider.tracks({.kind = CardKind::playlist, .source = Source::spotify, .id = "liked"}));
    REQUIRE(liked);
    REQUIRE(liked->size() == 2);
    CHECK(liked->at(0).id == "a");
    CHECK(liked->at(1).id == "b");

    auto page = run(loop, provider.playlist({.kind = CardKind::playlist, .source = Source::spotify, .id = "p"}));
    REQUIRE(page);
    REQUIRE(page->tracks.size() == 2);
    CHECK(page->count == 2);
    CHECK(page->next_offset == -1);

    auto liked_page = run(loop, provider.playlist({.kind = CardKind::playlist, .source = Source::spotify, .id = "liked"}));
    REQUIRE(liked_page);
    REQUIRE(liked_page->tracks.size() == 2);
    CHECK(liked_page->count == 2);
    CHECK(liked_page->next_offset == -1);
}

TEST_CASE("Spotify skips lyrics when the service does not advertise them") {
    test::Server server([](std::string_view request) {
        if (request.starts_with("GET /health")) {
            return test::ok(R"({"ok":true,"data":{"service":"spotify-local","version":"0.1.0","logged_in":true,"device_name":"spotify-local"}})");
        }
        if (request.starts_with("GET /capabilities")) {
            return test::ok(R"({"ok":true,"data":{"search":{"tracks":true},"library":true,"likes":true,"lyrics":false}})");
        }
        if (request.starts_with("GET /lyrics/")) {
            return test::ok(R"({"ok":true,"data":{"lines":[{"time_ms":0,"text":"unexpected"}]}})");
        }
        return test::ok(R"({"ok":false,"error":{"code":"not_found","message":"not found"}})");
    });

    Loop loop;
    net::Http http;
    spotify::Spotify provider{loop, http};
    const std::string settings = std::format(R"({{"service_url":"{}","service_token":""}})", server.url());
    REQUIRE(run(loop, provider.import_session(settings)));
    auto lyrics = run(loop, provider.lyrics({.id = "a", .source = Source::spotify}));
    REQUIRE(lyrics);
    CHECK(lyrics->empty());
}

TEST_CASE("Spotify client treats a rejected logout as an error") {
    test::Server server([](std::string_view request) {
        CHECK(request.starts_with("POST /logout HTTP/1.1"));
        return test::ok(R"({"ok":false,"error":{"code":"unauthorized","message":"bad token"}})");
    });
    Loop loop;
    net::Http http;
    spotify::Client client{loop, http};
    auto result = run(loop, client.logout(server.url(), ""));
    REQUIRE_FALSE(result);
    CHECK(result.error() == "bad token");
}

TEST_CASE("Spotify provider saves service settings and validates the account") {
    test::Server server([](std::string_view request) {
        if (request.starts_with("POST /logout")) {
            return test::ok(R"({"ok":true,"data":{"logged_in":false}})");
        }
        if (request.starts_with("GET /capabilities")) {
            return test::ok(
                R"({"ok":true,"data":{"search":{"tracks":true,"albums":true,"artists":true,"playlists":true,"users":false},"library":true,"likes":true,"lyrics":true,"artist_intro":true,"collect":true,"follow":true,"playlist_edit":true,"playlist_order":true,"private_playlists":true,"recommendations":true,"session_import":true,"qr_login":false}})");
        }
        CHECK(request.starts_with("GET /health HTTP/1.1"));
        if (request.contains("Authorization: Bearer saved-token")) {
            return test::ok(
                R"({"ok":true,"data":{"service":"spotify-local","version":"0.1.0","logged_in":true,"account":{"id":"u","name":"Listener","avatar":"https://i.scdn.co/image/x"},"device_name":"spotify-local"}})");
        }
        return test::ok(R"({"ok":true,"data":{"service":"spotify-local","version":"0.1.0","logged_in":false,"device_name":"spotify-local"}})");
    });

    Loop loop;
    net::Http http;
    spotify::Spotify provider{loop, http};
    const std::string settings = std::format(R"({{"service_url":"{}","service_token":"saved-token"}})", server.url());
    REQUIRE(run(loop, provider.import_session(settings)));
    CHECK(provider.logged_in());
    CHECK(provider.available());
    CHECK(provider.service_online());
    CHECK_FALSE(provider.automatic());
    CHECK(provider.on_demand);
    CHECK(provider.session().at("service_url") == server.url());
    CHECK(provider.session().at("service_token") == "saved-token");
    CHECK(provider.capabilities.search[0]);
    CHECK(provider.capabilities.search[1]);
    CHECK(provider.capabilities.library);
    CHECK(provider.capabilities.likes);
    CHECK(provider.capabilities.artist_intro);
    CHECK(provider.capabilities.collect_albums);
    CHECK(provider.capabilities.collect_playlists);
    CHECK(provider.capabilities.follow_artists);
    CHECK(provider.capabilities.playlist_edit);
    CHECK(provider.capabilities.playlist_order);
    CHECK(provider.capabilities.private_playlists);
    auto account = run(loop, provider.account());
    REQUIRE(account);
    CHECK(account->name == "Listener");

    auto check = run(loop, provider.check_session(settings));
    CHECK(check.signer.state == SessionCheck::State::ok);
    CHECK(check.account.state == SessionCheck::State::ok);

    auto logout = [&]() -> Task<Result<void>> {
        co_await provider.logout();
        co_return Result<void>{};
    };
    REQUIRE(run(loop, logout()));
    CHECK_FALSE(provider.logged_in());
    CHECK_FALSE(provider.available());
    CHECK(provider.session().empty());
}

TEST_CASE("Spotify stays hidden when the service has no signed-in account") {
    test::Server server([](std::string_view request) {
        if (request.starts_with("GET /health")) {
            return test::ok(R"({"ok":true,"data":{"service":"spotify-local","version":"0.1.0","logged_in":false,"device_name":"spotify-local"}})");
        }
        if (request.starts_with("GET /capabilities")) {
            return test::ok(
                R"({"ok":true,"data":{"search":{"tracks":true,"albums":true,"artists":true,"playlists":true,"users":false},"library":true,"likes":true,"collect":true,"follow":true,"recommendations":true}})");
        }
        return test::ok(R"({"ok":false,"error":{"code":"not_found","message":"not found"}})");
    });

    Loop loop;
    net::Http http;
    spotify::Spotify provider{loop, http};
    const std::string settings = std::format(R"({{"service_url":"{}","service_token":""}})", server.url());
    REQUIRE(run(loop, provider.import_session(settings)));
    CHECK_FALSE(provider.logged_in());
    CHECK_FALSE(provider.available());
    CHECK_FALSE(provider.capabilities.search[0]);
    CHECK_FALSE(provider.capabilities.library);
}

TEST_CASE("Spotify client parses search, track and lyrics responses") {
    test::Server server([](std::string_view request) {
        if (request.starts_with("GET /search?") && request.contains("type=album")) {
            return test::ok(
                R"({"ok":true,"data":{"items":[{"kind":"album","id":"a","title":"Discovery","subtitle":"2001","cover":"","count":0,"count_kind":"none","owned":false,"collectable":true}],"next":null,"total":1}})");
        }
        if (request.starts_with("GET /search?")) {
            return test::ok(
                R"({"ok":true,"data":{"items":[{"id":"4uLU6hMCjMI75M1A2tKUQC","uri":"spotify:track:4uLU6hMCjMI75M1A2tKUQC","title":"Never Gonna Give You Up","artist":"Rick Astley","artists":[],"album":{"id":"a","name":"Whenever You Need Somebody"},"cover":"","duration_ms":213560,"explicit":false,"playable":true}],"next":1,"total":1}})");
        }
        if (request.starts_with("GET /tracks/")) {
            return test::ok(
                R"({"ok":true,"data":{"id":"4uLU6hMCjMI75M1A2tKUQC","uri":"spotify:track:4uLU6hMCjMI75M1A2tKUQC","title":"Never Gonna Give You Up","artist":"Rick Astley","artists":[],"album":{"id":"a","name":"Whenever You Need Somebody"},"cover":"","duration_ms":213560,"explicit":false,"playable":true}})");
        }
        if (request.starts_with("GET /lyrics/")) {
            return test::ok(
                R"({"ok":true,"data":{"synced":true,"lines":[{"time_ms":19863,"text":"We're no strangers to love"},{"time_ms":23822,"text":"You know the rules and so do I"}]}})");
        }
        return test::ok(R"({"ok":false,"error":{"code":"not_found","message":"not found"}})");
    });

    Loop loop;
    net::Http http;
    spotify::Client client{loop, http};
    auto search = run(loop, client.search("Never Gonna Give You Up", SearchKind::tracks, 0, 1, server.url(), ""));
    REQUIRE(search);
    REQUIRE(search->tracks.size() == 1);
    CHECK(search->tracks[0].title == "Never Gonna Give You Up");
    CHECK(search->total == 1);
    CHECK(search->next_offset == 1);

    auto albums = run(loop, client.search("Daft Punk", SearchKind::albums, 0, 1, server.url(), ""));
    REQUIRE(albums);
    REQUIRE(albums->cards.size() == 1);
    CHECK(albums->cards[0].kind == CardKind::album);
    CHECK(albums->cards[0].title == "Discovery");

    auto track = run(loop, client.track("4uLU6hMCjMI75M1A2tKUQC", server.url(), ""));
    REQUIRE(track);
    CHECK(track->album == "Whenever You Need Somebody");

    auto lyrics = run(loop, client.lyrics("4uLU6hMCjMI75M1A2tKUQC", server.url(), ""));
    REQUIRE(lyrics);
    REQUIRE(lyrics->size() == 2);
    CHECK(lyrics->front().time == doctest::Approx(19.863));
    CHECK(lyrics->front().text == "We're no strangers to love");
}

TEST_CASE("Spotify client parses album, artist and playlist pages") {
    const std::string track =
        R"({"id":"4uLU6hMCjMI75M1A2tKUQC","uri":"spotify:track:4uLU6hMCjMI75M1A2tKUQC","title":"Never Gonna Give You Up","artist":"Rick Astley","artists":[],"album":{"id":"a","name":"Whenever You Need Somebody"},"cover":"","duration_ms":213560,"explicit":false,"playable":true})";
    test::Server server([&](std::string_view request) {
        if (request.starts_with("GET /albums/")) {
            return test::ok(std::format(
                R"({{"ok":true,"data":{{"album":{{"id":"a","title":"Whenever You Need Somebody","artist":"Rick Astley","artists":[{{"id":"ar","name":"Rick Astley"}}],"cover":"","date":"1987","company":"RCA","about":"","total":1}},"tracks":[{}]}}}})",
                track));
        }
        if (request.starts_with("GET /artists/") && request.find("/songs") != std::string_view::npos) {
            return test::ok(std::format(R"({{"ok":true,"data":{{"items":[{}],"next":null,"total":1}}}})", track));
        }
        if (request.starts_with("GET /artists/") && request.find("/albums") != std::string_view::npos) {
            return test::ok(
                R"({"ok":true,"data":{"items":[{"kind":"album","id":"a","title":"Whenever You Need Somebody","subtitle":"1987","cover":"","count":0,"count_kind":"none","owned":false,"collectable":true}],"next":null,"total":1}})");
        }
        if (request.starts_with("GET /artists/") && request.find("/intro") != std::string_view::npos) {
            return test::ok(R"({"ok":true,"data":{"sections":[{"heading":"About","text":"English singer."}]}})");
        }
        if (request.starts_with("GET /artists/")) {
            return test::ok(R"({"ok":true,"data":{"artist":{"id":"ar","name":"Rick Astley","avatar":"","about":"","followed":false,"songs":1,"albums":1}}})");
        }
        if (request.starts_with("GET /playlists/")) {
            return test::ok(std::format(
                R"({{"ok":true,"data":{{"playlist":{{"id":"p","title":"Hits","creator":"Spotify","creator_id":"spotify","cover":"","about":"","tags":[],"play_count":-1,"subscribed_count":-1,"count":1,"collected":false,"commentable":false,"collectable":true,"owned":false}},"tracks":{{"items":[{}],"next":null,"total":1}}}}}}}})",
                track));
        }
        return test::ok(R"({"ok":false,"error":{"code":"not_found","message":"not found"}})");
    });

    Loop loop;
    net::Http http;
    spotify::Client client{loop, http};
    auto album = run(loop, client.album("a", server.url(), ""));
    REQUIRE(album);
    CHECK(album->artist == "Rick Astley");
    CHECK(album->artist_id == "ar");
    CHECK(album->company == "RCA");
    REQUIRE(album->tracks.size() == 1);

    auto artist = run(loop, client.artist("ar", server.url(), ""));
    REQUIRE(artist);
    CHECK(artist->name == "Rick Astley");

    auto songs = run(loop, client.artist_songs("ar", 0, 50, server.url(), ""));
    REQUIRE(songs);
    CHECK(songs->tracks.size() == 1);

    auto albums = run(loop, client.artist_albums("ar", 0, 50, server.url(), ""));
    REQUIRE(albums);
    REQUIRE(albums->cards.size() == 1);
    CHECK(albums->cards[0].kind == CardKind::album);

    auto intro = run(loop, client.artist_intro("ar", server.url(), ""));
    REQUIRE(intro);
    REQUIRE(intro->size() == 1);
    CHECK(intro->front().first == "About");

    auto playlist = run(loop, client.playlist("p", 0, 100, server.url(), ""));
    REQUIRE(playlist);
    CHECK(playlist->title == "Hits");
    CHECK(playlist->creator == "Spotify");
    REQUIRE(playlist->tracks.size() == 1);
}

TEST_CASE("Spotify client parses library playlists, liked songs and writes likes") {
    const std::string track =
        R"({"id":"4uLU6hMCjMI75M1A2tKUQC","uri":"spotify:track:4uLU6hMCjMI75M1A2tKUQC","title":"Never Gonna Give You Up","artist":"Rick Astley","artists":[],"album":{"id":"a","name":"Whenever You Need Somebody"},"cover":"","duration_ms":213560,"explicit":false,"playable":true})";
    std::atomic<int> likes{0};
    test::Server server([&](std::string_view request) {
        if (request.starts_with("GET /library/playlists")) {
            return test::ok(
                R"({"ok":true,"data":{"liked":{"kind":"playlist","id":"liked","title":"Liked Songs","subtitle":"","cover":"","count":1,"count_kind":"songs","owned":false,"collectable":false},"items":[{"kind":"playlist","id":"p","title":"Hits","subtitle":"Spotify","cover":"","count":1,"count_kind":"songs","owned":false,"collectable":false}]}})");
        }
        if (request.starts_with("GET /library/liked")) {
            return test::ok(std::format(R"({{"ok":true,"data":{{"items":[{}],"next":null,"total":1}}}})", track));
        }
        if (request.starts_with("POST /like")) {
            ++likes;
            CHECK(request.contains("\"track\":\"4uLU6hMCjMI75M1A2tKUQC\""));
            CHECK(request.contains("\"on\":true"));
            return test::ok(R"({"ok":true,"data":{"on":true}})");
        }
        return test::ok(R"({"ok":false,"error":{"code":"not_found","message":"not found"}})");
    });

    Loop loop;
    net::Http http;
    spotify::Client client{loop, http};
    auto library = run(loop, client.library_playlists(server.url(), ""));
    REQUIRE(library);
    CHECK(library->liked.id == "liked");
    REQUIRE(library->items.size() == 1);
    CHECK(library->items[0].title == "Hits");

    auto liked = run(loop, client.liked_tracks(0, 500, server.url(), ""));
    REQUIRE(liked);
    CHECK(liked->tracks.size() == 1);

    REQUIRE(run(loop, client.like("4uLU6hMCjMI75M1A2tKUQC", true, server.url(), "")));
    CHECK(likes == 1);
}
