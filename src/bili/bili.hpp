#pragma once
#include "bili/client.hpp"
#include "media/provider.hpp"

namespace lyren::bili {

    struct TrackRef {
        std::string bvid, cid, aid;
        int page = 0;
    };

    std::optional<TrackRef> split_id(std::string_view id);
    Result<Batch> parse_video_search(const json::Value &body, int offset, int limit);
    Result<Batch> parse_uploader_search(const json::Value &body, int offset, int limit);
    Result<std::vector<Track>> pages_from_view(const json::Value &body);
    Result<Stream> select_audio(const json::Value &body, Quality quality);
    Result<CommentPage> parse_replies(const json::Value &body, std::string_view self);

    class Bilibili : public Provider {
    public:
        Bilibili(Loop &loop, net::Http &http, std::string api = "https://api.bilibili.com", std::string passport = "https://passport.bilibili.com",
                 std::string search = "https://s.search.bilibili.com");

        Client client;

        StringMap<std::string> &session() override {
            return client.session;
        }
        void on_session_changed(std::move_only_function<void()> changed) override {
            client.on_session = std::move(changed);
        }
        Task<Result<void>> initialize() override;
        bool logged_in() const override {
            return client.logged_in();
        }
        void cancel_login() override {
            ++qr_gen_;
            qr_key_.clear();
        }
        Task<Result<QrCode>> qr_start() override;
        Task<Result<QrStatus>> qr_poll() override;
        Task<Result<Account>> account() override;
        Task<void> logout() override;

        Task<Result<Batch>> search(std::string query, SearchKind kind, int offset, int limit) override;
        Task<Result<std::vector<std::string>>> search_suggest(std::string query) override;
        Task<Result<Track>> track_detail(std::string id) override;
        Task<Result<Stream>> stream(Track track, Quality quality) override;
        Task<Result<std::vector<LyricLine>>> lyrics(Track) override;
        Task<Result<std::vector<Track>>> tracks(Card card) override;
        Task<Result<PlaylistInfo>> playlist(Card card) override;
        Task<Result<std::vector<Card>>> recommended_playlists() override;
        Task<Result<std::vector<Card>>> toplists() override;
        Task<Result<AlbumInfo>> album(std::string id) override;
        Task<Result<ArtistInfo>> artist(std::string id) override;
        Task<Result<Batch>> artist_songs(std::string id, int offset, bool newest = false) override;
        Task<Result<Batch>> artist_albums(std::string id, int offset) override;
        Task<Result<std::vector<std::pair<std::string, std::string>>>> artist_intro(std::string id) override;

        Task<Result<CommentPage>> comments(Subject subject, std::string id, bool hot, int page, std::string cursor) override;
        Task<Result<CommentPage>> comment_replies(Subject subject, std::string id, std::string root, int page, std::string cursor) override;
        Task<Result<void>> like_comment(Subject subject, std::string id, std::string comment, bool on) override;
        Task<Result<std::string>> post_comment(Subject subject, std::string id, std::string content, std::string reply = {}, std::string root = {}) override;

    private:
        Task<Result<json::Value>> view(const TrackRef &id);
        Task<Result<std::string>> aid_of(std::string id);
        Task<Result<std::vector<Track>>> season_tracks(std::string mid, std::string season);
        std::string qr_key_;
        uint64_t qr_gen_ = 0;
        StringMap<std::string> aids_;
    };

} // namespace lyren::bili
