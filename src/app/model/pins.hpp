#pragma once
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "app/env.hpp"
#include "audio/spool.hpp"
#include "core/string_map.hpp"

namespace lyren {

    // Manages offline-pinned tracks and playlists/albums: protects their cached audio from LRU eviction,
    // pre-caches missing streams quietly one at a time, and provides cached file hashes for offline fallback.
    class Pins {
    public:
        Pins(Env &env, bool silent);
        ~Pins();
        Pins(const Pins &) = delete;
        Pins &operator=(const Pins &) = delete;

        bool is_pinned(const Track &track) const;
        bool is_cached(const Track &track) const;
        bool is_list_pinned(const Card &list) const;
        std::optional<std::string> cached_hash(const Track &track) const;

        const std::vector<Track> &tracks() const {
            return tracks_;
        }
        size_t count() const {
            return tracks_.size();
        }
        bool caching() const {
            return !active_key_.empty();
        }

        void toggle_pin(const Track &track);
        void set_tracks(std::span<const Track> tracks, bool pinned);
        void toggle_pin_list(const Card &list, std::span<const Track> tracks);
        // Prepares a Spool completion callback when track is pinned so UI cached status updates on download finish.
        std::move_only_function<void(bool)> on_stream_download(const Track &track, std::string_view cache_key);

        static std::string stream_cache_key(const Track &t, const Stream &s);

    private:
        struct Pin {
            std::string hash;
            bool cached;
        };
        struct Pending {
            std::string hash;
            uint64_t gen = 0;
        };
        void reload();
        void apply_change(uint64_t version, bool pinned, bool list);
        void cancel();
        void pump();
        Task<void> cache_missing();
        void finish_download(uint64_t job, uint64_t dl_gen, const Track &track, const std::string &id, const std::string &cache_key, const std::string &hash, bool ok);
        std::move_only_function<void(bool)> completion(const Track &track, std::string_view cache_key, uint64_t job);

        Env &env_;
        bool silent_ = false;
        std::vector<Track> tracks_;
        StringHashMap<Pin> pins_;
        StringHashMap<Pending> pending_;
        StringHashSet pinned_list_keys_;
        size_t next_ = 0;
        std::string active_key_;
        Task<void> fetching_;
        std::shared_ptr<audio::Spool> active_spool_;
        uint64_t gen_ = 0;
        uint64_t download_gen_ = 0;
        std::shared_ptr<int> alive_ = std::make_shared<int>(0);
    };

} // namespace lyren
