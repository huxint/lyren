#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/json.hpp"
#include "media/provider.hpp"
#include "net/fetch.hpp"

namespace lyren::subsonic {

    // Normalizes a Subsonic server base URL (strips trailing slashes and optional /rest suffix).
    // Returns empty when the URL does not start with http:// or https://.
    std::string normalize_base_url(std::string_view raw);
    // Parses a logical "subsonic://<instance>/<cover_id>" URI into (instance, cover_id).
    std::optional<std::pair<std::string_view, std::string_view>> parse_cover_uri(std::string_view uri);

    // OpenSubsonic / Subsonic 1.16.1 REST API provider.
    // Supports multiple concurrent server instances via ProviderRegistry (Source::subsonic + instance slug).
    class Subsonic : public Provider {
    public:
        Subsonic(Loop &loop, net::Http &http, std::string instance);

        StringMap<std::string> session_data;
        std::move_only_function<void()> on_session;

        const std::string &instance() const {
            return instance_;
        }
        // Expands a coverArt ID into an authenticated getCoverArt URL for the current session (never persisted).
        std::string resolve_cover_url(std::string_view cover_id, int px) const;

        StringMap<std::string> &session() override {
            return session_data;
        }
        void on_session_changed(std::move_only_function<void()> changed) override {
            on_session = std::move(changed);
        }
        Task<Result<void>> initialize() override;
        bool logged_in() const override;
        Task<Result<void>> import_session(std::string json) override;
        Task<SessionCheck> check_session(std::string json) override;
        Task<Result<Account>> account() override;
        Task<void> logout() override;

        Task<Result<Batch>> search(std::string query, SearchKind kind, int offset, int limit) override;
        Task<Result<Track>> track_detail(std::string id) override;
        Task<Result<SongCredits>> song_credits(Track track) override;
        Task<Result<Stream>> stream(Track track, Quality quality) override;
        Task<Result<std::vector<LyricLine>>> lyrics(Track track) override;
        Task<Result<std::vector<Track>>> tracks(Card card) override;
        Task<Result<PlaylistInfo>> playlist(Card card) override;

        Task<Result<std::vector<Card>>> recommended_playlists() override;
        Task<Result<std::vector<Track>>> fm(std::string_view mode = {}) override;
        Task<Result<Batch>> new_albums(std::string area, int offset) override;
        Task<Result<Categories>> categories() override;
        Task<Result<Batch>> square(std::string category, int offset, bool newest = false) override;
        Task<Result<std::vector<Track>>> similar(std::string id) override;

        Task<Result<AlbumInfo>> album(std::string id) override;
        Task<Result<ArtistInfo>> artist(std::string id) override;
        Task<Result<Batch>> artist_songs(std::string id, int offset, bool newest = false) override;
        Task<Result<Batch>> artist_albums(std::string id, int offset) override;
        Task<Result<std::vector<std::pair<std::string, std::string>>>> artist_intro(std::string id) override;

        Task<Result<std::pair<Card, std::vector<Card>>>> user_playlists(std::string uid) override;
        Task<Result<std::vector<std::string>>> liked_ids(std::string uid) override;
        Task<Result<void>> like(Track track, bool on) override;
        Task<Result<void>> follow(std::string artist, bool on) override;
        Task<Result<void>> collect(std::string album, bool on) override;
        Task<Result<std::vector<Card>>> collected_albums() override;
        Task<Result<std::vector<Card>>> followed_artists() override;

        Task<Result<Card>> create_playlist(std::string name, bool hidden) override;
        Task<Result<void>> update_playlist(std::string id, PlaylistUpdate update) override;
        Task<Result<void>> delete_playlist(std::string id) override;
        using Provider::edit_playlist;
        Task<Result<void>> edit_playlist(std::string id, std::vector<Track> tracks, bool add) override;
        Task<Result<void>> reorder_playlist(std::string id, std::vector<Track> tracks) override;

    private:
        using Query = std::vector<std::pair<std::string, std::string>>;

        struct Creds {
            std::string url, username, password, api_key;
            bool legacy_auth = false;
        };

        Creds current_creds() const;
        static Result<Creds> parse_creds(std::string_view json_text);
        static std::string build_query(const Creds &creds, const Query &extra, std::string_view fixed_salt = {});
        static std::string build_url(const Creds &creds, std::string_view endpoint, const Query &extra, std::string_view fixed_salt = {});
        std::string cover_url_for(std::string_view cover_id) const;
        Task<Result<json::Value>> call(std::string_view endpoint, Query params = {}, net::Retry retry = net::Retry::network);
        Task<Result<json::Value>> call_with(const Creds &creds, std::string_view endpoint, Query params = {}, net::Retry retry = net::Retry::network);
        Task<void> scrobble(std::string id, bool submission);

        Track parse_song(const json::Value &row) const;
        Card parse_album_card(const json::Value &row) const;
        Card parse_artist_card(const json::Value &row) const;
        Card parse_playlist_card(const json::Value &row) const;
        Card starred_card(int count = 0, std::string cover = {}) const;

        Loop &loop_;
        net::Http &http_;
        std::string instance_;
        std::string server_type_;
        uint64_t session_gen_ = 0;
        StringHashMap<std::string> artist_names_; // cached for getTopSongs(artist=name)
    };

} // namespace lyren::subsonic
