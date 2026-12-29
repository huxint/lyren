#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/string_map.hpp"
#include "media/quality.hpp"
#include "media/types.hpp"

struct sqlite3;

namespace lyren {

    // Incremental SQLite persistence (WAL mode) under ~/.local/state/lyren/lyren.db.
    // Backs key-value metadata, search history, cross-platform listening statistics, and offline cache pins.
    class Store {
    public:
        struct SearchEntry {
            std::string query;
            int count = 0;
            int64_t last_used = 0;
        };

        enum class StatsRange : uint8_t {
            week,
            month,
            all
        };

        struct TrackStat {
            Track track;
            int plays = 0;
            int64_t seconds = 0;
        };

        struct ArtistStat {
            std::string name;
            std::string artist_id;
            std::string instance;
            std::string cover;
            Source source = Source::netease;
            int plays = 0;
            int64_t seconds = 0;
            int tracks = 0;
        };

        struct SourceStat {
            std::string source_id;
            int plays = 0;
            int64_t seconds = 0;
        };

        struct ListeningStats {
            int64_t total_seconds = 0;
            int total_plays = 0;
            int unique_tracks = 0;
            int unique_artists = 0;
            int active_days = 0;
            std::array<int64_t, 24> by_hour{};
            std::array<int, 24> plays_by_hour{};
            std::vector<TrackStat> top_tracks;
            std::vector<ArtistStat> top_artists;
            std::vector<SourceStat> by_source;
        };

        struct PinnedTrack {
            Track track;
            std::string cache_key;
            std::string cache_hash;
            bool manual = false;
            int64_t pinned_at = 0;
        };

        struct PinnedList {
            std::string source_id;
            std::string list_id;
            std::string title;
            CardKind kind = CardKind::playlist;
            int64_t pinned_at = 0;
        };

        struct LocalPlaylist {
            std::string id;
            std::string name;
            std::string cover;
            int track_count = 0;
            int64_t created_at = 0;
            int64_t updated_at = 0;
        };

        struct RemovedTrack {
            int64_t position;
            Track track;
        };

        struct FileStamp {
            int64_t mtime, size; // file-clock nanoseconds and bytes
            bool operator==(const FileStamp &) const = default;
        };

        struct LocalMeta {
            std::string album_artist;
            std::string date; // normalized "YYYY" or "YYYY-MM-DD"
            uint16_t disc = 0;
            uint16_t track_no = 0;
            bool compilation = false;
        };

        struct LocalTrackCache {
            Track track;
            FileStamp stamp;
            LocalMeta meta;
        };

        struct LyricPref {
            int offset_ms = 0;
            std::string cand_source_id;
            std::string cand_track_id;
        };

        // Pass ":memory:" for an ephemeral in-memory database (unit and view tests).
        explicit Store(std::filesystem::path path);
        ~Store();
        Store(const Store &) = delete;
        Store &operator=(const Store &) = delete;

        bool open() const {
            return db_ != nullptr;
        }
        uint64_t stats_serial() const {
            return stats_serial_;
        }
        uint64_t search_serial() const {
            return search_serial_;
        }
        // Changes to the displayed pins, independent of download progress.
        uint64_t pins_serial() const {
            return pins_serial_;
        }
        uint64_t playlists_serial() const {
            return playlists_serial_;
        }

        // Search history.
        void record_search(std::string_view query, int64_t now = 0);
        std::vector<SearchEntry> search_history(std::string_view prefix = {}, int limit = 10) const;
        void remove_search(std::string_view query);
        void clear_search_history();

        // Cross-platform local listening statistics.
        void record_listen(const Track &track, int seconds, bool ended, int64_t played_at = 0);
        ListeningStats listening_stats(StatsRange range, int64_t now = 0) const;

        // Offline cache pinning (tracks and playlists/albums).
        void set_track_pin(const Track &track, bool pinned, int64_t now = 0);
        void set_track_pins(std::span<const Track> tracks, bool pinned, int64_t now = 0);
        void set_list_pin(const Card &list, std::span<const Track> tracks, bool pinned, int64_t now = 0);
        void update_pinned_cache(const Track &track, std::string_view cache_key, std::string_view cache_hash);
        std::vector<PinnedTrack> pinned_tracks() const;
        std::vector<PinnedList> pinned_lists() const;

        // Cross-platform local mixed playlists.
        std::string create_local_playlist(std::string_view name, std::span<const Track> initial = {}, int64_t now = 0);
        bool rename_local_playlist(std::string_view id, std::string_view name, int64_t now = 0);
        bool delete_local_playlist(std::string_view id);
        std::vector<LocalPlaylist> local_playlists() const;
        std::vector<Track> local_playlist_tracks(std::string_view id) const;
        int add_local_playlist_tracks(std::string_view id, std::span<const Track> tracks, int64_t now = 0);
        std::vector<RemovedTrack> remove_local_playlist_tracks(std::string_view id, std::span<const Track> tracks, int64_t now = 0);
        bool restore_local_playlist_tracks(std::string_view id, std::span<const RemovedTrack> removed, int64_t now = 0);
        bool move_local_playlist_track(std::string_view id, int from, int to, int64_t now = 0);

        // Incremental metadata cache for local audio files.
        size_t local_track_count() const;
        void load_local_tracks(std::function_ref<void(Track, FileStamp, LocalMeta)> add) const;
        bool update_local_tracks(std::span<const LocalTrackCache> changed, std::span<const std::string> removed);
        void clear_local_tracks();

        // Per-track lyric timing offset (ms) and alternate lyric candidate binding.
        LyricPref lyric_pref(const Track &track) const;
        void set_lyric_offset(const Track &track, int offset_ms);
        void set_lyric_candidate(const Track &track, std::string_view cand_source_id, std::string_view cand_track_id);

        // Per-track audio quality preference; absent means highest available.
        std::optional<Quality> track_quality(const Track &track) const;
        void set_track_quality(const Track &track, std::optional<Quality> quality);

        // Per-track playback speed preference; absent means normal (1.0x).
        std::optional<float> track_speed(const Track &track) const;
        void set_track_speed(const Track &track, float speed);

    private:
        void migrate();
        bool exec(const char *sql) const;

        sqlite3 *db_ = nullptr;
        int64_t last_search_ts_ = 0;
        mutable std::optional<std::vector<SearchEntry>> search_cache_;
        uint64_t stats_serial_ = 1;
        uint64_t search_serial_ = 1;
        uint64_t pins_serial_ = 1;
        uint64_t playlists_serial_ = 1;
        uint64_t next_playlist_seq_ = 1;
    };

} // namespace lyren
