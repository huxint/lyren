#pragma once
#include "media/provider.hpp"
#include "ncm/client.hpp"

namespace lyren::ncm {

    struct PlaylistPage {
        Card liked;
        std::vector<Card> playlists;
        bool more = false;
    };

    Result<PlaylistPage> parse_user_playlists(const Reply &reply, std::string_view uid, bool own = true);
    Result<std::vector<Track>> parse_new_songs(const Reply &reply);
    Result<Batch> parse_new_albums(const Reply &reply, int offset = 0);
    Result<CommentPage> parse_comments(const Reply &reply, bool replies = false);
    Result<std::string> parse_comment_post(const Reply &reply);
    Result<Profile> parse_profile(const Reply &reply);
    // offset: where the page asked for starts.
    Result<PeoplePage> parse_people(const Reply &reply, bool fans, int offset);
    Result<PostPage> parse_posts(const Reply &reply);
    Result<Ranking> parse_ranking(const Reply &reply, bool all_time);

    // NetEase Cloud Music API adapter.
    class Netease : public Provider {
    public:
        Netease(Loop &loop, net::Http &http, std::string base_url = {});

        Client client;

        StringMap<std::string> &session() override {
            return client.cookies;
        }
        void on_session_changed(std::move_only_function<void()> changed) override {
            client.on_cookies = std::move(changed);
        }
        Task<Result<void>> initialize() override;
        void cancel_login() override {
            qr_key_.clear();
        }

        Task<Result<Batch>> search(std::string query, SearchKind kind, int offset, int limit) override;
        Task<Result<std::vector<std::string>>> search_suggest(std::string query) override;
        Task<Result<Track>> track_detail(std::string id) override;
        Task<Result<SongCredits>> song_credits(Track track) override;
        Task<Result<Stream>> stream(Track track, Quality quality) override;
        Task<Result<std::vector<LyricLine>>> lyrics(Track track) override;
        Task<Result<std::vector<Track>>> tracks(Card card) override;
        Task<Result<PlaylistInfo>> playlist(Card card) override;

        bool logged_in() const override {
            return client.logged_in();
        }
        Task<Result<QrCode>> qr_start() override;
        Task<Result<QrStatus>> qr_poll() override;
        Task<Result<Account>> account() override;
        Task<void> logout() override;

        Task<Result<std::vector<Card>>> recommended_playlists() override;
        Task<Result<std::vector<Card>>> toplists() override;
        Task<Result<std::vector<Track>>> new_songs(std::string area) override;
        Task<Result<Batch>> new_albums(std::string area, int offset) override;
        Task<Result<std::vector<Track>>> daily();
        Task<Result<std::vector<Card>>> daily_playlists();
        // Takes a song out of the daily recommendations; the server may name one to take its place.
        Task<Result<std::optional<Track>>> dislike_daily(std::string id);
        // Heartbeat mode: songs to follow seed, from the liked playlist and others like them.
        Task<Result<std::vector<Track>>> heartbeat(std::string seed, std::string playlist);
        Task<Result<std::vector<Track>>> similar(std::string id) override;
        Task<Result<std::vector<Track>>> radar();
        // The account's recent plays on every device.
        Task<Result<std::vector<Track>>> recent_plays();
        Task<Result<std::vector<Track>>> fm(std::string_view mode = {}) override;
        Task<Result<void>> fm_trash(Track track) override;
        Task<Result<CloudPage>> cloud();
        Task<Result<void>> remove_cloud(std::span<const Track> tracks);
        Task<Result<std::vector<Dislike>>> dislikes(DislikeKind kind);
        Task<Result<void>> set_dislike(Dislike item, bool on);
        // The "liked songs" playlist, then the created and collected ones.
        Task<Result<std::pair<Card, std::vector<Card>>>> user_playlists(std::string uid) override;
        Task<Result<std::vector<std::string>>> liked_ids(std::string uid) override;
        Task<Result<void>> like(Track track, bool on) override;

        Task<Result<Categories>> categories() override;
        Task<Result<Batch>> square(std::string category, int offset, bool newest = false) override;

        Task<Result<ArtistInfo>> artist(std::string id) override;
        Task<Result<Batch>> artist_songs(std::string id, int offset, bool newest = false) override;
        Task<Result<Batch>> artist_albums(std::string id, int offset) override;
        Task<Result<std::vector<std::pair<std::string, std::string>>>> artist_intro(std::string id) override;
        Task<Result<AlbumInfo>> album(std::string id) override;
        Task<Result<void>> follow(std::string artist, bool on) override;
        Task<Result<void>> collect(std::string album, bool on) override;
        Task<Result<std::vector<Card>>> collected_albums() override;
        Task<Result<std::vector<Card>>> followed_artists() override;

        Task<Result<Card>> create_playlist(std::string name, bool hidden) override;
        Task<Result<void>> update_playlist(std::string id, PlaylistUpdate update) override;
        Task<Result<void>> delete_playlist(std::string id) override;
        using Provider::edit_playlist;
        Task<Result<void>> edit_playlist(std::string id, std::vector<Track> tracks, bool add) override;
        Task<Result<std::vector<Card>>> collected_playlists() override;
        Task<Result<void>> collect_playlist(std::string id, bool on) override;
        Task<Result<void>> reorder_playlist(std::string id, std::vector<Track> tracks) override;

        Task<Result<CommentPage>> comments(Subject subject, std::string id, bool hot, int page, std::string cursor) override;
        Task<Result<CommentPage>> comment_replies(Subject subject, std::string id, std::string root, int page, std::string cursor) override;
        Task<Result<void>> like_comment(Subject subject, std::string id, std::string comment, bool on) override;
        Task<Result<std::string>> post_comment(Subject subject, std::string id, std::string content, std::string reply = {}, std::string root = {}) override;
        Task<Result<void>> delete_comment(Subject subject, std::string id, std::string comment) override;

        Task<Result<Profile>> profile(std::string uid) override;
        Task<Result<PeoplePage>> people(std::string uid, bool fans, std::string cursor) override;
        Task<Result<void>> follow_user(std::string uid, bool on) override;
        Task<Result<PostPage>> posts(std::string uid, std::string cursor) override;
        Task<Result<PostPage>> feed(std::string cursor) override;
        Task<Result<void>> like_post(Post post, bool on) override;
        Task<Result<void>> delete_post(std::string id) override;
        Task<Result<void>> share(std::string text, std::optional<Track> track) override;
        Task<Result<void>> forward(Post post, std::string text) override;
        Task<Result<Ranking>> ranking(std::string uid, bool all_time) override;

        // Listening reports: start puts the song in the account's recent plays, play counts it in the listening ranking.
        Task<void> report_start(std::string id, std::string source);
        Task<void> report_play(std::string id, std::string source, int seconds);

    private:
        std::string qr_key_;
        std::string uid_;
    };

} // namespace lyren::ncm
