#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>

#include "core/json.hpp"
#include "core/loop.hpp"
#include "core/result.hpp"
#include "core/task.hpp"
#include "media/lyrics.hpp"
#include "media/types.hpp"
#include "net/http.hpp"

namespace lyren::spotify {

    struct Health {
        bool logged_in = false;
        std::string name;
        std::string avatar;
    };

    struct ServiceCapabilities {
        std::array<bool, 5> search{true, false, false, false, false};
        bool library = false, likes = false, artist_intro = false;
        bool collect_albums = false, collect_playlists = false, follow_artists = false;
        bool playlist_edit = false, playlist_order = false, private_playlists = false;
        bool recommendations = false;
        bool lyrics = false;
    };

    struct Home {
        std::vector<Card> daily, recommended;
    };

    struct Resolved {
        Track track;
        Stream stream;
    };

    struct ArtistResult {
        ArtistInfo artist;
    };

    struct LibraryResult {
        Card liked;
        std::vector<Card> items;
    };

    // Minimal client for the local Spotify service. Lyren never talks to Spotify directly; this service
    // only returns track metadata and an audio URL/key pair that the player decrypts itself.
    class Client {
    public:
        Client(Loop &loop, net::Http &http);

        Task<Result<Health>> health(std::string_view service_url, std::string_view service_token);
        Task<Result<ServiceCapabilities>> capabilities(std::string_view service_url, std::string_view service_token);
        Task<Result<Home>> home(std::string_view service_url, std::string_view service_token);
        Task<Result<void>> logout(std::string_view service_url, std::string_view service_token);
        Task<Result<Batch>> search(std::string_view query, SearchKind kind, int offset, int limit, std::string_view service_url, std::string_view service_token);
        Task<Result<Track>> track(std::string_view id, std::string_view service_url, std::string_view service_token);
        Task<Result<std::vector<LyricLine>>> lyrics(std::string_view id, std::string_view service_url, std::string_view service_token);
        Task<Result<AlbumInfo>> album(std::string_view id, std::string_view service_url, std::string_view service_token);
        Task<Result<ArtistInfo>> artist(std::string_view id, std::string_view service_url, std::string_view service_token);
        Task<Result<Batch>> artist_songs(std::string_view id, int offset, int limit, std::string_view service_url, std::string_view service_token);
        Task<Result<Batch>> artist_albums(std::string_view id, int offset, int limit, std::string_view service_url, std::string_view service_token);
        Task<Result<std::vector<std::pair<std::string, std::string>>>> artist_intro(std::string_view id, std::string_view service_url, std::string_view service_token);
        Task<Result<PlaylistInfo>> playlist(std::string_view id, int offset, int limit, std::string_view service_url, std::string_view service_token);
        Task<Result<LibraryResult>> library_playlists(std::string_view service_url, std::string_view service_token);
        Task<Result<Batch>> liked_tracks(int offset, int limit, std::string_view service_url, std::string_view service_token);
        Task<Result<std::vector<Card>>> collected_albums(std::string_view service_url, std::string_view service_token);
        Task<Result<std::vector<Card>>> collected_playlists(std::string_view service_url, std::string_view service_token);
        Task<Result<std::vector<Card>>> followed_artists(std::string_view service_url, std::string_view service_token);
        Task<Result<void>> like(std::string_view track_id, bool on, std::string_view service_url, std::string_view service_token);
        Task<Result<void>> follow(std::string_view artist_id, bool on, std::string_view service_url, std::string_view service_token);
        Task<Result<void>> collect(std::string_view kind, std::string_view id, bool on, std::string_view service_url, std::string_view service_token);
        Task<Result<Card>> create_playlist(std::string_view name, bool private_playlist, std::string_view service_url, std::string_view service_token);
        Task<Result<void>> rename_playlist(std::string_view id, std::string_view name, std::string_view service_url, std::string_view service_token);
        Task<Result<void>> delete_playlist(std::string_view id, std::string_view service_url, std::string_view service_token);
        Task<Result<void>> edit_playlist(std::string_view id, const std::vector<Track> &tracks, bool add, std::string_view service_url, std::string_view service_token);
        Task<Result<void>> reorder_playlist(std::string_view id, const std::vector<Track> &tracks, std::string_view service_url, std::string_view service_token);
        Task<Result<Resolved>> resolve(std::string_view track_uri, std::optional<int> bitrate, std::string_view service_url, std::string_view service_token);

    private:
        Task<Result<json::Value>> get_json(std::string_view path, std::string_view service_url, std::string_view service_token);
        Task<Result<json::Value>> write(std::string_view method, std::string_view path, std::string_view body, std::string_view service_url, std::string_view service_token);
        Task<Result<void>> post(std::string_view path, std::string_view body, std::string_view service_url, std::string_view service_token);
        Task<Result<std::vector<Card>>> get_cards(std::string_view path, std::string_view service_url, std::string_view service_token);

        Loop &loop_;
        net::Http &http_;
    };

} // namespace lyren::spotify
