#include "spotify/client.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <format>
#include <limits>
#include <string_view>
#include <vector>

#include <glaze/glaze.hpp>

#include "core/encoding.hpp"
#include "core/json.hpp"
#include "core/string_map.hpp"
#include "net/fetch.hpp"

namespace lyren::spotify {

    namespace {
        using Json = json::Value;

        std::string normalized_url(std::string_view url) {
            std::string out(url);
            while (!out.empty() && out.back() == '/') {
                out.pop_back();
            }
            return out;
        }

        std::string track_uri(std::string_view id) {
            return id.starts_with("spotify:") ? std::string(id) : std::format("spotify:track:{}", id);
        }

        std::string json_string(std::string_view text) {
            return json::write(std::string(text));
        }

        std::string track_uris_body(const std::vector<Track> &tracks) {
            std::string body = R"({"tracks":[)";
            for (size_t i = 0; i < tracks.size(); ++i) {
                if (i) {
                    body += ',';
                }
                body += json_string(track_uri(tracks[i].id));
            }
            body += "]}";
            return body;
        }

        std::vector<std::string> auth_headers(std::string_view token) {
            std::vector<std::string> headers;
            if (!token.empty()) {
                headers.push_back("Authorization: Bearer " + std::string(token));
            }
            return headers;
        }

        std::optional<crypto::Aes128Key> parse_key(std::string_view hex) {
            if (hex.size() != 32) {
                return std::nullopt;
            }
            crypto::Aes128Key key{};
            for (size_t i = 0; i < key.size(); ++i) {
                unsigned value = 0;
                const auto [end, error] = std::from_chars(hex.data() + i * 2, hex.data() + i * 2 + 2, value, 16);
                if (error != std::errc{} || end != hex.data() + i * 2 + 2) {
                    return std::nullopt;
                }
                key[i] = static_cast<unsigned char>(value);
            }
            return key;
        }

        std::string service_error(const Json &value, long status) {
            const auto &error = json::field(value, "error");
            const std::string message = json::text(error, "message");
            if (!message.empty()) {
                return message;
            }
            return std::format("Spotify service returned HTTP {}", status);
        }

        Result<Track> parse_track(const Json &value) {
            Track track{.source = Source::spotify};
            track.id = json::text(value, "id");
            track.title = json::text(value, "title");
            track.artist = json::text(value, "artist");
            if (track.id.empty() || track.title.empty()) {
                return std::unexpected("Spotify service returned incomplete track details");
            }
            const auto &album = json::field(value, "album");
            track.album = json::text(album, "name");
            track.album_id = json::text(album, "id");
            track.cover = json::text(value, "cover");
            const auto duration = json::number(json::field(value, "duration_ms"));
            track.duration = static_cast<uint32_t>(std::clamp(duration / 1000.0, 0.0, double(std::numeric_limits<uint32_t>::max())));
            for (const auto &artist : json::array(json::field(value, "artists"))) {
                track.artists.push_back({json::text(artist, "id"), json::text(artist, "name")});
            }
            if (track.artist_id.empty() && !track.artists.empty()) {
                track.artist_id = track.artists.front().id;
            }
            if (track.artist.empty()) {
                for (const auto &artist : track.artists) {
                    if (!track.artist.empty()) {
                        track.artist += " / ";
                    }
                    track.artist += artist.name;
                }
            }
            return track;
        }

        Result<Health> parse_health(const Json &value) {
            Health health{.logged_in = json::boolean(json::field(value, "logged_in"))};
            const auto &account = json::field(value, "account");
            health.name = json::text(account, "name");
            health.avatar = json::text(account, "avatar");
            return health;
        }

        Result<Stream> parse_stream(const Json &value) {
            Stream stream;
            stream.url = json::text(value, "url");
            stream.level = json::text(value, "format");
            const auto key = parse_key(json::text(value, "key_hex"));
            if (stream.url.empty() || stream.level.empty() || !key) {
                return std::unexpected("Spotify service returned an incomplete audio stream");
            }
            stream.decrypt_key = *key;
            stream.cipher = Cipher::spotify_ogg;
            stream.skip = static_cast<uint32_t>(std::max(0, json::count(json::field(value, "skip"))));
            return stream;
        }

        Result<Card> parse_card(const Json &value) {
            Card card;
            const std::string kind = json::text(value, "kind");
            card.kind = kind == "album" ? CardKind::album : kind == "artist" ? CardKind::artist : CardKind::playlist;
            card.source = Source::spotify;
            card.id = json::text(value, "id");
            card.title = json::text(value, "title");
            card.subtitle = json::text(value, "subtitle");
            card.cover = json::text(value, "cover");
            card.count = json::count(json::field(value, "count"));
            const std::string count_kind = json::text(value, "count_kind");
            card.count_kind = count_kind == "songs"    ? Card::Count::songs
                              : count_kind == "albums" ? Card::Count::albums
                              : count_kind == "fans"   ? Card::Count::fans
                                                       : Card::Count::none;
            card.owned = json::boolean(json::field(value, "owned"));
            card.collectable = json::boolean(json::field(value, "collectable"));
            if (card.id.empty() || card.title.empty()) {
                return std::unexpected("Spotify service returned incomplete card details");
            }
            return card;
        }

        int next_offset(const Json &value) {
            return json::field(value, "next").is_number() ? json::count(json::field(value, "next")) : -1;
        }

        Result<Batch> parse_track_page(const Json &data) {
            Batch batch;
            for (const auto &item : json::array(json::field(data, "items"))) {
                auto track = parse_track(item);
                if (!track) {
                    return std::unexpected(track.error());
                }
                batch.tracks.push_back(std::move(*track));
            }
            batch.total = json::count(json::field(data, "total"));
            batch.next_offset = next_offset(data);
            return batch;
        }

        Result<Batch> parse_card_page(const Json &data) {
            Batch batch;
            for (const auto &item : json::array(json::field(data, "items"))) {
                auto card = parse_card(item);
                if (!card) {
                    return std::unexpected(card.error());
                }
                batch.cards.push_back(std::move(*card));
            }
            batch.total = json::count(json::field(data, "total"));
            batch.next_offset = next_offset(data);
            return batch;
        }
    } // namespace

    Client::Client(Loop &loop, net::Http &http)
    : loop_(loop),
      http_(http) {}

    Task<Result<Health>> Client::health(std::string_view service_url, std::string_view service_token) {
        auto headers = auth_headers(service_token);
        auto response = co_await net::fetch_retry(loop_, http_, {.url = normalized_url(service_url) + "/health", .headers = std::move(headers)}, net::Retry::network);
        if (!response.error.empty()) {
            co_return std::unexpected("Spotify service is not running; start it and try again");
        }
        Json value;
        if (glz::read_json(value, response.body) || !value.is_object()) {
            co_return std::unexpected("Spotify service returned invalid JSON");
        }
        if (!json::boolean(json::field(value, "ok"))) {
            co_return std::unexpected(service_error(value, response.status));
        }
        if (response.status < 200 || response.status >= 300) {
            co_return std::unexpected(service_error(value, response.status));
        }
        co_return parse_health(json::field(value, "data"));
    }

    Task<Result<Json>> Client::get_json(std::string_view path, std::string_view service_url, std::string_view service_token) {
        auto headers = auth_headers(service_token);
        const std::string suffix = path.starts_with('/') ? std::string(path) : "/" + std::string(path);
        auto response = co_await net::fetch_retry(loop_, http_, {.url = normalized_url(service_url) + suffix, .headers = std::move(headers)}, net::Retry::network);
        if (!response.error.empty()) {
            co_return std::unexpected("Spotify service is not running; start it and try again");
        }
        Json value;
        if (glz::read_json(value, response.body) || !value.is_object()) {
            co_return std::unexpected("Spotify service returned invalid JSON");
        }
        if (!json::boolean(json::field(value, "ok"))) {
            co_return std::unexpected(service_error(value, response.status));
        }
        if (response.status < 200 || response.status >= 300) {
            co_return std::unexpected(service_error(value, response.status));
        }
        co_return json::field(value, "data");
    }

    Task<Result<Json>> Client::write(std::string_view method, std::string_view path, std::string_view body, std::string_view service_url, std::string_view service_token) {
        auto headers = auth_headers(service_token);
        headers.push_back("Content-Type: application/json");
        const std::string suffix = path.starts_with('/') ? std::string(path) : "/" + std::string(path);
        net::Request request{.url = normalized_url(service_url) + suffix, .headers = std::move(headers), .method = std::string(method)};
        if (!body.empty()) {
            request.body = std::string(body);
        }
        auto response = co_await net::fetch_retry(loop_, http_, std::move(request), net::Retry::never);
        if (!response.error.empty()) {
            co_return std::unexpected("Spotify service is not running; start it and try again");
        }
        Json value;
        if (glz::read_json(value, response.body) || !value.is_object()) {
            co_return std::unexpected("Spotify service returned invalid JSON");
        }
        if (!json::boolean(json::field(value, "ok"))) {
            co_return std::unexpected(service_error(value, response.status));
        }
        if (response.status < 200 || response.status >= 300) {
            co_return std::unexpected(service_error(value, response.status));
        }
        co_return json::field(value, "data");
    }

    Task<Result<void>> Client::post(std::string_view path, std::string_view body, std::string_view service_url, std::string_view service_token) {
        auto data = co_await write("POST", path, body, service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return Result<void>{};
    }

    Task<Result<std::vector<Card>>> Client::get_cards(std::string_view path, std::string_view service_url, std::string_view service_token) {
        auto data = co_await get_json(path, service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        std::vector<Card> cards;
        for (const auto &item : json::array(json::field(*data, "items"))) {
            auto card = parse_card(item);
            if (!card) {
                co_return std::unexpected(card.error());
            }
            cards.push_back(std::move(*card));
        }
        co_return cards;
    }

    Task<Result<ServiceCapabilities>> Client::capabilities(std::string_view service_url, std::string_view service_token) {
        auto data = co_await get_json("/capabilities", service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        ServiceCapabilities caps;
        const auto &search = json::field(*data, "search");
        if (search.is_object()) {
            caps.search = {json::boolean(json::field(search, "tracks")), json::boolean(json::field(search, "albums")), json::boolean(json::field(search, "artists")),
                           json::boolean(json::field(search, "playlists")), json::boolean(json::field(search, "users"))};
        }
        caps.library = json::boolean(json::field(*data, "library"));
        caps.likes = json::boolean(json::field(*data, "likes"));
        caps.artist_intro = json::boolean(json::field(*data, "artist_intro"));
        const bool collect = json::boolean(json::field(*data, "collect"));
        caps.collect_albums = collect;
        caps.collect_playlists = collect;
        caps.follow_artists = json::boolean(json::field(*data, "follow"));
        caps.playlist_edit = json::boolean(json::field(*data, "playlist_edit"));
        caps.playlist_order = json::boolean(json::field(*data, "playlist_order"));
        caps.private_playlists = json::boolean(json::field(*data, "private_playlists"));
        caps.recommendations = json::boolean(json::field(*data, "recommendations"));
        caps.lyrics = json::boolean(json::field(*data, "lyrics"));
        co_return caps;
    }

    Task<Result<Home>> Client::home(std::string_view service_url, std::string_view service_token) {
        auto data = co_await get_json("/home", service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        Home home;
        StringHashSet seen;
        for (const auto &section : json::array(json::field(*data, "sections"))) {
            const std::string id = json::text(section, "id");
            for (const auto &item : json::array(json::field(section, "items"))) {
                auto card = parse_card(item);
                if (!card) {
                    co_return std::unexpected(card.error());
                }
                if (id == "daily") {
                    home.daily.push_back(std::move(*card));
                } else if (seen.insert(lyren::key(*card)).second) {
                    home.recommended.push_back(std::move(*card));
                }
            }
        }
        co_return home;
    }

    Task<Result<LibraryResult>> Client::library_playlists(std::string_view service_url, std::string_view service_token) {
        auto data = co_await get_json("/library/playlists", service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        LibraryResult result;
        auto liked = parse_card(json::field(*data, "liked"));
        if (!liked) {
            co_return std::unexpected(liked.error());
        }
        result.liked = std::move(*liked);
        for (const auto &item : json::array(json::field(*data, "items"))) {
            auto card = parse_card(item);
            if (!card) {
                co_return std::unexpected(card.error());
            }
            result.items.push_back(std::move(*card));
        }
        co_return result;
    }

    Task<Result<Batch>> Client::liked_tracks(int offset, int limit, std::string_view service_url, std::string_view service_token) {
        auto data = co_await get_json(std::format("/library/liked?offset={}&limit={}", offset, limit), service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return parse_track_page(*data);
    }

    Task<Result<void>> Client::like(std::string_view track_id, bool on, std::string_view service_url, std::string_view service_token) {
        co_return co_await post("/like", std::format(R"({{"track":"{}","on":{}}})", track_id, on ? "true" : "false"), service_url, service_token);
    }

    Task<Result<void>> Client::follow(std::string_view artist_id, bool on, std::string_view service_url, std::string_view service_token) {
        co_return co_await post("/follow", std::format(R"({{"artist":"{}","on":{}}})", artist_id, on ? "true" : "false"), service_url, service_token);
    }

    Task<Result<void>> Client::collect(std::string_view kind, std::string_view id, bool on, std::string_view service_url, std::string_view service_token) {
        co_return co_await post("/collect", std::format(R"({{"kind":"{}","id":"{}","on":{}}})", kind, id, on ? "true" : "false"), service_url, service_token);
    }

    Task<Result<Card>> Client::create_playlist(std::string_view name, bool private_playlist, std::string_view service_url, std::string_view service_token) {
        const std::string body = std::format(R"({{"name":{},"private":{}}})", json_string(name), private_playlist ? "true" : "false");
        auto data = co_await write("POST", "/playlists", body, service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return parse_card(*data);
    }

    Task<Result<void>> Client::rename_playlist(std::string_view id, std::string_view name, std::string_view service_url, std::string_view service_token) {
        const std::string body = std::format(R"({{"name":{}}})", json_string(name));
        auto data = co_await write("PATCH", std::format("/playlists/{}", id), body, service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return Result<void>{};
    }

    Task<Result<void>> Client::delete_playlist(std::string_view id, std::string_view service_url, std::string_view service_token) {
        auto data = co_await write("DELETE", std::format("/playlists/{}", id), {}, service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return Result<void>{};
    }

    Task<Result<void>> Client::edit_playlist(std::string_view id, const std::vector<Track> &tracks, bool add, std::string_view service_url, std::string_view service_token) {
        auto data = co_await write(add ? "POST" : "DELETE", std::format("/playlists/{}/tracks", id), track_uris_body(tracks), service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return Result<void>{};
    }

    Task<Result<void>> Client::reorder_playlist(std::string_view id, const std::vector<Track> &tracks, std::string_view service_url, std::string_view service_token) {
        auto data = co_await write("POST", std::format("/playlists/{}/reorder", id), track_uris_body(tracks), service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return Result<void>{};
    }

    Task<Result<std::vector<Card>>> Client::collected_albums(std::string_view service_url, std::string_view service_token) {
        co_return co_await get_cards("/library/collected/albums", service_url, service_token);
    }

    Task<Result<std::vector<Card>>> Client::collected_playlists(std::string_view service_url, std::string_view service_token) {
        co_return co_await get_cards("/library/collected/playlists", service_url, service_token);
    }

    Task<Result<std::vector<Card>>> Client::followed_artists(std::string_view service_url, std::string_view service_token) {
        co_return co_await get_cards("/library/followed-artists", service_url, service_token);
    }

    Task<Result<AlbumInfo>> Client::album(std::string_view id, std::string_view service_url, std::string_view service_token) {
        auto data = co_await get_json(std::format("/albums/{}", id), service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        const auto &album = json::field(*data, "album");
        AlbumInfo info;
        info.artist = json::text(album, "artist");
        for (const auto &artist : json::array(json::field(album, "artists"))) {
            info.artist_id = json::text(artist, "id");
            break;
        }
        info.date = json::text(album, "date");
        info.company = json::text(album, "company");
        info.about = json::text(album, "about");
        for (const auto &item : json::array(json::field(*data, "tracks"))) {
            auto track = parse_track(item);
            if (!track) {
                co_return std::unexpected(track.error());
            }
            info.tracks.push_back(std::move(*track));
        }
        co_return info;
    }

    Task<Result<ArtistInfo>> Client::artist(std::string_view id, std::string_view service_url, std::string_view service_token) {
        auto data = co_await get_json(std::format("/artists/{}", id), service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        const auto &artist = json::field(*data, "artist");
        ArtistInfo info;
        info.name = json::text(artist, "name");
        info.avatar = json::text(artist, "avatar");
        info.songs = json::count(json::field(artist, "songs"));
        info.albums = json::count(json::field(artist, "albums"));
        if (json::field(artist, "followed").is_boolean()) {
            info.followed = json::boolean(json::field(artist, "followed"));
        }
        co_return info;
    }

    Task<Result<Batch>> Client::artist_songs(std::string_view id, int offset, int limit, std::string_view service_url, std::string_view service_token) {
        auto data = co_await get_json(std::format("/artists/{}/songs?offset={}&limit={}", id, offset, limit), service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return parse_track_page(*data);
    }

    Task<Result<Batch>> Client::artist_albums(std::string_view id, int offset, int limit, std::string_view service_url, std::string_view service_token) {
        auto data = co_await get_json(std::format("/artists/{}/albums?offset={}&limit={}", id, offset, limit), service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return parse_card_page(*data);
    }

    Task<Result<std::vector<std::pair<std::string, std::string>>>> Client::artist_intro(std::string_view id, std::string_view service_url, std::string_view service_token) {
        auto data = co_await get_json(std::format("/artists/{}/intro", id), service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        std::vector<std::pair<std::string, std::string>> sections;
        for (const auto &section : json::array(json::field(*data, "sections"))) {
            sections.emplace_back(json::text(section, "heading"), json::text(section, "text"));
        }
        co_return sections;
    }

    Task<Result<PlaylistInfo>> Client::playlist(std::string_view id, int offset, int limit, std::string_view service_url, std::string_view service_token) {
        auto data = co_await get_json(std::format("/playlists/{}?offset={}&limit={}", id, offset, limit), service_url, service_token);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        const auto &playlist = json::field(*data, "playlist");
        PlaylistInfo info;
        info.title = json::text(playlist, "title");
        info.cover = json::text(playlist, "cover");
        info.creator = json::text(playlist, "creator");
        info.creator_id = json::text(playlist, "creator_id");
        info.about = json::text(playlist, "about");
        info.play_count = static_cast<int64_t>(json::number(json::field(playlist, "play_count"), -1));
        info.subscribed_count = static_cast<int64_t>(json::number(json::field(playlist, "subscribed_count"), -1));
        info.count = json::count(json::field(playlist, "count"), -1);
        if (json::field(playlist, "collected").is_boolean()) {
            info.collected = json::boolean(json::field(playlist, "collected"));
        }
        if (json::field(playlist, "owned").is_boolean()) {
            info.owned = json::boolean(json::field(playlist, "owned"));
        }
        info.commentable = false;
        info.collectable = json::boolean(json::field(playlist, "collectable"));
        auto tracks = parse_track_page(json::field(*data, "tracks"));
        if (!tracks) {
            co_return std::unexpected(tracks.error());
        }
        info.tracks = std::move(tracks->tracks);
        info.next_offset = tracks->next_offset;
        if (info.count < 0) {
            info.count = static_cast<int>(info.tracks.size());
        }
        co_return info;
    }

    Task<Result<void>> Client::logout(std::string_view service_url, std::string_view service_token) {
        auto headers = auth_headers(service_token);
        auto response =
            co_await net::fetch_retry(loop_, http_, {.url = normalized_url(service_url) + "/logout", .body = std::string{}, .headers = std::move(headers)}, net::Retry::never);
        if (!response.error.empty()) {
            co_return std::unexpected("Spotify service is not running; start it and try again");
        }
        if (response.status < 200 || response.status >= 300) {
            Json value;
            static_cast<void>(glz::read_json(value, response.body));
            co_return std::unexpected(service_error(value, response.status));
        }
        if (response.body.empty()) {
            co_return Result<void>{};
        }
        Json value;
        if (glz::read_json(value, response.body) || !value.is_object()) {
            co_return std::unexpected("Spotify service returned invalid JSON");
        }
        if (!json::boolean(json::field(value, "ok"))) {
            co_return std::unexpected(service_error(value, response.status));
        }
        co_return Result<void>{};
    }

    Task<Result<Batch>> Client::search(std::string_view query, SearchKind kind, int offset, int limit, std::string_view service_url, std::string_view service_token) {
        const std::string type = kind == SearchKind::tracks      ? "track"
                                 : kind == SearchKind::albums    ? "album"
                                 : kind == SearchKind::artists   ? "artist"
                                 : kind == SearchKind::playlists ? "playlist"
                                                                 : "";
        if (type.empty()) {
            co_return std::unexpected("Spotify does not support user search");
        }
        auto headers = auth_headers(service_token);
        const std::string url = std::format("{}/search?q={}&type={}&offset={}&limit={}", normalized_url(service_url), encoding::url_encode(query), type, offset, limit);
        auto response = co_await net::fetch_retry(loop_, http_, {.url = url, .headers = std::move(headers)}, net::Retry::network);
        if (!response.error.empty()) {
            co_return std::unexpected("Spotify service is not running; start it and try again");
        }
        Json value;
        if (glz::read_json(value, response.body) || !value.is_object()) {
            co_return std::unexpected("Spotify service returned invalid JSON");
        }
        if (!json::boolean(json::field(value, "ok"))) {
            co_return std::unexpected(service_error(value, response.status));
        }
        if (response.status < 200 || response.status >= 300) {
            co_return std::unexpected(service_error(value, response.status));
        }
        const auto &data = json::field(value, "data");
        co_return kind == SearchKind::tracks ? parse_track_page(data) : parse_card_page(data);
    }

    Task<Result<Track>> Client::track(std::string_view id, std::string_view service_url, std::string_view service_token) {
        auto headers = auth_headers(service_token);
        const std::string url = std::format("{}/tracks/{}", normalized_url(service_url), id);
        auto response = co_await net::fetch_retry(loop_, http_, {.url = url, .headers = std::move(headers)}, net::Retry::network);
        if (!response.error.empty()) {
            co_return std::unexpected("Spotify service is not running; start it and try again");
        }
        Json value;
        if (glz::read_json(value, response.body) || !value.is_object()) {
            co_return std::unexpected("Spotify service returned invalid JSON");
        }
        if (!json::boolean(json::field(value, "ok"))) {
            co_return std::unexpected(service_error(value, response.status));
        }
        co_return parse_track(json::field(value, "data"));
    }

    Task<Result<std::vector<LyricLine>>> Client::lyrics(std::string_view id, std::string_view service_url, std::string_view service_token) {
        auto headers = auth_headers(service_token);
        const std::string url = std::format("{}/lyrics/{}", normalized_url(service_url), id);
        auto response = co_await net::fetch_retry(loop_, http_, {.url = url, .headers = std::move(headers)}, net::Retry::network);
        if (!response.error.empty()) {
            co_return std::unexpected("Spotify service is not running; start it and try again");
        }
        Json value;
        if (glz::read_json(value, response.body) || !value.is_object()) {
            co_return std::unexpected("Spotify service returned invalid JSON");
        }
        if (!json::boolean(json::field(value, "ok"))) {
            co_return std::unexpected(service_error(value, response.status));
        }
        std::vector<LyricLine> lines;
        for (const auto &line : json::array(json::field(json::field(value, "data"), "lines"))) {
            lines.push_back({
                .time = json::number(json::field(line, "time_ms")) / 1000.0,
                .text = json::text(line, "text"),
                .translation = json::text(line, "translation"),
                .romanization = json::text(line, "romanization"),
            });
        }
        co_return lines;
    }

    Task<Result<Resolved>> Client::resolve(std::string_view track_uri, std::optional<int> bitrate, std::string_view service_url, std::string_view service_token) {
        const std::string body = std::format(R"({{"track":"{}","bitrate":{}}})", track_uri, bitrate.value_or(320));
        auto headers = auth_headers(service_token);
        headers.push_back("Content-Type: application/json");
        auto response =
            co_await net::fetch_retry(loop_, http_, {.url = normalized_url(service_url) + "/resolve", .body = body, .headers = std::move(headers)}, net::Retry::network);
        if (!response.error.empty()) {
            co_return std::unexpected("Spotify service is not running; start it and try again");
        }
        Json value;
        if (glz::read_json(value, response.body) || !value.is_object()) {
            co_return std::unexpected("Spotify service returned invalid JSON");
        }
        if (!json::boolean(json::field(value, "ok"))) {
            co_return std::unexpected(service_error(value, response.status));
        }
        if (response.status < 200 || response.status >= 300) {
            co_return std::unexpected(service_error(value, response.status));
        }
        const auto &data = json::field(value, "data");
        auto track = parse_track(json::field(data, "track"));
        if (!track) {
            co_return std::unexpected(track.error());
        }
        auto stream = parse_stream(json::field(data, "stream"));
        if (!stream) {
            co_return std::unexpected(stream.error());
        }
        co_return Resolved{.track = std::move(*track), .stream = std::move(*stream)};
    }

} // namespace lyren::spotify
