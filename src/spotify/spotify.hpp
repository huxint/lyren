#pragma once

#include <chrono>

#include "core/string_map.hpp"
#include "media/provider.hpp"
#include "spotify/client.hpp"

namespace lyren::spotify {

    // Spotify is accountless from Lyren's point of view: the local service owns the Spotify session.
    // Phase 1 exposes direct track links and playback; search and library pages are added later.
    class Spotify final : public Provider {
    public:
        Spotify(Loop &loop, net::Http &http);

        StringMap<std::string> &session() override {
            return session_;
        }
        void on_session_changed(std::move_only_function<void()> changed) override {
            on_session_ = std::move(changed);
        }
        Task<Result<void>> initialize() override;
        Task<Result<void>> import_session(std::string json) override;
        Task<SessionCheck> check_session(std::string json) override;
        bool logged_in() const override {
            return logged_in_;
        }
        bool available() const override {
            return !checked_ || logged_in_;
        }
        bool service_online() const override {
            return service_ok_;
        }
        bool automatic() const override {
            return false;
        }
        Task<Result<Account>> account() override;
        Task<void> logout() override;

        Task<Result<Batch>> search(std::string query, SearchKind kind, int offset, int limit) override;
        Task<Result<Stream>> stream(Track track, Quality quality) override;
        Task<Result<std::vector<LyricLine>>> lyrics(Track track) override;
        Task<Result<std::vector<Track>>> tracks(Card card) override;
        Task<Result<Track>> track_detail(std::string id) override;
        Task<Result<AlbumInfo>> album(std::string id) override;
        Task<Result<ArtistInfo>> artist(std::string id) override;
        Task<Result<Batch>> artist_songs(std::string id, int offset) override;
        Task<Result<Batch>> artist_albums(std::string id, int offset) override;
        Task<Result<std::vector<std::pair<std::string, std::string>>>> artist_intro(std::string id) override;
        Task<Result<PlaylistInfo>> playlist(Card card) override;
        Task<Result<std::vector<Card>>> recommended_playlists() override;
        Task<Result<std::pair<Card, std::vector<Card>>>> user_playlists(std::string uid) override;
        Task<Result<std::vector<std::string>>> liked_ids(std::string uid) override;
        Task<Result<void>> like(Track track, bool on) override;
        Task<Result<void>> follow(std::string artist, bool on) override;
        Task<Result<void>> collect(std::string album, bool on) override;
        Task<Result<void>> collect_playlist(std::string id, bool on) override;
        Task<Result<std::vector<Card>>> collected_albums() override;
        Task<Result<std::vector<Card>>> collected_playlists() override;
        Task<Result<std::vector<Card>>> followed_artists() override;
        Task<Result<Card>> create_playlist(std::string name, bool hidden) override;
        Task<Result<void>> rename_playlist(std::string id, std::string name) override;
        Task<Result<void>> delete_playlist(std::string id) override;
        Task<Result<void>> edit_playlist(std::string id, std::vector<Track> tracks, bool add) override;
        Task<Result<void>> reorder_playlist(std::string id, std::vector<Track> tracks) override;

    private:
        void apply_capabilities(const ServiceCapabilities &caps);
        void reset_capabilities();
        void hide_capabilities();
        Task<Result<std::vector<Card>>> daily_playlists();
        Task<Result<Home>> load_home();

        Client client_;
        StringMap<std::string> session_;
        std::move_only_function<void()> on_session_;
        bool logged_in_ = false;
        bool checked_ = false;
        bool service_ok_ = false;
        bool recommendations_ = false;
        bool lyrics_ = false;
        std::optional<Home> home_;
        std::chrono::steady_clock::time_point home_at_{};
        std::string account_name_, account_avatar_;
    };

} // namespace lyren::spotify
