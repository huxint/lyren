#include "app/images.hpp"

#include <nexus/pool.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <utility>

#include "core/crypto.hpp"
#include "core/log.hpp"
#include "media/types.hpp"
#include "sys/paths.hpp"

namespace lyren {

    static constexpr int max_in_flight = 12;
    static constexpr int max_background = 2;
    static constexpr size_t base_budget = 24u << 20;
    static constexpr size_t hidpi_budget = 64u << 20;
    static constexpr size_t disk_budget = 64u << 20;
    static constexpr size_t max_disk_file = 4u << 20;
    static constexpr size_t max_entries = 512;
    static constexpr uint32_t blur_px = 64;
    // Set in the key's variant for pictures that keep their aspect; the rest of it is the size tier.
    static constexpr uint32_t whole = 1u << 31;
    static constexpr size_t max_http_only_hosts = 64;

    namespace {
        std::string_view url_authority_view(std::string_view url) {
            const size_t scheme = url.find("://");
            if (scheme == url.npos) {
                return {};
            }
            const std::string_view rest = url.substr(scheme + 3);
            return rest.substr(0, rest.find_first_of("/?#"));
        }

        bool contains_authority(const StringHashSet &hosts, std::string_view url) {
            if (hosts.empty()) {
                return false;
            }
            const std::string_view raw = url_authority_view(url);
            if (raw.empty()) {
                return false;
            }
            const bool has_upper = std::ranges::any_of(raw, [](char ch) {
                return ch >= 'A' && ch <= 'Z';
            });
            return has_upper ? hosts.contains(ascii_lower(raw)) : hosts.contains(raw);
        }

        std::vector<uint8_t> read_image_file(const std::filesystem::path &path, std::string &error) {
            std::ifstream in(path, std::ios::binary | std::ios::ate);
            if (!in) {
                error = "Could not open local image";
                return {};
            }
            const auto size = in.tellg();
            if (size <= 0 || size > (16u << 20)) {
                error = "Local image is empty or too large";
                return {};
            }
            std::vector<uint8_t> bytes(static_cast<size_t>(size));
            in.seekg(0);
            if (!in.read(reinterpret_cast<char *>(bytes.data()), size)) {
                error = "Could not read local image";
                return {};
            }
            return bytes;
        }

        bool is_cache_hash(std::string_view name) {
            return name.size() == 32 && std::ranges::all_of(name, [](unsigned char c) {
                       return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                   });
        }

        void touch_if_stale(const std::filesystem::path &path) {
            std::error_code ec;
            const auto mtime = std::filesystem::last_write_time(path, ec);
            const auto now = std::filesystem::file_time_type::clock::now();
            if (!ec && now - mtime > std::chrono::hours(1)) {
                std::filesystem::last_write_time(path, now, ec);
            }
        }

        struct DiskScan {
            StringHashMap<uint32_t> files;
            std::vector<std::string> removed;
            size_t bytes = 0;
        };

        DiskScan scan_and_prune_dir(const std::filesystem::path &dir, size_t limit) {
            struct FileInfo {
                std::filesystem::file_time_type mtime;
                uint32_t size;
                std::string name;
            };
            DiskScan out;
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            if (ec) {
                return out;
            }
            std::vector<FileInfo> entries;
            const auto now = std::filesystem::file_time_type::clock::now();
            for (const auto &de : std::filesystem::directory_iterator(dir, ec)) {
                if (!de.is_regular_file(ec)) {
                    continue;
                }
                std::string name = de.path().filename().string();
                const auto mtime = de.last_write_time(ec);
                if (name.starts_with(".tmp.")) {
                    if (!ec && now - mtime > std::chrono::hours(1)) {
                        std::filesystem::remove(de.path(), ec);
                    }
                    continue;
                }
                if (!is_cache_hash(name)) {
                    continue;
                }
                const auto sz = de.file_size(ec);
                if (ec || sz == 0 || sz > max_disk_file) {
                    std::filesystem::remove(de.path(), ec);
                    continue;
                }
                const auto size = static_cast<uint32_t>(sz);
                out.bytes += size;
                entries.push_back({mtime, size, std::move(name)});
            }
            size_t keep_from = 0;
            if (out.bytes > limit) {
                std::ranges::sort(entries, {}, &FileInfo::mtime);
                const size_t target = limit * 3 / 4;
                while (keep_from < entries.size() && out.bytes > target) {
                    std::filesystem::remove(dir / entries[keep_from].name, ec);
                    out.bytes -= entries[keep_from].size;
                    out.removed.push_back(std::move(entries[keep_from].name));
                    ++keep_from;
                }
            }
            out.files.reserve(entries.size() - keep_from);
            for (size_t i = keep_from; i < entries.size(); ++i) {
                out.files.emplace(std::move(entries[i].name), entries[i].size);
            }
            return out;
        }

        gfx::Image decode_cached_image(std::span<const uint8_t> bytes, uint32_t variant, float &hue, gfx::Palette &palette, std::string &error) {
            if (variant & whole) {
                return gfx::decode_fit(bytes, variant & ~whole, error);
            }
            auto img = gfx::decode_square(bytes, variant ? variant : 96, error);
            if (img.w && !variant) {
                palette = gfx::extract_palette(img);
                img = gfx::downscale(img, blur_px, blur_px);
                gfx::blur(img, 9);
            } else if (img.w) {
                hue = gfx::dominant_hue(img);
            }
            return img;
        }
    } // namespace

    struct Images::Loader {
        Loop &loop;
        Images *owner; // loop thread only
        std::atomic<uint64_t> disk_gen{0};
        // Image jobs are coarse and sparse. Small queues and sleeping workers keep the idle footprint low.
        huxint::nexus::basic_pool<huxint::nexus::priority, huxint::nexus::queue_cap<64, 16>> pool{{.threads = 2, .spin_budget = 0us}};
    };

    Images::Images(Loop &loop, net::Http &http, gfx::Renderer &renderer, std::move_only_function<void()> redraw, std::move_only_function<double()> now,
                   std::filesystem::path cache_dir)
    : loop_(loop),
      http_(http),
      renderer_(renderer),
      redraw_(std::move(redraw)),
      now_(std::move(now)),
      loader_(std::make_shared<Loader>(loop, this)),
      cache_dir_(std::move(cache_dir)) {
        if (!cache_dir_.empty()) {
            scan_disk_cache();
        }
    }

    Images::~Images() {
        loader_->owner = nullptr;
        loop_.cancel(evict_timer_);
        for (auto &r : rgba_reqs_) {
            if (r.http) {
                http_.cancel(r.http);
            }
        }
        rgba_reqs_.clear();
        for (auto &[key, e] : entries_) {
            if (e.request) {
                http_.cancel(e.request);
            }
            if (e.ready) {
                renderer_.destroy_texture(e.tex);
            }
        }
        // Network callbacks may still hold Loader; none can call back into Images after this point.
        loader_->pool.shutdown(huxint::nexus::shutdown_policy::discard);
    }

    int Images::tier(float d) {
        for (int t : {64, 128, 256, 512}) {
            if (d <= static_cast<float>(t)) {
                return t;
            }
        }
        return 1024;
    }

    size_t Images::budget() const {
        return scale_ >= 1.25f ? hidpi_budget : base_budget;
    }

    void Images::set_scale(float scale) {
        scale_ = std::max(1.f, scale);
    }

    Images::Cached &Images::request(CacheKey::View key, Priority priority) {
        auto it = entries_.find(key);
        const bool inserted = it == entries_.end();
        if (inserted) {
            it = entries_.emplace(CacheKey(key), Cached{}).first;
        }
        Cached &e = it->second;
        if (inserted || priority >= Priority::warm) {
            e.used = frame_;
            e.seq = ++touch_;
        }
        if (priority == Priority::foreground) {
            e.seen_foreground = true;
        }
        if (e.failed && now_() >= e.ready_at) {
            e.failed = false;
            e.seen_foreground = priority == Priority::foreground;
        }
        if (!e.ready && !e.failed && !e.ticket && e.queued < priority) {
            if (e.queued == Priority::none) {
                e.px = key.variant ? key.variant & ~whole : blur_px;
                e.bytes = static_cast<size_t>(e.px) * e.px * 4;
                bytes_ += e.bytes;
                e.seen_foreground = priority == Priority::foreground;
            }
            e.queued = priority;
            if (priority == Priority::foreground) {
                queue_.emplace_back(key);
            } else if (priority == Priority::warm) {
                preloads_.emplace_front(key);
            } else {
                preloads_.emplace_back(key);
            }
            if (!pump_scheduled_) {
                pump_scheduled_ = true;
                loop_.defer([loader = loader_] {
                    if (loader->owner) {
                        loader->owner->pump();
                    }
                });
            }
            schedule_evict();
        }
        return e;
    }

    namespace {
        constexpr std::array<uint32_t, 5> tier_sizes{64u, 128u, 256u, 512u, 1024u};

        int tier_index(uint32_t px) {
            for (size_t i = 0; i < tier_sizes.size(); ++i) {
                if (tier_sizes[i] == px) {
                    return static_cast<int>(i);
                }
            }
            return -1;
        }

        uint16_t tier_bit(uint32_t extra) {
            const bool is_whole = (extra & whole) != 0;
            const int idx = tier_index(extra & ~whole);
            return idx >= 0 ? static_cast<uint16_t>(1u << (idx + (is_whole ? 5 : 0))) : uint16_t{0};
        }
    } // namespace

    void Images::mark_tier(std::string_view url, uint32_t extra, bool present) {
        const uint16_t bit = tier_bit(extra);
        if (!bit) {
            return;
        }
        if (present) {
            if (auto it = ready_tiers_.find(url); it != ready_tiers_.end()) {
                it->second |= bit;
            } else {
                ready_tiers_.emplace(std::string(url), bit);
            }
        } else if (auto it = ready_tiers_.find(url); it != ready_tiers_.end()) {
            it->second &= static_cast<uint16_t>(~bit);
            if (it->second == 0) {
                ready_tiers_.erase(it);
            }
        }
    }

    const Images::Entry *Images::other_tier(std::string_view url, uint32_t px, uint32_t flags, bool larger) {
        const auto tit = ready_tiers_.find(url);
        if (tit == ready_tiers_.end()) {
            return nullptr;
        }
        const uint8_t sub = static_cast<uint8_t>((tit->second >> (flags ? 5 : 0)) & 0x1fu);
        if (!sub) {
            return nullptr;
        }
        uint8_t cand = 0;
        for (size_t i = 0; i < tier_sizes.size(); ++i) {
            if ((sub & (1u << i)) && (larger ? tier_sizes[i] > px : tier_sizes[i] < px)) {
                cand |= static_cast<uint8_t>(1u << i);
            }
        }
        if (!cand) {
            return nullptr;
        }
        const size_t idx = larger ? static_cast<size_t>(std::countr_zero(cand)) : static_cast<size_t>(std::bit_width(cand) - 1);
        if (auto it = entries_.find(CacheKey::View{url, tier_sizes[idx] | flags}); it != entries_.end() && it->second.ready) {
            it->second.used = frame_;
            it->second.seq = ++touch_;
            return &it->second;
        }
        return nullptr;
    }

    Images::Lookup Images::lookup(std::string_view url, uint32_t px, uint32_t flags, bool tiers) {
        static constexpr Entry empty{.failed = true};
        if (url.empty()) {
            return {empty, false};
        }
        const CacheKey::View key{url, px | flags};
        if (auto it = entries_.find(key); it != entries_.end() && it->second.ready) {
            it->second.used = frame_;
            it->second.seq = ++touch_;
            return {it->second, false};
        }
        if (const Entry *larger = tiers ? other_tier(url, px, flags, true) : nullptr) {
            return {*larger, false};
        }
        Cached &e = request(key, Priority::foreground);
        if (const Entry *smaller = tiers ? other_tier(url, px, flags, false) : nullptr) {
            return {*smaller, !e.failed};
        }
        return {e, !e.failed};
    }

    const Images::Entry &Images::get(std::string_view url, uint32_t px, bool blurred) {
        return lookup(url, blurred ? 0u : px, 0, !blurred).image;
    }

    const Images::Entry &Images::picture(std::string_view url, uint32_t px) {
        return lookup(url, px, whole, true).image;
    }

    Images::Lookup Images::cover(std::string_view url, uint32_t px) {
        return lookup(url, px, 0, true);
    }

    void Images::prefetch(std::string_view url, uint32_t px, bool blurred, bool urgent) {
        if (url.empty()) {
            return;
        }
        const CacheKey::View key{url, blurred ? 0 : px};
        if (auto it = entries_.find(key); it != entries_.end() && it->second.ready) {
            it->second.used = frame_;
            it->second.seq = ++touch_;
            return;
        }
        if (!blurred && other_tier(url, px, 0, true)) {
            return;
        }
        if (urgent) {
            request(key, Priority::warm);
            return;
        }
        const uint32_t side = blurred ? blur_px : px;
        if (bytes_ + static_cast<size_t>(side) * side * 4 <= budget() && (entries_.size() < max_entries || entries_.contains(key))) {
            request(key, Priority::background);
        }
    }

    void Images::touch(std::string_view url, uint32_t px, bool blurred) {
        if (url.empty()) {
            return;
        }
        const CacheKey::View key{url, blurred ? 0 : px};
        if (auto it = entries_.find(key); it != entries_.end() && (it->second.ready || it->second.queued != Priority::none || it->second.ticket != 0)) {
            it->second.used = frame_;
            it->second.seq = ++touch_;
            return;
        }
        if (!blurred) {
            other_tier(url, px, 0, true);
        }
    }

    void Images::erase(CacheMap<Cached>::iterator it) {
        if (it->second.ready) {
            mark_tier(it->first.text, it->first.variant, false);
            renderer_.destroy_texture(it->second.tex);
        }
        bytes_ -= it->second.bytes;
        entries_.erase(it);
    }

    void Images::erase(std::string_view key) {
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->first.text == key) {
                erase(it++);
            } else {
                ++it;
            }
        }
    }

    void Images::clear() {
        queue_.clear();
        preloads_.clear();
        if (clear_scheduled_) {
            return;
        }
        clear_scheduled_ = true;
        // Defer texture destruction until after the current frame submits so primitives emitted earlier in the frame
        // never sample a destroyed VkImage.
        loop_.defer([loader = loader_] {
            if (loader->owner) {
                loader->owner->clear_now();
            }
        });
    }

    void Images::clear_now() {
        clear_scheduled_ = false;
        queue_.clear();
        preloads_.clear();
        for (auto it = entries_.begin(); it != entries_.end();) {
            // Leave any in-flight HTTP request running so complete() decrements in_flight_, but remove the entry so
            // its stale ticket is ignored and bytes_ drops to 0 cleanly.
            erase(it++);
        }
        ready_tiers_.clear();
        last_completed_ = {};
        ++evict_gen_;
        clear_disk_cache();
        redraw_();
    }

    void Images::scan_disk_cache() {
        disk_ready_ = false;
        const uint64_t gen = loader_->disk_gen.load(std::memory_order_acquire);
        using namespace huxint::nexus;
        auto submitted = loader_->pool.execute(task_priority::high, [loader = loader_, dir = cache_dir_, gen]() noexcept {
            auto scan = scan_and_prune_dir(dir, disk_budget);
            loader->loop.post([loader, gen, files = std::move(scan.files), bytes = scan.bytes]() mutable {
                if (loader->owner && loader->disk_gen.load(std::memory_order_acquire) == gen) {
                    loader->owner->disk_files_ = std::move(files);
                    loader->owner->disk_bytes_ = bytes;
                    loader->owner->disk_ready_ = true;
                    loader->owner->pump();
                }
            });
        });
        if (!submitted) {
            disk_ready_ = true;
        }
    }

    void Images::prune_disk_cache() {
        if (cache_dir_.empty() || disk_pruning_) {
            return;
        }
        disk_pruning_ = true;
        const uint64_t gen = loader_->disk_gen.load(std::memory_order_acquire);
        using namespace huxint::nexus;
        auto submitted = loader_->pool.execute(task_priority::low, [loader = loader_, dir = cache_dir_, gen]() noexcept {
            auto scan = scan_and_prune_dir(dir, disk_budget);
            loader->loop.post([loader, gen, removed = std::move(scan.removed)] {
                if (!loader->owner) {
                    return;
                }
                loader->owner->disk_pruning_ = false;
                if (loader->disk_gen.load(std::memory_order_acquire) != gen) {
                    return;
                }
                for (const auto &name : removed) {
                    if (auto it = loader->owner->disk_files_.find(name); it != loader->owner->disk_files_.end()) {
                        loader->owner->disk_bytes_ -= it->second;
                        loader->owner->disk_files_.erase(it);
                    }
                }
            });
        });
        if (!submitted) {
            disk_pruning_ = false;
        }
    }

    void Images::clear_disk_cache() {
        if (cache_dir_.empty()) {
            return;
        }
        const uint64_t gen = loader_->disk_gen.fetch_add(1, std::memory_order_acq_rel) + 1;
        disk_files_.clear();
        disk_bytes_ = 0;
        disk_pruning_ = false;
        disk_ready_ = false;
        using namespace huxint::nexus;
        auto submitted = loader_->pool.execute(task_priority::high, [loader = loader_, dir = cache_dir_, gen]() noexcept {
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            for (const auto &de : std::filesystem::directory_iterator(dir, ec)) {
                if (!de.is_regular_file(ec)) {
                    continue;
                }
                const auto name = de.path().filename().string();
                if (name.starts_with(".tmp.") || is_cache_hash(name)) {
                    std::filesystem::remove(de.path(), ec);
                }
            }
            loader->loop.post([loader, gen] {
                if (loader->owner && loader->disk_gen.load(std::memory_order_acquire) == gen) {
                    loader->owner->disk_ready_ = true;
                    loader->owner->pump();
                }
            });
        });
        if (!submitted) {
            disk_ready_ = true;
        }
    }

    void Images::record_disk_file(const std::string &hash, uint32_t size) {
        if (auto it = disk_files_.find(hash); it != disk_files_.end()) {
            disk_bytes_ -= it->second;
            it->second = size;
        } else {
            disk_files_.emplace(hash, size);
        }
        disk_bytes_ += size;
        if (disk_bytes_ > disk_budget && !disk_pruning_) {
            prune_disk_cache();
        }
    }

    void Images::put(std::string_view key, uint32_t px, const gfx::Image &img) {
        if (img.w == 0 || img.h == 0 || img.px.empty()) {
            return;
        }
        const CacheKey::View lookup{key, px};
        if (auto it = entries_.find(lookup); it != entries_.end()) {
            erase(it);
        }
        auto &e = entries_.emplace(CacheKey(lookup), Cached{}).first->second;
        e.ready = true;
        e.ready_at = now_();
        e.px = img.w;
        e.w = img.w, e.h = img.h;
        e.bytes = img.px.size();
        e.used = frame_;
        e.seq = ++touch_;
        e.tex = renderer_.create_texture(img.w, img.h, VK_FORMAT_R8G8B8A8_UNORM, false);
        renderer_.upload(e.tex, 0, 0, img.w, img.h, img.px.data(), img.w * 4);
        bytes_ += e.bytes;
        mark_tier(key, px, true);
        schedule_evict();
    }

    uint64_t Images::fetch_rgba(std::string_view url, uint32_t px, std::move_only_function<void(gfx::Image)> done) {
        if (url.empty() || !done) {
            return 0;
        }
        const uint64_t id = ++rgba_seq_;
        rgba_reqs_.push_back(RgbaReq{.id = id, .done = std::move(done)});
        if (url.starts_with("file://") || url.starts_with('/') || url.starts_with("~/")) {
            auto path = paths::expand_user_path(url);
            using namespace huxint::nexus;
            auto submitted = loader_->pool.execute(task_priority::low, [loader = loader_, id, path = std::move(path), px]() mutable noexcept {
                gfx::Image img;
                std::string error;
                if (auto bytes = read_image_file(path, error); !bytes.empty()) {
                    img = gfx::decode_square(bytes, px, error);
                }
                loader->loop.post([loader, id, img = std::move(img)]() mutable {
                    if (loader->owner) {
                        loader->owner->complete_rgba(id, std::move(img));
                    }
                });
            });
            if (!submitted && submitted.error() != submit_error::stopped) {
                loader_->loop.post([loader = loader_, id] {
                    if (loader->owner) {
                        loader->owner->complete_rgba(id, {});
                    }
                });
            }
            return id;
        }
        if (url.starts_with("subsonic://")) {
            std::string req_url = resolve_url ? resolve_url(url, static_cast<int>(px)) : std::string{};
            if (req_url.empty()) {
                loader_->loop.post([loader = loader_, id] {
                    if (loader->owner) {
                        loader->owner->complete_rgba(id, {});
                    }
                });
                return id;
            }
            start_rgba_http(id, std::move(req_url), px, false);
            return id;
        }
        std::string req_url = cover_url(url, static_cast<int>(px));
        bool upgraded = url.starts_with("http://") && req_url.starts_with("https://");
        if (upgraded && contains_authority(http_only_hosts_, req_url)) {
            req_url.erase(4, 1);
            upgraded = false;
        }
        start_rgba_http(id, std::move(req_url), px, upgraded);
        return id;
    }

    void Images::start_rgba_http(uint64_t id, std::string req_url, uint32_t px, bool upgraded) {
        auto it = std::ranges::find(rgba_reqs_, id, &RgbaReq::id);
        if (it == rgba_reqs_.end()) {
            return;
        }
        std::string fallback;
        if (upgraded) {
            fallback = req_url;
            fallback.erase(4, 1);
        }
        it->http = http_.request({.url = std::move(req_url), .max_bytes = 4u << 20}, [loader = loader_, id, px, upgraded, fallback = std::move(fallback)](net::Response r) mutable {
            if (upgraded && r.tls_error) {
                loader->loop.post([loader, id, px, fallback = std::move(fallback)]() mutable {
                    if (!loader->owner) {
                        return;
                    }
                    if (auto host = ascii_lower(url_authority_view(fallback)); !host.empty() && loader->owner->http_only_hosts_.size() < max_http_only_hosts) {
                        loader->owner->http_only_hosts_.insert(std::move(host));
                    }
                    loader->owner->start_rgba_http(id, std::move(fallback), px, false);
                });
                return;
            }
            if (!r.error.empty() || r.status != 200) {
                loader->loop.post([loader, id] {
                    if (loader->owner) {
                        loader->owner->complete_rgba(id, {});
                    }
                });
                return;
            }
            using namespace huxint::nexus;
            auto submitted = loader->pool.execute(task_priority::low, [loader, id, px, body = std::move(r.body)]() mutable noexcept {
                std::string err;
                const std::span<const uint8_t> bytes{reinterpret_cast<const uint8_t *>(body.data()), body.size()};
                gfx::Image img = gfx::decode_square(bytes, px, err);
                loader->loop.post([loader, id, img = std::move(img)]() mutable {
                    if (loader->owner) {
                        loader->owner->complete_rgba(id, std::move(img));
                    }
                });
            });
            if (!submitted && submitted.error() != submit_error::stopped) {
                loader->loop.post([loader, id] {
                    if (loader->owner) {
                        loader->owner->complete_rgba(id, {});
                    }
                });
            }
        });
    }

    void Images::cancel_rgba(uint64_t id) {
        if (!id) {
            return;
        }
        auto it = std::ranges::find(rgba_reqs_, id, &RgbaReq::id);
        if (it != rgba_reqs_.end()) {
            if (it->http) {
                http_.cancel(it->http);
            }
            rgba_reqs_.erase(it);
        }
    }

    void Images::complete_rgba(uint64_t id, gfx::Image img) {
        auto it = std::ranges::find(rgba_reqs_, id, &RgbaReq::id);
        if (it == rgba_reqs_.end()) {
            return;
        }
        auto done = std::move(it->done);
        rgba_reqs_.erase(it);
        if (done) {
            done(std::move(img));
        }
    }

    void Images::start_disk_load(CacheKey key, uint64_t ticket, Priority priority, bool upgraded, std::string url, std::string hash, std::filesystem::path path) {
        using namespace huxint::nexus;
        CacheKey fallback_key = key;
        auto submitted = loader_->pool.execute(
            priority == Priority::background ? task_priority::low : task_priority::high,
            [loader = loader_, key = std::move(key), ticket, priority, upgraded, url = std::move(url), hash = std::move(hash), path = std::move(path)]() mutable noexcept {
                gfx::Image img;
                std::string error;
                float hue = -1;
                gfx::Palette palette;
                if (auto bytes = read_image_file(path, error); !bytes.empty()) {
                    img = decode_cached_image(bytes, key.variant, hue, palette, error);
                }
                if (img.w) {
                    touch_if_stale(path);
                    loader->loop.post([loader, key = std::move(key), ticket, priority, upgraded, img = std::move(img), hue, palette] {
                        if (loader->owner) {
                            loader->owner->complete(key, ticket, priority, upgraded, false, img, hue, palette, {}, false);
                        }
                    });
                    return;
                }
                std::error_code ec;
                std::filesystem::remove(path, ec);
                loader->loop.post([loader, key = std::move(key), ticket, priority, upgraded, url = std::move(url), hash = std::move(hash)]() mutable {
                    if (loader->owner) {
                        loader->owner->on_disk_miss(key, ticket, priority, upgraded, std::move(url), std::move(hash));
                    }
                });
            });
        if (!submitted && submitted.error() != submit_error::stopped) {
            loader_->loop.post([loader = loader_, key = std::move(fallback_key), ticket, priority, upgraded] {
                if (loader->owner) {
                    loader->owner->complete(key, ticket, priority, upgraded, false, {}, -1.f, {}, "Image decode queue busy", true);
                }
            });
        }
    }

    void Images::on_disk_miss(CacheKey::View key, uint64_t ticket, Priority priority, bool upgraded, std::string url, std::string hash) {
        if (auto dit = disk_files_.find(hash); dit != disk_files_.end()) {
            disk_bytes_ -= dit->second;
            disk_files_.erase(dit);
        }
        auto it = entries_.find(key);
        if (it != entries_.end() && it->second.ticket == ticket) {
            start_http_load(it->second, CacheKey(key), ticket, priority, upgraded, std::move(url), std::move(hash));
            return;
        }
        --in_flight_;
        background_in_flight_ -= (priority == Priority::background);
        pump();
    }

    void Images::start_http_load(Cached &e, CacheKey key, uint64_t ticket, Priority priority, bool upgraded, std::string url, std::string hash) {
        if (url.empty()) {
            loader_->loop.post([loader = loader_, key = std::move(key), ticket, priority] {
                if (loader->owner) {
                    loader->owner->complete(key, ticket, priority, false, false, {}, -1.f, {}, "Cover unavailable", false);
                }
            });
            return;
        }
        const uint64_t gen = loader_->disk_gen.load(std::memory_order_acquire);
        e.request = http_.request({.url = std::move(url), .max_bytes = 16u << 20}, [loader = loader_, key = std::move(key), ticket, priority, upgraded, dir = cache_dir_,
                                                                                    hash = std::move(hash), gen](net::Response r) mutable {
            if (!r.error.empty() || r.status != 200) {
                const bool transient = !r.error.empty() || r.status >= 500;
                const bool tls_error = r.tls_error;
                std::string error = r.error.empty() ? "HTTP " + std::to_string(r.status) : std::move(r.error);
                loader->loop.post([loader, key = std::move(key), ticket, priority, upgraded, tls_error, error = std::move(error), transient] {
                    if (loader->owner) {
                        loader->owner->complete(key, ticket, priority, upgraded, tls_error, {}, -1.f, {}, error, transient);
                    }
                });
                return;
            }
            using namespace huxint::nexus;
            CacheKey fallback_key = key;
            auto submitted = loader->pool.execute(
                priority == Priority::background ? task_priority::low : task_priority::high,
                [loader, key = std::move(key), ticket, priority, upgraded, dir = std::move(dir), hash = std::move(hash), gen, body = std::move(r.body)]() mutable noexcept {
                    std::string error;
                    float hue = -1;
                    gfx::Palette palette;
                    const std::span<const uint8_t> bytes{reinterpret_cast<const uint8_t *>(body.data()), body.size()};
                    gfx::Image img = decode_cached_image(bytes, key.variant, hue, palette, error);
                    uint32_t saved_bytes = 0;
                    if (img.w && !hash.empty() && body.size() <= max_disk_file && loader->disk_gen.load(std::memory_order_acquire) == gen) {
                        if (paths::atomic_write_file(dir / hash, body).empty()) {
                            saved_bytes = static_cast<uint32_t>(body.size());
                        }
                    }
                    loader->loop.post([loader, key = std::move(key), ticket, priority, upgraded, hash = std::move(hash), gen, saved_bytes, img = std::move(img), hue, palette,
                                       error = std::move(error)] {
                        if (loader->owner) {
                            if (saved_bytes && loader->disk_gen.load(std::memory_order_acquire) == gen) {
                                loader->owner->record_disk_file(hash, saved_bytes);
                            }
                            loader->owner->complete(key, ticket, priority, upgraded, false, img, hue, palette, error, false);
                        }
                    });
                });
            if (!submitted && submitted.error() != submit_error::stopped) {
                loader->loop.post([loader, key = std::move(fallback_key), ticket, priority, upgraded] {
                    if (loader->owner) {
                        loader->owner->complete(key, ticket, priority, upgraded, false, {}, -1.f, {}, "Image decode queue busy", true);
                    }
                });
            }
        });
    }

    void Images::pump() {
        pump_scheduled_ = false;
        if (!disk_ready_) {
            return;
        }
        while (in_flight_ < max_in_flight) {
            std::optional<CacheKey> popped;
            CacheMap<Cached>::iterator it = entries_.end();
            Priority priority = Priority::none;
            if (!queue_.empty()) {
                popped.emplace(std::move(queue_.front()));
                queue_.pop_front();
                it = entries_.find(*popped);
                if (it == entries_.end() || it->second.queued != Priority::foreground) {
                    continue;
                }
                if (it->second.used + 1 < frame_) {
                    erase(it);
                    continue;
                }
                priority = Priority::foreground;
            } else {
                while (!preloads_.empty()) {
                    auto cand = entries_.find(preloads_.front());
                    if (cand == entries_.end() || (cand->second.queued != Priority::background && cand->second.queued != Priority::warm)) {
                        preloads_.pop_front();
                        continue;
                    }
                    if (cand->second.queued == Priority::background && background_in_flight_ == max_background) {
                        break;
                    }
                    priority = cand->second.queued;
                    popped.emplace(std::move(preloads_.front()));
                    preloads_.pop_front();
                    it = cand;
                    break;
                }
                if (it == entries_.end()) {
                    break;
                }
            }
            CacheKey key = std::move(*popped);
            Cached &e = it->second;
            e.queued = Priority::none;
            const uint64_t ticket = e.ticket = ++ticket_;
            ++in_flight_;
            background_in_flight_ += (priority == Priority::background);
            const uint32_t tier = key.variant & ~whole;
            if (key.text.starts_with("file://") || key.text.starts_with('/')) {
                auto path = paths::expand_user_path(key.text);
                using namespace huxint::nexus;
                auto submitted =
                    loader_->pool.execute(priority == Priority::background ? task_priority::low : task_priority::high,
                                          [loader = loader_, key = std::move(key), path = std::move(path), ticket, priority]() mutable noexcept {
                                              gfx::Image img;
                                              std::string error;
                                              float hue = -1;
                                              gfx::Palette palette;
                                              if (auto bytes = read_image_file(path, error); !bytes.empty()) {
                                                  img = decode_cached_image(bytes, key.variant, hue, palette, error);
                                              }
                                              loader->loop.post([loader, key = std::move(key), ticket, priority, img = std::move(img), hue, palette, error = std::move(error)] {
                                                  if (loader->owner) {
                                                      loader->owner->complete(key, ticket, priority, false, false, img, hue, palette, error, false);
                                                  }
                                              });
                                          });
                if (!submitted && submitted.error() != submit_error::stopped) {
                    loader_->loop.post([loader = loader_, key = CacheKey(it->first), ticket, priority] {
                        if (loader->owner) {
                            loader->owner->complete(key, ticket, priority, false, false, {}, -1.f, {}, "Image decode queue busy", true);
                        }
                    });
                }
                continue;
            }
            const int req_px = static_cast<int>(key.variant ? tier : 128);
            if (key.text.starts_with("subsonic://")) {
                const int sub_px = req_px <= 150 ? 150 : req_px <= 240 ? 240 : 480;
                std::string hash = cache_dir_.empty() ? std::string{} : crypto::md5_hex(std::format("{}?px={}", key.text, sub_px));
                std::string resolved = resolve_url ? resolve_url(key.text, sub_px) : std::string{};
                if (!cache_dir_.empty() && disk_files_.contains(hash)) {
                    auto path = cache_dir_ / hash;
                    start_disk_load(std::move(key), ticket, priority, false, std::move(resolved), std::move(hash), std::move(path));
                    continue;
                }
                start_http_load(e, std::move(key), ticket, priority, false, std::move(resolved), std::move(hash));
                continue;
            }
            std::string url = key.variant & whole ? picture_url(key.text, static_cast<int>(tier)) : cover_url(key.text, req_px);
            bool upgraded = key.text.starts_with("http://") && url.starts_with("https://");
            if (upgraded && (e.plain_http || contains_authority(http_only_hosts_, url))) {
                url.erase(4, 1);
                e.plain_http = true;
                upgraded = false;
            }
            if (!cache_dir_.empty()) {
                std::string hash = crypto::md5_hex(url);
                if (disk_files_.contains(hash)) {
                    auto path = cache_dir_ / hash;
                    start_disk_load(std::move(key), ticket, priority, upgraded, std::move(url), std::move(hash), std::move(path));
                    continue;
                }
                start_http_load(e, std::move(key), ticket, priority, upgraded, std::move(url), std::move(hash));
                continue;
            }
            start_http_load(e, std::move(key), ticket, priority, upgraded, std::move(url), {});
        }
    }

    void Images::complete(CacheKey::View key, uint64_t ticket, Priority priority, bool upgraded, bool tls_error, const gfx::Image &img, float hue, const gfx::Palette &palette,
                          const std::string &error, bool transient) {
        --in_flight_;
        background_in_flight_ -= (priority == Priority::background);
        auto it = entries_.find(key);
        if (it != entries_.end() && it->second.ticket == ticket) {
            Cached &e = it->second;
            e.ticket = 0;
            e.request = 0;
            bytes_ -= e.bytes;
            e.bytes = img.px.size();
            bytes_ += e.bytes;
            if (img.w) {
                // Swap in immediately when another tier is already on screen or when a preload finished before any
                // visible frame asked for it, avoiding a fade over a placeholder or blurry thumbnail.
                bool immediate = !e.seen_foreground;
                if (!immediate && tier_bit(key.variant) != 0) {
                    if (auto tit = ready_tiers_.find(key.text); tit != ready_tiers_.end()) {
                        immediate = ((tit->second >> ((key.variant & whole) ? 5 : 0)) & 0x1fu) != 0;
                    }
                }
                e.tex = renderer_.create_texture(img.w, img.h, VK_FORMAT_R8G8B8A8_UNORM, true);
                renderer_.upload(e.tex, 0, 0, img.w, img.h, img.px.data(), img.w * 4);
                e.ready = true;
                e.ready_at = immediate ? now_() - 10.0 : now_();
                e.used = frame_;
                e.seq = ++touch_;
                e.w = img.w, e.h = img.h;
                e.hue = hue;
                e.palette = palette;
                e.retries = 0;
                mark_tier(key.text, key.variant, true);
            } else if (upgraded && tls_error) {
                // Only fall back when the upstream service gave an http:// URL and our opportunistic HTTPS upgrade
                // failed TLS verification or handshake (e.g. legacy avatar CDN nodes or LAN HTTP servers).
                if (auto host = ascii_lower(url_authority_view(key.text)); !host.empty() && http_only_hosts_.size() < max_http_only_hosts) {
                    http_only_hosts_.insert(std::move(host));
                }
                e.plain_http = true;
                e.retries = 0;
                e.bytes = static_cast<size_t>(e.px) * e.px * 4;
                bytes_ += e.bytes;
                e.queued = priority;
                if (priority == Priority::foreground) {
                    queue_.emplace_back(key);
                } else if (priority == Priority::warm) {
                    preloads_.emplace_front(key);
                } else {
                    preloads_.emplace_back(key);
                }
                log::debug("cover {}: TLS upgrade failed ({}), falling back to http", key.text.substr(0, 80), error);
            } else if (transient && e.retries < 2) {
                // A reset stream or a busy server usually serves the image a moment later; the next frame that wants
                // it asks again.
                e.failed = true;
                e.ready_at = now_() + 0.8 * ++e.retries;
                log::debug("cover {}: {}, retrying", key.text.substr(0, 80), error);
                loop_.after(std::chrono::milliseconds(800 * e.retries), [loader = loader_] {
                    if (loader->owner) {
                        loader->owner->last_completed_ = {};
                        loader->owner->redraw_();
                    }
                });
            } else {
                log::warn("cover {}: {}", key.text.substr(0, 80), error);
                e.failed = true;
                e.retries = 0;
                e.ready_at = now_() + 30;
            }
            last_completed_ = key.text;
            redraw_();
            last_completed_ = {};
        }
        schedule_evict();
        pump();
    }

    void Images::schedule_evict() {
        if (evict_timer_ || (bytes_ <= budget() && entries_.size() <= max_entries)) {
            return;
        }
        // When the main window is hidden or occluded, Wayland withholds frame callbacks while desktop lyrics or
        // track changes can still load art; sweep on a short timer without advancing frame_.
        evict_timer_ = loop_.after(60ms, [this] {
            evict_timer_ = 0;
            evict(true);
        });
    }

    void Images::trim_to(size_t target_bytes) {
        evict(true, target_bytes);
    }

    void Images::end_frame() {
        loop_.cancel(evict_timer_);
        evict_timer_ = 0;
        ++frame_;
        evict(false);
    }

    void Images::evict(bool idle_timer, size_t target_bytes) {
        const bool forced = target_bytes > 0;
        const size_t cap = forced ? target_bytes : budget();
        if (bytes_ <= cap && entries_.size() <= max_entries) {
            return;
        }
        const double now = now_();
        const bool over_count = entries_.size() > max_entries;
        std::vector<decltype(entries_)::iterator> old;
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            const Cached &e = it->second;
            if (e.ticket != 0) {
                continue;
            }
            const bool evictable_state = e.ready || e.queued != Priority::none || (e.failed && (over_count || now >= e.ready_at));
            if (!evictable_state) {
                continue;
            }
            if (idle_timer ? (e.used <= frame_) : (e.used + 1 < frame_)) {
                old.push_back(it);
            }
        }
        std::ranges::sort(old, [](auto a, auto b) {
            if (a->second.used != b->second.used) {
                return a->second.used < b->second.used;
            }
            return a->second.seq < b->second.seq;
        });
        const size_t goal_bytes = forced ? cap : cap * 7 / 8;
        const size_t goal_entries = max_entries * 7 / 8;
        bool evicted = false;
        for (auto it : old) {
            if (bytes_ <= goal_bytes && entries_.size() <= goal_entries) {
                break;
            }
            erase(it);
            evicted = true;
        }
        if (evicted && idle_timer) {
            ++evict_gen_;
        }
    }

} // namespace lyren
