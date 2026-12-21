#pragma once
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/loop.hpp"
#include "core/string_map.hpp"
#include "gfx/renderer.hpp"
#include "gfx/image.hpp"
#include "net/http.hpp"

namespace lyren {

    // Cover art as textures. Downloads feed a small decode pool; uploads and cache access stay on the loop thread.
    class Images {
    public:
        struct Entry {
            gfx::TextureId tex = 0;
            bool ready = false, failed = false;
            double ready_at = 0; // for the fade-in; for failures, when to try again
            float hue = -1;      // dominant hue, negative for colourless images
            gfx::Palette palette{};
            uint32_t px = 0;
            uint32_t w = 0, h = 0; // texture size; a picture keeps its aspect
            size_t bytes = 0;      // pixel bytes, reserved until decoding completes
            uint64_t used = 0;     // last frame it was asked for
        };

        // redraw is called when an image arrives; now gives the UI clock. Optional cache_dir persists encoded covers.
        Images(Loop &loop, net::Http &http, gfx::Renderer &renderer, std::move_only_function<void()> redraw, std::move_only_function<double()> now,
               std::filesystem::path cache_dir = {});
        ~Images();
        Images(const Images &) = delete;
        Images &operator=(const Images &) = delete;

        // Optional resolver for custom logical image URIs (e.g. "subsonic://<instance>/<cover_id>").
        std::move_only_function<std::string(std::string_view url, int px)> resolve_url;

        // Size tier for a cover drawn d buffer pixels wide.
        static int tier(float d);
        // Display scale factor, used to size the HiDPI VRAM budget and match prefetch tiers to drawn covers.
        void set_scale(float scale);
        float scale() const {
            return scale_;
        }
        // url is the original cover URL; resizing it for the service happens only when a download starts.
        // A cached size can stand in while a sharper image loads. blurred uses a separate, small background image.
        const Entry &get(std::string_view url, uint32_t px, bool blurred = false);
        // A whole picture, not cropped, about px on its longer side (a tier, like covers).
        const Entry &picture(std::string_view url, uint32_t px);
        // Best effort unless urgent: urgent playback-adjacent covers jump ahead of bulk preloads and evict stale LRU entries.
        void prefetch(std::string_view url, uint32_t px, bool blurred = false, bool urgent = false);
        // Marks an existing cached/queued entry as active this frame so normal LRU eviction keeps it ahead of scrolled-off art.
        void touch(std::string_view url, uint32_t px, bool blurred = false);
        // Increments when idle/background eviction or a full clear removes entries from VRAM.
        uint64_t evict_gen() const {
            return evict_gen_;
        }
        struct Lookup {
            const Entry &image; // may be a thumbnail while the requested size loads
            bool loading;
        };
        Lookup cover(std::string_view url, uint32_t px);
        void put(std::string_view key, uint32_t px, const gfx::Image &image); // generated images, such as the login QR code
        void erase(std::string_view key);
        // Fetches and decodes a square RGBA cover on the image worker pool (never blocking the loop or HTTP thread).
        uint64_t fetch_rgba(std::string_view url, uint32_t px, std::move_only_function<void(gfx::Image)> done);
        void cancel_rgba(uint64_t id);
        size_t bytes() const {
            return bytes_;
        }
        size_t disk_bytes() const {
            return disk_bytes_;
        }
        // Valid synchronously inside the redraw callback: URL that just finished loading, or empty on full invalidation.
        std::string_view last_completed() const {
            return last_completed_;
        }
        gfx::Renderer &renderer() {
            return renderer_;
        }
        void clear();
        // Evicts idle entries down to target_bytes (used when hiding the main window to tray).
        void trim_to(size_t target_bytes);
        void end_frame();

    private:
        struct RgbaReq {
            uint64_t id = 0;
            net::Http::Id http = 0;
            std::move_only_function<void(gfx::Image)> done;
        };
        enum class Priority : uint8_t {
            none,
            background,
            warm,
            foreground
        };
        struct Cached : Entry {
            uint64_t seq = 0;
            net::Http::Id request = 0;
            uint64_t ticket = 0;
            Priority queued = Priority::none;
            uint8_t retries = 0; // quick retries spent on dropped connections and server errors
            bool plain_http = false;
            bool seen_foreground = false;
        };
        struct Loader;
        Cached &request(CacheKey::View key, Priority priority);
        // The entry for the key, a sharper or else a softer tier standing in while it loads (with tiers).
        Lookup lookup(std::string_view url, uint32_t px, uint32_t flags, bool tiers);
        // A sharper or a softer tier of the same image that is ready, or nullptr. flags mark pictures in the key.
        const Entry *other_tier(std::string_view url, uint32_t px, uint32_t flags, bool larger);
        void erase(CacheMap<Cached>::iterator it);
        void clear_now();
        void scan_disk_cache();
        void prune_disk_cache();
        void clear_disk_cache();
        void record_disk_file(const std::string &hash, uint32_t size);
        void start_disk_load(CacheKey key, uint64_t ticket, Priority priority, bool upgraded, std::string url, std::string hash, std::filesystem::path path);
        void on_disk_miss(CacheKey::View key, uint64_t ticket, Priority priority, bool upgraded, std::string url, std::string hash);
        void start_http_load(Cached &e, CacheKey key, uint64_t ticket, Priority priority, bool upgraded, std::string url, std::string hash);
        void pump();
        void schedule_evict();
        void evict(bool idle_timer, size_t target_bytes = 0);
        size_t budget() const;
        void mark_tier(std::string_view url, uint32_t extra, bool present);
        // transient: the download failed in the network or on the server, not in the image itself.
        void complete(CacheKey::View key, uint64_t ticket, Priority priority, bool upgraded, bool tls_error, const gfx::Image &image, float hue, const gfx::Palette &palette,
                      const std::string &error, bool transient);
        void start_rgba_http(uint64_t id, std::string req_url, uint32_t px, bool upgraded);
        void complete_rgba(uint64_t id, gfx::Image image);

        Loop &loop_;
        net::Http &http_;
        gfx::Renderer &renderer_;
        std::move_only_function<void()> redraw_;
        std::move_only_function<double()> now_;
        CacheMap<Cached> entries_;
        StringHashMap<uint16_t> ready_tiers_; // per-URL bitmask of ready square (bits 0..4) and picture (bits 5..9) tiers
        StringHashSet http_only_hosts_;       // hosts whose opportunistic http->https upgrade failed TLS
        std::deque<CacheKey> queue_;          // visible covers in paint order (stale frames dropped in pump)
        std::deque<CacheKey> preloads_;
        std::vector<RgbaReq> rgba_reqs_;
        uint64_t rgba_seq_ = 0;
        std::shared_ptr<Loader> loader_;
        std::filesystem::path cache_dir_;
        StringHashMap<uint32_t> disk_files_;
        size_t disk_bytes_ = 0;
        int in_flight_ = 0, background_in_flight_ = 0;
        bool pump_scheduled_ = false, clear_scheduled_ = false, disk_ready_ = true, disk_pruning_ = false;
        Loop::TimerId evict_timer_ = 0;
        uint64_t ticket_ = 0;
        uint64_t frame_ = 1;
        uint64_t touch_ = 0;
        uint64_t evict_gen_ = 0;
        size_t bytes_ = 0;
        float scale_ = 1.f;
        std::string_view last_completed_;
    };

} // namespace lyren
