#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "app/store.hpp"
#include "core/loop.hpp"
#include "media/provider.hpp"

namespace lyren::local {

    // True when path has an audio file extension supported by Lyren's decoders.
    bool is_supported_audio_file(const std::filesystem::path &path);

    // Reads metadata, duration, and embedded/sidecar cover art from a local audio file using TagLib.
    std::optional<Track> read_local_track(const std::filesystem::path &path, const std::filesystem::path &cover_cache_dir = {});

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
        struct ScanResult {
            uint64_t gen = 0;
            std::vector<Track> tracks;
            std::vector<Store::LocalTrackCache> cache;
        };

        void rebuild_index(std::vector<Track> tracks);
        void cancel_scan();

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
        StringMap<size_t> track_by_id_;

        uint64_t serial_ = 1;
        uint64_t scan_gen_ = 0;
        bool scanning_ = false;
        std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
        std::shared_ptr<std::atomic<bool>> cancel_flag_;
        std::thread scan_thread_;
    };

} // namespace lyren::local
