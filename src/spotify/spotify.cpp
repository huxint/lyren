#include "spotify/spotify.hpp"

#include <format>

#include <glaze/glaze.hpp>

#include "core/json.hpp"
#include "core/log.hpp"

namespace lyren::spotify {

    namespace {
        using Json = json::Value;

        std::string track_uri(std::string_view id) {
            return id.starts_with("spotify:") ? std::string(id) : std::format("spotify:track:{}", id);
        }

        int bitrate_for(Quality quality) {
            switch (quality) {
                case Quality::standard:
                    return 96;
                case Quality::higher:
                    return 160;
                case Quality::exhigh:
                case Quality::lossless:
                case Quality::hires:
                    return 320;
            }
            return 320;
        }

        Result<StringMap<std::string>> parse_settings(std::string_view text) {
            StringMap<std::string> settings;
            if (glz::read_json(settings, text)) {
                return std::unexpected("Could not parse Spotify service settings");
            }
            const auto &url = get(settings, "service_url");
            if (!url.starts_with("http://") && !url.starts_with("https://")) {
                return std::unexpected("Spotify service URL must start with http:// or https://");
            }
            if (url.find(' ') != std::string::npos) {
                return std::unexpected("Spotify service URL must not contain spaces");
            }
            const std::string_view view(url);
            auto authority = view.substr(view.find("://") + 3);
            authority = authority.substr(0, authority.find_first_of("/?#"));
            if (authority.contains('@')) {
                return std::unexpected("Spotify service URL must use a loopback address");
            }
            auto host = authority;
            if (host.starts_with("[")) {
                const auto close = host.find(']');
                host = host.substr(0, close == std::string_view::npos ? host.size() : close + 1);
            } else {
                host = host.substr(0, host.find(':'));
            }
            if (host != "127.0.0.1" && host != "localhost" && host != "[::1]") {
                return std::unexpected("Spotify service URL must use a loopback address");
            }
            return settings;
        }
    } // namespace

    Spotify::Spotify(Loop &loop, net::Http &http)
    : client_(loop, http) {
        capabilities.search = {};
        capabilities.accounts = true;
        capabilities.session_import = true;
        capabilities.offline = false;
        on_demand = true;
    }

    void Spotify::apply_capabilities(const ServiceCapabilities &caps) {
        capabilities.search = caps.search;
        capabilities.library = caps.library;
        capabilities.likes = caps.likes;
        capabilities.artist_intro = caps.artist_intro;
        capabilities.collect_albums = caps.collect_albums;
        capabilities.collect_playlists = caps.collect_playlists;
        capabilities.follow_artists = caps.follow_artists;
        capabilities.playlist_edit = caps.playlist_edit;
        capabilities.playlist_order = caps.playlist_order;
        capabilities.private_playlists = caps.private_playlists;
        recommendations_ = caps.recommendations;
        lyrics_ = caps.lyrics;
        if (recommendations_) {
            features.daily.playlists = [this]() {
                return daily_playlists();
            };
        } else {
            features.daily.playlists = {};
            home_.reset();
        }
    }

    void Spotify::reset_capabilities() {
        capabilities.search = {true, false, false, false, false};
        capabilities.library = false;
        capabilities.likes = false;
        capabilities.artist_intro = false;
        capabilities.collect_albums = capabilities.collect_playlists = capabilities.follow_artists = false;
        capabilities.playlist_edit = capabilities.playlist_order = capabilities.private_playlists = false;
        capabilities.offline = false;
        capabilities.session_import = true;
        recommendations_ = false;
        lyrics_ = false;
        features.daily.playlists = {};
        home_.reset();
    }

    void Spotify::hide_capabilities() {
        capabilities.search = {};
        capabilities.library = false;
        capabilities.likes = false;
        capabilities.artist_intro = false;
        capabilities.collect_albums = capabilities.collect_playlists = capabilities.follow_artists = false;
        capabilities.playlist_edit = capabilities.playlist_order = capabilities.private_playlists = false;
        capabilities.offline = false;
        recommendations_ = false;
        lyrics_ = false;
        features.daily.playlists = {};
        home_.reset();
    }

    Task<Result<void>> Spotify::initialize() {
        const auto &url = get(session_, "service_url");
        checked_ = true;
        if (url.empty()) {
            service_ok_ = false;
            hide_capabilities();
            co_return Result<void>{};
        }
        auto health = co_await client_.health(url, get(session_, "service_token"));
        if (!health) {
            logged_in_ = false;
            service_ok_ = false;
            hide_capabilities();
            co_return Result<void>{};
        }
        service_ok_ = true;
        logged_in_ = health->logged_in;
        account_name_ = health->name;
        account_avatar_ = health->avatar;
        if (!logged_in_) {
            hide_capabilities();
            co_return Result<void>{};
        }
        auto caps = co_await client_.capabilities(url, get(session_, "service_token"));
        if (caps) {
            apply_capabilities(*caps);
        } else {
            reset_capabilities();
        }
        co_return Result<void>{};
    }

    Task<Result<void>> Spotify::import_session(std::string text) {
        auto settings = parse_settings(text);
        if (!settings) {
            co_return std::unexpected(settings.error());
        }
        const auto &url = get(*settings, "service_url");
        auto health = co_await client_.health(url, get(*settings, "service_token"));
        if (!health) {
            service_ok_ = false;
            co_return std::unexpected(health.error());
        }
        service_ok_ = true;
        checked_ = true;
        session_ = std::move(*settings);
        logged_in_ = health->logged_in;
        account_name_ = health->name;
        account_avatar_ = health->avatar;
        if (!logged_in_) {
            hide_capabilities();
        } else {
            auto caps = co_await client_.capabilities(get(session_, "service_url"), get(session_, "service_token"));
            if (caps) {
                apply_capabilities(*caps);
            } else {
                reset_capabilities();
            }
        }
        if (on_session_) {
            on_session_();
        }
        co_return Result<void>{};
    }

    Task<SessionCheck> Spotify::check_session(std::string text) {
        using State = SessionCheck::State;
        SessionCheck check;
        auto settings = parse_settings(text);
        if (!settings) {
            check.signer = {State::failed, settings.error()};
            co_return check;
        }
        check.signer = {State::ok, get(*settings, "service_url")};
        check.identity = {State::skipped, "Not required"};
        auto health = co_await client_.health(get(*settings, "service_url"), get(*settings, "service_token"));
        if (!health) {
            check.account = {State::failed, health.error()};
            co_return check;
        }
        if (!health->logged_in) {
            check.account = {State::failed, "Spotify is not signed in"};
            co_return check;
        }
        check.account = {State::ok, health->name.empty() ? std::string("Signed in") : health->name};
        co_return check;
    }

    Task<Result<Account>> Spotify::account() {
        if (!logged_in_) {
            co_return std::unexpected("Connect a running Spotify service and sign in");
        }
        const std::string name = account_name_.empty() ? "Spotify" : account_name_;
        co_return Account{.id = name, .name = name, .avatar = account_avatar_};
    }

    Task<void> Spotify::logout() {
        const std::string url = get(session_, "service_url");
        const std::string token = get(session_, "service_token");
        if (!url.empty()) {
            auto result = co_await client_.logout(url, token);
            if (!result) {
                service_ok_ = false;
                log::warn("Spotify logout failed: {}", result.error());
            } else {
                service_ok_ = true;
            }
        }
        session_.clear();
        logged_in_ = false;
        checked_ = true;
        account_name_.clear();
        account_avatar_.clear();
        hide_capabilities();
        if (on_session_) {
            on_session_();
        }
        co_return;
    }

    Task<Result<Batch>> Spotify::search(std::string query, SearchKind kind, int offset, int limit) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.search(query, kind, offset, limit, url, get(session_, "service_token"));
    }

    Task<Result<Stream>> Spotify::stream(Track track, Quality quality) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        auto resolved = co_await client_.resolve(track_uri(track.id), bitrate_for(quality), url, get(session_, "service_token"));
        if (!resolved) {
            co_return std::unexpected(resolved.error());
        }
        co_return std::move(resolved->stream);
    }

    Task<Result<std::vector<LyricLine>>> Spotify::lyrics(Track track) {
        if (!lyrics_) {
            co_return std::vector<LyricLine>{};
        }
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.lyrics(track.id, url, get(session_, "service_token"));
    }

    Task<Result<std::vector<Track>>> Spotify::tracks(Card card) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        if (card.kind == CardKind::album) {
            auto album = co_await client_.album(card.id, url, get(session_, "service_token"));
            if (!album) {
                co_return std::unexpected(album.error());
            }
            co_return std::move(album->tracks);
        }
        if (card.kind == CardKind::artist) {
            auto songs = co_await client_.artist_songs(card.id, 0, 50, url, get(session_, "service_token"));
            if (!songs) {
                co_return std::unexpected(songs.error());
            }
            co_return std::move(songs->tracks);
        }
        if (card.id == "liked") {
            std::vector<Track> tracks;
            for (int offset = 0;;) {
                auto page = co_await client_.liked_tracks(offset, 500, url, get(session_, "service_token"));
                if (!page) {
                    co_return std::unexpected(page.error());
                }
                const int next = page->next_offset;
                const bool empty = page->tracks.empty();
                for (auto &track : page->tracks) {
                    tracks.push_back(std::move(track));
                }
                if (empty || next < 0 || next <= offset) {
                    break;
                }
                offset = next;
            }
            co_return tracks;
        }
        std::vector<Track> tracks;
        for (int offset = 0;;) {
            auto page = co_await client_.playlist(card.id, offset, 100, url, get(session_, "service_token"));
            if (!page) {
                co_return std::unexpected(page.error());
            }
            const int next = page->next_offset;
            const bool empty = page->tracks.empty();
            for (auto &track : page->tracks) {
                tracks.push_back(std::move(track));
            }
            if (empty || next < 0 || next <= offset) {
                break;
            }
            offset = next;
        }
        co_return tracks;
    }

    Task<Result<Track>> Spotify::track_detail(std::string id) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.track(id, url, get(session_, "service_token"));
    }

    Task<Result<AlbumInfo>> Spotify::album(std::string id) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.album(id, url, get(session_, "service_token"));
    }

    Task<Result<ArtistInfo>> Spotify::artist(std::string id) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.artist(id, url, get(session_, "service_token"));
    }

    Task<Result<Batch>> Spotify::artist_songs(std::string id, int offset) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.artist_songs(id, offset, 50, url, get(session_, "service_token"));
    }

    Task<Result<Batch>> Spotify::artist_albums(std::string id, int offset) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.artist_albums(id, offset, 50, url, get(session_, "service_token"));
    }

    Task<Result<std::vector<std::pair<std::string, std::string>>>> Spotify::artist_intro(std::string id) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.artist_intro(id, url, get(session_, "service_token"));
    }

    Task<Result<PlaylistInfo>> Spotify::playlist(Card card) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        if (card.id == "liked") {
            PlaylistInfo info;
            info.title = "Liked Songs";
            info.commentable = false;
            info.collectable = false;
            for (int offset = 0;;) {
                auto page = co_await client_.liked_tracks(offset, 500, url, get(session_, "service_token"));
                if (!page) {
                    co_return std::unexpected(page.error());
                }
                const int next = page->next_offset;
                const bool empty = page->tracks.empty();
                if (info.count < 0) {
                    info.count = page->total;
                }
                for (auto &track : page->tracks) {
                    info.tracks.push_back(std::move(track));
                }
                if (empty || next < 0 || next <= offset) {
                    break;
                }
                offset = next;
            }
            if (info.count <= 0 && !info.tracks.empty()) {
                info.count = static_cast<int>(info.tracks.size());
            }
            info.next_offset = -1;
            co_return info;
        }
        PlaylistInfo info;
        bool first = true;
        for (int offset = 0;;) {
            auto page = co_await client_.playlist(card.id, offset, 100, url, get(session_, "service_token"));
            if (!page) {
                co_return std::unexpected(page.error());
            }
            const int next = page->next_offset;
            const bool empty = page->tracks.empty();
            if (first) {
                info = std::move(*page);
                first = false;
            } else {
                for (auto &track : page->tracks) {
                    info.tracks.push_back(std::move(track));
                }
            }
            if (empty || next < 0 || next <= offset) {
                break;
            }
            offset = next;
        }
        if (info.count <= 0 && !info.tracks.empty()) {
            info.count = static_cast<int>(info.tracks.size());
        }
        info.next_offset = -1;
        co_return info;
    }

    Task<Result<Home>> Spotify::load_home() {
        const auto now = std::chrono::steady_clock::now();
        if (home_ && now - home_at_ < std::chrono::seconds(60)) {
            co_return *home_;
        }
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        auto result = co_await client_.home(url, get(session_, "service_token"));
        if (!result) {
            co_return std::unexpected(result.error());
        }
        home_ = std::move(*result);
        home_at_ = now;
        co_return *home_;
    }

    Task<Result<std::vector<Card>>> Spotify::daily_playlists() {
        if (!recommendations_) {
            co_return std::vector<Card>{};
        }
        auto home = co_await load_home();
        if (!home) {
            co_return std::unexpected(home.error());
        }
        co_return std::move(home->daily);
    }

    Task<Result<std::vector<Card>>> Spotify::recommended_playlists() {
        if (!recommendations_) {
            co_return std::vector<Card>{};
        }
        auto home = co_await load_home();
        if (!home) {
            co_return std::unexpected(home.error());
        }
        co_return std::move(home->recommended);
    }

    Task<Result<std::pair<Card, std::vector<Card>>>> Spotify::user_playlists(std::string) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        auto result = co_await client_.library_playlists(url, get(session_, "service_token"));
        if (!result) {
            co_return std::unexpected(result.error());
        }
        co_return std::pair{std::move(result->liked), std::move(result->items)};
    }

    Task<Result<std::vector<std::string>>> Spotify::liked_ids(std::string) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        std::vector<std::string> ids;
        for (int offset = 0;;) {
            auto page = co_await client_.liked_tracks(offset, 500, url, get(session_, "service_token"));
            if (!page) {
                co_return std::unexpected(page.error());
            }
            for (const auto &track : page->tracks) {
                ids.push_back(track.id);
            }
            if (page->next_offset < 0 || page->tracks.empty()) {
                break;
            }
            offset = page->next_offset;
        }
        co_return ids;
    }

    Task<Result<void>> Spotify::like(Track track, bool on) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.like(track.id, on, url, get(session_, "service_token"));
    }

    Task<Result<void>> Spotify::follow(std::string artist, bool on) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.follow(artist, on, url, get(session_, "service_token"));
    }

    Task<Result<void>> Spotify::collect(std::string album, bool on) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.collect("album", album, on, url, get(session_, "service_token"));
    }

    Task<Result<void>> Spotify::collect_playlist(std::string id, bool on) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.collect("playlist", id, on, url, get(session_, "service_token"));
    }

    Task<Result<std::vector<Card>>> Spotify::collected_albums() {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.collected_albums(url, get(session_, "service_token"));
    }

    Task<Result<std::vector<Card>>> Spotify::collected_playlists() {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.collected_playlists(url, get(session_, "service_token"));
    }

    Task<Result<std::vector<Card>>> Spotify::followed_artists() {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.followed_artists(url, get(session_, "service_token"));
    }

    Task<Result<Card>> Spotify::create_playlist(std::string name, bool hidden) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.create_playlist(name, hidden, url, get(session_, "service_token"));
    }

    Task<Result<void>> Spotify::rename_playlist(std::string id, std::string name) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.rename_playlist(id, name, url, get(session_, "service_token"));
    }

    Task<Result<void>> Spotify::delete_playlist(std::string id) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.delete_playlist(id, url, get(session_, "service_token"));
    }

    Task<Result<void>> Spotify::edit_playlist(std::string id, std::vector<Track> tracks, bool add) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.edit_playlist(id, tracks, add, url, get(session_, "service_token"));
    }

    Task<Result<void>> Spotify::reorder_playlist(std::string id, std::vector<Track> tracks) {
        const auto &url = get(session_, "service_url");
        if (url.empty()) {
            co_return std::unexpected("Configure the Spotify service in Accounts");
        }
        co_return co_await client_.reorder_playlist(id, tracks, url, get(session_, "service_token"));
    }

} // namespace lyren::spotify
