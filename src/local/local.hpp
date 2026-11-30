#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "app/store.hpp"
#include "core/loop.hpp"
#include "media/provider.hpp"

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

    // Local music library provider backed by TagLib scanning and optional incremental SQLite caching.
    class LocalProvider final : public Provider {
    public:
        LocalProvider(Loop &loop, Store *store = nullptr, std::filesystem::path cover_dir = {});
        ~LocalProvider() override;
        LocalProvider(const LocalProvider &) = delete;
        LocalProvider &operator=(const LocalProvider &) = delete;

        std::move_only_function<void()> on_change;

        void set_folders(std::vector<std::string> folders);
        void rescan();

        bool scanning() const {
            return scanning_;
        }
        uint64_t serial() const {
            return serial_;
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
        const std::vector<Card> &all_artists() const {
            return artists_;
        }

        // Resolves arbitrary local file or directory paths (from CLI arguments or Wayland drag-and-drop) into tracks.
        std::vector<Track> resolve_paths(std::span<const std::string> paths) const;

        Task<Result<Batch>> search(std::string query, SearchKind kind, int offset, int limit) override;
        Task<Result<Stream>> stream(Track track, Quality quality) override;
        Task<Result<std::vector<LyricLine>>> lyrics(Track track) override;
        Task<Result<std::vector<Track>>> tracks(Card card) override;
        Task<Result<Track>> track_detail(std::string id) override;
        Task<Result<AlbumInfo>> album(std::string id) override;
        Task<Result<ArtistInfo>> artist(std::string id) override;
        Task<Result<Batch>> artist_songs(std::string id, int offset) override;
        Task<Result<Batch>> artist_albums(std::string id, int offset) override;

    private:
        void rebuild_index();
        void cancel_scan();
        void clear_watches();
        void sync_watches();
        void add_watch(const std::filesystem::path &dir);
        void watch_missing_root(const std::filesystem::path &root);
        bool is_under_folders(const std::filesystem::path &dir) const;
        void on_watch_event();
        void schedule_watch_rescan();
        void dispatch_watch_work();
        void scan_paths(std::vector<std::filesystem::path> targets);

        Loop &loop_;
        Store *store_ = nullptr;
        std::filesystem::path cover_dir_;
        std::vector<std::string> folders_;

        std::vector<Track> tracks_;
        std::vector<Card> albums_;
        std::vector<Card> artists_;
        StringMap<std::vector<size_t>> album_tracks_;
        StringMap<std::vector<size_t>> artist_tracks_;
        StringMap<std::vector<size_t>> artist_albums_;
        struct IndexedFile {
            Store::FileStamp stamp;
            size_t index;
        };
        StringHashMap<IndexedFile> track_by_id_;

        uint64_t serial_ = 1;
        bool scanning_ = false;
        bool full_rescan_pending_ = false;
        bool watch_limit_warned_ = false;
        int watch_fd_ = -1;
        Loop::TimerId watch_timer_ = 0;
        std::mutex watches_mutex_;
        std::unordered_map<int, std::filesystem::path> watch_paths_;
        StringHashSet watched_dirs_;
        StringHashMap<std::vector<std::string>> ancestor_targets_;
        std::vector<std::filesystem::path> dirty_paths_;
        std::jthread scan_thread_;
    };

} // namespace lyren::local
