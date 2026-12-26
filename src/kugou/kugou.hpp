#pragma once
#include "kugou/client.hpp"
#include "media/provider.hpp"

namespace lyren::kugou {

    Result<Batch> parse_search(std::string_view body, SearchKind kind, int offset, int limit);
    Result<Stream> parse_stream(std::string_view body, bool preview, std::string_view quality);
    Result<std::vector<LyricLine>> parse_lyric_download(std::string_view body);
    Result<std::vector<LyricLine>> parse_krc(std::string_view bytes);
    Result<std::vector<Track>> parse_metadata(std::string_view body, std::span<const std::string> hashes, bool allow_missing = false);

    // Tracks use the standard file hash as id, with audio_id and album_audio_id in mid and media.
    // Account listid, public specialid, and rankid live in separate card ID namespaces.
    class Kugou : public Provider {
    public:
        Kugou(Loop &loop, net::Http &http, std::string base_url = {});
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
        Task<Result<Account>> account() override;
        Task<void> logout() override;
        void cancel_login() override;
        Task<Result<QrCode>> qr_start() override;
        Task<Result<QrCode>> qr_start(std::string_view method) override;
        Task<Result<QrStatus>> qr_poll() override;

        Task<Result<Batch>> search(std::string query, SearchKind kind, int offset, int limit) override;
        Task<Result<std::vector<std::string>>> search_suggest(std::string query) override;
        Task<Result<Track>> track_detail(std::string id) override;
        Task<Result<SongCredits>> song_credits(Track track) override;
        Task<Result<Stream>> stream(Track track, Quality quality) override;
        Task<Result<std::vector<LyricLine>>> lyrics(Track track) override;
        Task<Result<std::vector<Track>>> tracks(Card card) override;
        Task<Result<PlaylistInfo>> playlist(Card card) override;
        Task<Result<std::vector<Card>>> recommended_playlists() override;
        Task<Result<std::vector<Card>>> toplists() override;
        Task<Result<std::vector<Track>>> new_songs(std::string area) override;
        Task<Result<Batch>> new_albums(std::string area, int offset) override;
        Task<Result<Categories>> categories() override;
        Task<Result<Batch>> square(std::string category, int offset, bool newest = false) override;
        Task<Result<AlbumInfo>> album(std::string id) override;
        Task<Result<ArtistInfo>> artist(std::string id) override;
        Task<Result<Batch>> artist_songs(std::string id, int offset, bool newest = false) override;
        Task<Result<Batch>> artist_albums(std::string id, int offset) override;
        Task<Result<std::vector<std::pair<std::string, std::string>>>> artist_intro(std::string id) override;
        Task<Result<CommentPage>> comments(Subject subject, std::string id, bool hot, int page, std::string cursor) override;
        Task<Result<CommentPage>> comment_replies(Subject subject, std::string id, std::string root, int page, std::string cursor) override;
        Task<Result<void>> like_comment(Subject subject, std::string id, std::string comment, bool on) override;
        Task<Result<std::string>> post_comment(Subject subject, std::string id, std::string content, std::string reply = {}, std::string root = {}) override;
        Task<Result<void>> delete_comment(Subject subject, std::string id, std::string comment) override;
        Task<Result<std::vector<Track>>> similar(std::string id) override;
        Task<Result<std::vector<Track>>> fm(std::string_view mode = {}) override;
        Task<Result<void>> fm_trash(Track track) override;
        Task<Result<std::pair<Card, std::vector<Card>>>> user_playlists(std::string uid) override;
        Task<Result<std::vector<std::string>>> liked_ids(std::string uid) override;
        Task<Result<void>> like(Track track, bool on) override;
        Task<Result<void>> follow(std::string artist, bool on) override;
        Task<Result<void>> collect(std::string album, bool on) override;
        Task<Result<std::vector<Card>>> followed_artists() override;
        Task<Result<std::vector<Card>>> collected_playlists() override;
        Task<Result<std::vector<Card>>> collected_albums() override;
        Task<Result<void>> collect_playlist(std::string id, bool on) override;
        Task<Result<void>> reorder_playlist(std::string id, std::vector<Track> tracks) override;
        Task<Result<Card>> create_playlist(std::string name, bool hidden) override;
        Task<Result<void>> update_playlist(std::string id, PlaylistUpdate update) override;
        Task<Result<void>> delete_playlist(std::string id) override;
        using Provider::edit_playlist;
        Task<Result<void>> edit_playlist(std::string id, std::vector<Track> tracks, bool add) override;
        Task<Result<Profile>> profile(std::string uid) override;
        Task<Result<Ranking>> ranking(std::string uid, bool all_time) override;
        Task<Result<std::vector<Track>>> daily_songs();
        Task<Result<std::vector<Track>>> radar();
        Task<Result<std::vector<Track>>> heartbeat(std::string id, std::string pid = {});
        Task<Result<std::vector<Track>>> recent_plays();
        Task<Result<CloudPage>> cloud();
        Task<Result<void>> remove_cloud(std::span<const Track> tracks);
        Task<void> report_play(std::string id, std::string source, int seconds);
        Task<Result<std::vector<Dislike>>> dislikes(DislikeKind kind);
        Task<Result<void>> set_dislike(Dislike item, bool on);

    private:
        Task<Result<Track>> song_detail(std::string hash, uint64_t album_id = 0);
        struct TrackOverlay {
            std::string media, artist, artist_id;
            std::vector<ArtistRef> artists;
        };
        struct PlaylistEntry {
            std::string hash;
            uint64_t fileid = 0;
            std::optional<int64_t> sort;
            size_t index = 0;
            TrackOverlay overlay;
        };
        struct PlaylistSnapshot {
            int list_ver = 0;
            std::vector<PlaylistEntry> entries;
        };
        struct CommentTarget {
            std::string code, childrenid, mixsongid, schash;
        };
        Task<Result<std::string>> resolve_liked_list_id();
        Task<Result<std::string>> resolve_album_id(std::string_view id);
        Task<Result<std::string>> resolve_playlist_gid(std::string_view id);
        Task<Result<CommentTarget>> resolve_comment_target(Subject subject, std::string_view id, bool need_song_ids);
        Task<Result<std::string>> resolve_song_mixsongid(std::string hash);
        Task<Result<PlaylistSnapshot>> account_playlist_snapshot(std::string_view listid, bool with_overlays = false);
        Task<Result<std::vector<PlaylistEntry>>> account_playlist_entries(std::string_view listid);
        Task<Result<std::vector<Track>>> collection_tracks(std::string_view gid);
        Task<Result<std::vector<Track>>> metadata(std::span<const std::string> hashes, uint64_t album_id = 0, bool allow_missing = false);
        Task<Result<std::vector<Track>>> resolve_tracks(std::span<const std::string> hashes);
        Task<Result<Batch>> song_page(std::string url, Params query, int offset, int limit, std::string album_id = {});
        StringHashMap<std::string> playlist_gids_;
        StringHashMap<std::string> collected_gids_;
        StringHashMap<std::string> mixsong_ids_;
        std::string liked_list_id_;
        uint64_t liked_session_gen_ = 0;
        std::string square_category_;
        int square_page_size_ = 0, square_total_ = 0;
        Edition qr_edition_ = Edition::standard;
        std::string qr_key_;
        Clock::time_point qr_expires_{};
        uint64_t qr_gen_ = 0;
    };

} // namespace lyren::kugou
