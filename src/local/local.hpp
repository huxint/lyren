#pragma once
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "app/store.hpp"
#include "core/loop.hpp"
#include "core/result.hpp"
#include "core/string_map.hpp"
#include "core/task.hpp"
#include "media/lyrics.hpp"
#include "media/types.hpp"

namespace lyren::local {

    struct ReplayGain {
        float gain = 0; // dB
        float peak = 0; // linear sample peak (> 0 when present)
        bool valid = false;
    };

    // True when path has an audio file extension supported by Lyren's decoders.
    bool is_supported_audio_file(const std::filesystem::path &path);

    // Reads metadata, duration, and embedded/sidecar cover art from a local audio file using TagLib.
    std::optional<Track> read_local_track(const std::filesystem::path &path, const std::filesystem::path &cover_cache_dir = {});

    // Reads ReplayGain (or Opus R128) loudness tags from a local audio file using TagLib.
    ReplayGain read_local_replaygain(const std::filesystem::path &audio_path);

    // Reads sibling "<stem>.lrc" or embedded lyrics tags from a local audio file.
    std::vector<LyricLine> read_local_lyrics(const std::filesystem::path &audio_path);

    // Resident local music library backed by TagLib scanning and optional incremental SQLite caching.
    class LocalLibrary final {
    public:
        LocalLibrary(Loop &loop, Store *store = nullptr, std::filesystem::path cover_dir = {}, LocalAlbumGroup group = LocalAlbumGroup::tag,
                     LocalAlbumSort sort = LocalAlbumSort::title);
        ~LocalLibrary();
        LocalLibrary(const LocalLibrary &) = delete;
        LocalLibrary &operator=(const LocalLibrary &) = delete;

        std::move_only_function<void()> on_change;

        void set_folders(std::vector<std::string> folders);
        void set_album_group(LocalAlbumGroup group);
        void set_album_sort(LocalAlbumSort sort);
        void refresh_labels();
        void rescan();

        struct AlbumSection {
            std::string label; // 4-digit year ("2025") or empty for undated
            size_t offset = 0;
            size_t count = 0;
        };

        bool scanning() const {
            return scanning_;
        }
        bool empty() const {
            return tracks_.empty();
        }
        uint64_t serial() const {
            return serial_;
        }
        LocalAlbumGroup album_group() const {
            return album_group_;
        }
        LocalAlbumSort album_sort() const {
            return album_sort_;
        }
        const std::vector<std::string> &folders() const {
            return folders_;
        }
        const std::vector<Track> &all_tracks() const {
            return tracks_;
        }
        const std::vector<Card> &all_albums() const {
            return albums_;
        }
        const std::vector<AlbumSection> &album_sections() const {
            return album_sections_;
        }
        const std::vector<Card> &all_artists() const {
            return artists_;
        }
        // Resolves a local audio file path to its current album card under the active grouping mode.
        const Card *album_card_for_track(std::string_view track_id) const;

        // Resolves arbitrary local file or directory paths (from CLI arguments or Wayland drag-and-drop) off the loop thread.
        Task<std::vector<Track>> resolve_paths(std::vector<std::string> paths);

        Batch search(std::string_view query, SearchKind kind, int offset, int limit);
        Task<Result<Stream>> stream(Track track);
        Task<Result<std::vector<LyricLine>>> lyrics(Track track);
        Result<AlbumInfo> album(std::string_view id) const;
        Result<ArtistInfo> artist(std::string_view id) const;
        Batch artist_songs(std::string_view id, int offset) const;
        Batch artist_albums(std::string_view id, int offset) const;

    private:
        struct CachedEntry {
            Store::FileStamp stamp;
            std::string cover;
        };
        struct ScanJob {
            uint64_t gen = 0;
            uint64_t watch_gen = 0;
            bool full = false;
            std::vector<std::filesystem::path> targets;
            StringHashMap<CachedEntry> known;
            std::filesystem::path cover_dir;
            std::stop_source stop;
        };

        struct AlbumMeta {
            std::string artist;
            std::string artist_id;
            std::string date;
            int64_t mtime = 0;
            bool various_artists = false;
        };

        void rebuild_index();
        void sort_albums();
        void cancel_scan();
        void run_scan_worker(std::stop_token thread_stop);
        void submit_io(std::move_only_function<void()> fn);
        void run_io_worker(std::stop_token thread_stop);
        void clear_watches();
        void sync_watches();
        void add_watch(const std::filesystem::path &dir, uint64_t gen);
        void watch_missing_root(const std::filesystem::path &root, uint64_t gen);
        bool is_under_folders(const std::filesystem::path &dir) const;
        void on_watch_event();
        void schedule_watch_rescan();
        void dispatch_watch_work();
        void scan_paths(std::vector<std::filesystem::path> targets);

        template <class Fn>
        auto offload(Fn fn);

        Loop &loop_;
        Store *store_ = nullptr;
        std::filesystem::path cover_dir_;
        std::vector<std::string> folders_;
        LocalAlbumGroup album_group_ = LocalAlbumGroup::tag;
        LocalAlbumSort album_sort_ = LocalAlbumSort::title;

        std::vector<Track> tracks_;
        std::vector<Store::LocalMeta> track_metas_;
        std::vector<Card> albums_;
        std::vector<AlbumMeta> album_metas_;
        std::vector<AlbumSection> album_sections_;
        std::vector<Card> artists_;
        StringHashMap<size_t> album_idx_;
        StringHashMap<size_t> artist_idx_;
        std::vector<std::vector<size_t>> album_tracks_;
        std::vector<std::vector<size_t>> artist_tracks_;
        std::vector<std::vector<size_t>> artist_albums_;
        struct IndexedFile {
            Store::FileStamp stamp;
            size_t index;
        };
        StringHashMap<IndexedFile> track_by_id_;

        struct Search {
            std::string query;
            SearchKind kind{};
            std::vector<uint32_t> rows;
        } search_;

        uint64_t serial_ = 1;
        uint64_t scan_gen_ = 0;
        bool scanning_ = false;
        bool full_rescan_pending_ = false;
        bool watch_limit_warned_ = false;
        int watch_fd_ = -1;
        uint64_t watch_gen_ = 0;
        Loop::TimerId watch_timer_ = 0;
        std::mutex watches_mutex_;
        std::unordered_map<int, std::filesystem::path> watch_paths_;
        StringHashSet watched_dirs_;
        StringHashMap<std::vector<std::string>> ancestor_targets_;
        std::vector<std::filesystem::path> dirty_paths_;

        std::mutex scan_mutex_;
        std::condition_variable_any scan_cv_;
        std::optional<ScanJob> pending_scan_;
        std::stop_source active_scan_stop_;
        std::jthread scan_thread_;

        std::mutex io_mutex_;
        std::condition_variable_any io_cv_;
        std::deque<std::move_only_function<void()>> io_queue_;
        std::jthread io_thread_;
    };

} // namespace lyren::local
