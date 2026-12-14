#pragma once
#include "media/provider.hpp"
#include "qq/client.hpp"

namespace lyren::qq {

    struct PlaylistPage {
        std::vector<Track> tracks;
        bool more = false;
    };

    // Decode an account playlist page into owned application data.
    Result<PlaylistPage> parse_playlist(const Reply &reply);

    struct FavoritePlaylistsPage {
        std::vector<Card> playlists;
        int total = 0;
        bool more = false;
    };

    Result<std::pair<Card, std::vector<Card>>> parse_user_playlists(const Reply &reply);
    Result<FavoritePlaylistsPage> parse_favorite_playlists(const Reply &reply);
    Result<FavoritePlaylistsPage> parse_profile_playlists(const Reply &reply);
    Result<std::vector<Card>> parse_daily_playlists(const Reply &reply);
    Result<std::string> parse_daily_song_playlist(const Reply &reply);

    struct FavoriteAlbumsPage {
        std::vector<Card> albums;
        int total = 0;
        bool more = false;
    };

    Result<FavoriteAlbumsPage> parse_favorite_albums(const Reply &reply);

    struct FollowedArtistsPage {
        std::vector<Card> artists;
        int total = 0;
        bool more = false;
    };

    Result<FollowedArtistsPage> parse_followed_artists(const Reply &reply, int from = 0);
    Result<Categories> parse_categories(const Reply &reply);
    Result<Batch> parse_square(const Reply &reply, int offset);
    Result<Batch> parse_category_playlists(const Reply &reply, int offset = 0);
    Result<std::vector<Track>> parse_similar(const Reply &reply);
    Result<std::vector<Track>> parse_radio(const Reply &reply);
    Result<std::vector<Track>> parse_radar(const Reply &reply);
    Result<std::vector<Track>> parse_recent_plays(const Reply &reply);
    Result<std::vector<Track>> parse_new_songs(const Reply &reply);
    Result<Batch> parse_new_albums(const Reply &reply, int offset = 0);
    Result<Batch> parse_search(const Reply &reply, SearchKind kind, int limit);
    Result<std::vector<std::string>> parse_suggest(std::string_view body);
    Result<void> parse_playlist_write(const Reply &reply);
    Result<void> parse_playlist_order_write(const Reply &reply);
    Result<CommentPage> parse_comments(const Reply &reply, bool replies = false);
    Result<void> parse_comment_like(const Reply &reply);
    Result<std::string> parse_comment_post(const Reply &reply);
    Result<void> parse_comment_delete(const Reply &reply);

    struct DislikesPage {
        std::vector<Dislike> items;
        std::string cursor;
    };

    Result<DislikesPage> parse_dislikes(const Reply &reply, DislikeKind kind);
    Result<void> parse_dislike_write(const Reply &reply);
    Result<SongCredits> parse_song_credits(const Reply &reply);
    Result<Profile> parse_profile(const Reply &reply, std::string_view uid);
    // from: where the page asked for starts.
    Result<PeoplePage> parse_people(const Reply &reply, int from);

    // QQ Music, after docs/qqmusic-api.md. Albums and artists go by their mids, playlists by their public ids, songs by
    // their numeric ids with the mids alongside (Track::mid, Track::media).
    class Qq : public Provider {
    public:
        Qq(Loop &loop, net::Http &http, std::string base_url = "https://u.y.qq.com/cgi-bin/");

        Client client;

        StringMap<std::string> &session() override {
            return client.session;
        }
        void on_session_changed(std::move_only_function<void()> changed) override {
            client.on_session = std::move(changed);
        }
        Task<Result<void>> initialize() override;

        Task<Result<Batch>> search(std::string query, SearchKind kind, int offset, int limit) override;
        Task<Result<std::vector<std::string>>> search_suggest(std::string query) override;
        Task<Result<Track>> track_detail(std::string id) override;
        Task<Result<SongCredits>> song_credits(Track track) override;
        Task<Result<Stream>> stream(Track track, Quality quality) override;
        Task<Result<std::vector<LyricLine>>> lyrics(Track track) override;
        Task<Result<std::vector<Track>>> tracks(Card card) override;
        Task<Result<PlaylistInfo>> playlist(Card card) override;

        Task<Result<std::vector<Card>>> recommended_playlists() override;
        Task<Result<std::vector<Track>>> daily_songs();
        Task<Result<std::vector<Card>>> daily_playlists();
        Task<Result<std::vector<Card>>> toplists() override;
        Task<Result<std::vector<Track>>> fm(std::string_view mode = {}) override;
        Task<Result<void>> fm_trash(Track track) override;
        Task<Result<std::vector<Track>>> radar();
        Task<Result<std::vector<Track>>> heartbeat(std::string id, std::string pid = {});
        Task<Result<std::vector<Track>>> recent_plays();
        Task<Result<std::vector<Track>>> new_songs(std::string type) override;
        Task<Result<Batch>> new_albums(std::string area, int offset) override;
        Task<Result<Categories>> categories() override;
        Task<Result<Batch>> square(std::string category, int offset, bool newest = false) override;
        Task<Result<std::vector<Track>>> similar(std::string id) override;
        Task<Result<std::vector<Dislike>>> dislikes(DislikeKind kind);
        Task<Result<void>> dislike(Dislike item, bool on);
        Task<Result<AlbumInfo>> album(std::string mid) override;
        Task<Result<ArtistInfo>> artist(std::string mid) override;
        Task<Result<Batch>> artist_songs(std::string mid, int offset, bool newest = false) override;
        Task<Result<Batch>> artist_albums(std::string mid, int offset) override;
        Task<Result<std::vector<std::pair<std::string, std::string>>>> artist_intro(std::string mid) override;
        Task<Result<CommentPage>> comments(Subject subject, std::string id, bool hot, int page, std::string cursor) override;
        Task<Result<CommentPage>> comment_replies(Subject subject, std::string id, std::string root, int page, std::string cursor) override;
        Task<Result<void>> like_comment(Subject subject, std::string resource, std::string id, bool on) override;
        Task<Result<std::string>> post_comment(Subject subject, std::string id, std::string content, std::string reply = {}, std::string root = {}) override;
        Task<Result<void>> delete_comment(Subject subject, std::string resource, std::string id) override;

        Task<Result<std::pair<Card, std::vector<Card>>>> user_playlists(std::string uid) override;
        Task<Result<std::vector<std::string>>> liked_ids(std::string uid) override;
        Task<Result<void>> like(Track track, bool on) override;
        Task<Result<void>> follow(std::string artist, bool on) override;
        Task<Result<void>> collect(std::string album, bool on) override;
        Task<Result<void>> collect_playlist(std::string id, bool on) override;
        Task<Result<std::vector<Card>>> collected_playlists() override;
        Task<Result<std::vector<Card>>> collected_albums() override;
        Task<Result<std::vector<Card>>> followed_artists() override;
        Task<Result<Card>> create_playlist(std::string name, bool hidden) override;
        Task<Result<void>> update_playlist(std::string id, PlaylistUpdate update) override;
        Task<Result<void>> delete_playlist(std::string id) override;
        using Provider::edit_playlist;
        Task<Result<void>> edit_playlist(std::string id, std::vector<Track> tracks, bool add) override;
        Task<Result<void>> reorder_playlist(std::string id, std::vector<Track> tracks) override;

        bool logged_in() const override {
            return client.logged_in();
        }
        Task<Result<QrCode>> qr_start() override;
        Task<Result<QrCode>> qr_start(std::string_view method) override;
        Task<Result<QrStatus>> qr_poll() override;
        Task<Result<Account>> account() override;
        Task<Result<Profile>> profile(std::string uid) override;
        Task<Result<PeoplePage>> people(std::string uid, bool fans, std::string cursor) override;
        Task<Result<void>> follow_user(std::string uid, bool on) override;
        Task<void> logout() override;
        Task<Result<void>> renew(bool force = true);
        void cancel_login() override {
            ++qr_gen_;
            wx_uuid_.clear();
            wx_last_ = 0;
        }

    private:
        Task<Result<Track>> song_detail(std::string mid);
        Task<Result<void>> renew_once();
        struct Renewal {
            uint64_t generation;
            std::optional<Result<void>> result;
            std::vector<std::coroutine_handle<>> waiters;
        };
        Task<void> run_renewal(std::shared_ptr<Renewal> state);
        std::shared_ptr<Renewal> renewal_;
        Task<void> renewal_task_;
        Clock::time_point renew_after_{};
        Loop &loop_;
        net::Http &http_;
        std::string guid_; // names this client in stream requests
        uint64_t qr_gen_ = 0;
        net::CookieJar qr_cookies_;
        std::string js_version_, oauth_state_;
        std::string qr_method_ = "qq", wx_uuid_;
        int wx_last_ = 0;
    };

} // namespace lyren::qq
