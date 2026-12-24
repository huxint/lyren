#include "audio/spool.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <thread>

#include "core/crypto.hpp"
#include "core/log.hpp"
#include "core/string_map.hpp"
#include "sys/paths.hpp"

namespace lyren::audio {

    namespace {
        std::atomic<uint64_t> max_cache_bytes{512ull << 20};
        std::mutex cache_prune_mutex;
        std::mutex cache_files_mutex;
        StringMap<int> pending_files; // completed downloads can be reopened while the worker syncs them
        StringHashSet pinned_hashes;

        bool pinned_file(std::string_view hash) {
            std::lock_guard lock(cache_files_mutex);
            return pinned_hashes.contains(hash);
        }

        std::filesystem::path audio_cache_dir() {
            auto dir = paths::cache_dir() / "audio";
            static std::mutex dir_mutex;
            static std::filesystem::path created_dir;
            bool need_create = false;
            {
                std::lock_guard lk(dir_mutex);
                if (created_dir != dir) {
                    need_create = true;
                }
            }
            if (need_create) {
                std::error_code ec;
                std::filesystem::create_directories(dir, ec);
                if (!ec) {
                    std::lock_guard lk(dir_mutex);
                    created_dir = dir;
                }
            }
            return dir;
        }

        int open_temp_spool(const std::filesystem::path &dir, bool keep_path, std::string &out_path) {
            if (!keep_path) {
                int fd = ::open(dir.c_str(), O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
                if (fd >= 0) {
                    return fd;
                }
            }
            std::string tmpl = (dir / ".tmp.XXXXXX").string();
            int fd = ::mkostemp(tmpl.data(), O_CLOEXEC);
            if (fd < 0) {
                return -1;
            }
            if (keep_path) {
                out_path = std::move(tmpl);
            } else {
                ::unlink(tmpl.c_str());
            }
            return fd;
        }

        struct PruneStats {
            uint64_t freed = 0;
            Spool::CacheStats remaining{};
        };

        PruneStats prune_audio_cache(const std::filesystem::path &dir, uint64_t limit, const std::filesystem::path &keep = {}, bool include_pinned = false) {
            std::lock_guard lk(cache_prune_mutex);
            std::error_code ec;
            struct Entry {
                std::filesystem::file_time_type mtime;
                uint64_t size;
                std::filesystem::path path;
            };
            std::vector<Entry> files;
            uint64_t kept_size = 0;
            PruneStats stats;
            auto &remaining = stats.remaining;
            const auto now = std::filesystem::file_time_type::clock::now();
            for (const auto &de : std::filesystem::directory_iterator(dir, ec)) {
                if (!de.is_regular_file(ec)) {
                    continue;
                }
                const auto name = de.path().filename();
                if (name.native().starts_with(".tmp.")) {
                    const auto mtime = de.last_write_time(ec);
                    if (!ec && now - mtime > std::chrono::hours(1)) {
                        std::filesystem::remove(de.path(), ec);
                    }
                    continue;
                }
                const uint64_t sz = de.file_size(ec);
                if (ec) {
                    continue;
                }
                // A full clear needs neither modification times nor a sorted list of every path.
                {
                    std::lock_guard lock(cache_files_mutex);
                    const bool pinned = pinned_hashes.contains(name.native());
                    if (!limit && (!pinned || include_pinned) && std::filesystem::remove(de.path(), ec)) {
                        stats.freed += sz;
                        continue;
                    }
                    remaining.total += sz;
                    if (pinned) {
                        remaining.pinned += sz;
                        continue;
                    }
                }
                if (de.path() == keep) {
                    kept_size = sz;
                } else if (limit) {
                    files.push_back({de.last_write_time(ec), sz, de.path()});
                }
            }
            if (limit && remaining.total - remaining.pinned > limit) {
                std::ranges::sort(files, {}, &Entry::mtime);
                const uint64_t target = std::max(kept_size, limit * 7 / 8);
                for (const auto &f : files) {
                    if (remaining.total - remaining.pinned <= target) {
                        break;
                    }
                    // Pinning can race the directory scan.
                    std::lock_guard lock(cache_files_mutex);
                    if (pinned_hashes.contains(f.path.filename().native())) {
                        remaining.pinned += f.size;
                    } else if (std::filesystem::remove(f.path, ec)) {
                        remaining.total -= f.size;
                        stats.freed += f.size;
                    }
                }
            }
            return stats;
        }

        int open_cached(const std::string &path) {
            {
                std::lock_guard lock(cache_files_mutex);
                if (auto it = pending_files.find(path); it != pending_files.end()) {
                    return ::fcntl(it->second, F_DUPFD_CLOEXEC, 0);
                }
            }
            return ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        }

        struct CacheWrite {
            std::string tmp, dst;
            uint64_t size;
            int fd;
            std::move_only_function<void(bool ok)> on_complete;

            CacheWrite(const std::string &path, uint64_t bytes, int source, std::move_only_function<void(bool ok)> done = {})
            : dst(path),
              size(bytes),
              fd(::fcntl(source, F_DUPFD_CLOEXEC, 0)),
              on_complete(std::move(done)) {}
            CacheWrite(const CacheWrite &) = delete;
            CacheWrite &operator=(const CacheWrite &) = delete;
            ~CacheWrite() {
                if (fd >= 0) {
                    if (!tmp.empty()) {
                        {
                            std::lock_guard lock(cache_files_mutex);
                            if (auto it = pending_files.find(dst); it != pending_files.end() && it->second == fd) {
                                pending_files.erase(it);
                            }
                        }
                        ::unlink(tmp.c_str());
                    }
                    ::close(fd);
                }
                if (on_complete) {
                    auto cb = std::move(on_complete);
                    cb(false);
                }
            }

            void persist() {
                bool ok = false, pinned = false;
                uint64_t limit = 0;
                {
                    std::lock_guard lock(cache_files_mutex);
                    auto it = pending_files.find(dst);
                    limit = Spool::cache_limit();
                    pinned = pinned_hashes.contains(std::filesystem::path(dst).filename().native());
                    if (it != pending_files.end() && it->second == fd && (pinned || size <= limit) && std::rename(tmp.c_str(), dst.c_str()) == 0) {
                        pending_files.erase(it);
                        tmp.clear();
                        ok = true;
                    }
                }
                // Pinned files do not consume the LRU budget. Scanning the directory after each one makes a batch quadratic.
                if (ok && !pinned) {
                    prune_audio_cache(std::filesystem::path(dst).parent_path(), limit, dst);
                }
                if (on_complete) {
                    auto cb = std::move(on_complete);
                    cb(ok);
                }
            }
        };

        class CacheWriter {
        public:
            ~CacheWriter() {
                shutdown();
            }

            void submit(std::unique_ptr<CacheWrite> write) {
                {
                    std::lock_guard lock(mutex_);
                    ensure_started();
                    queue_.push_back(std::move(write));
                }
                ready_.notify_one();
            }

            void update_cache(Spool::CacheAction action, std::move_only_function<void(Spool::CacheStats)> done) {
                {
                    std::lock_guard lock(mutex_);
                    ensure_started();
                    clear_pending_ |= action == Spool::CacheAction::clear_unpinned;
                    stats_waiters_.push_back(std::move(done));
                }
                ready_.notify_one();
            }

            void shutdown() {
                std::jthread t;
                {
                    std::lock_guard lock(mutex_);
                    for (auto &w : queue_) {
                        w->on_complete = {};
                    }
                    queue_.clear();
                    stats_waiters_.clear();
                    clear_pending_ = false;
                    t = std::move(worker_);
                }
                if (t.joinable()) {
                    t.request_stop();
                    ready_.notify_all();
                    t.join();
                }
            }

        private:
            void ensure_started() {
                if (!worker_.joinable()) {
                    worker_ = std::jthread([this](std::stop_token stop) {
                        run(stop);
                    });
                }
            }

            void run(std::stop_token stop) {
                std::vector<std::unique_ptr<CacheWrite>> batch;
                std::vector<std::move_only_function<void(Spool::CacheStats)>> stats_batch;
                for (;;) {
                    bool clear;
                    {
                        std::unique_lock lock(mutex_);
                        if (!ready_.wait(lock, stop, [this] {
                                return !queue_.empty() || !stats_waiters_.empty();
                            })) {
                            return;
                        }
                        batch.swap(queue_);
                        stats_batch.swap(stats_waiters_);
                        clear = std::exchange(clear_pending_, false);
                    }
                    // Clear before persisting any downloads queued after the request.
                    Spool::CacheStats stats;
                    if (clear) {
                        stats = prune_audio_cache(audio_cache_dir(), 0).remaining;
                    }
                    for (auto &write : batch) {
                        if (stop.stop_requested()) {
                            write->on_complete = {};
                            write.reset();
                            continue;
                        }
                        try {
                            write->persist();
                        } catch (const std::exception &e) {
                            log::warn("audio cache: {}", e.what());
                        }
                        write.reset();
                    }
                    if (!stats_batch.empty() && !stop.stop_requested()) {
                        // A pending offline download can become durable in this same batch.
                        if (!clear || !batch.empty()) {
                            stats = Spool::cache_stats();
                        }
                        for (auto &cb : stats_batch) {
                            if (stop.stop_requested()) {
                                break;
                            }
                            cb(stats);
                        }
                    }
                    batch.clear();
                    stats_batch.clear();
                }
            }

            std::mutex mutex_;
            std::condition_variable_any ready_;
            std::vector<std::unique_ptr<CacheWrite>> queue_;
            std::vector<std::move_only_function<void(Spool::CacheStats)>> stats_waiters_;
            bool clear_pending_ = false;
            std::jthread worker_;
        };

        CacheWriter &cache_writer() {
            static CacheWriter writer;
            return writer;
        }
        void drop_pending_files(bool include_pinned) {
            std::lock_guard lock(cache_files_mutex);
            if (include_pinned) {
                pending_files.clear();
            } else {
                std::erase_if(pending_files, [](const auto &kv) {
                    return !pinned_hashes.contains(std::filesystem::path(kv.first).filename().native());
                });
            }
        }
    } // namespace

    void Spool::shutdown_cache() {
        cache_writer().shutdown();
    }

    void Spool::set_cache_limit(uint64_t bytes) {
        max_cache_bytes.store(bytes, std::memory_order_relaxed);
        if (bytes == 0) {
            clear_cache();
        }
    }

    uint64_t Spool::cache_limit() {
        return max_cache_bytes.load(std::memory_order_relaxed);
    }

    std::string Spool::cache_hash(std::string_view cache_key) {
        return cache_key.empty() ? std::string{} : crypto::md5_hex(cache_key);
    }

    void Spool::set_pinned_hashes(StringHashSet hashes) {
        hashes.erase("");
        std::lock_guard lock(cache_files_mutex);
        pinned_hashes.swap(hashes);
    }

    void Spool::update_pinned_hash(std::string_view previous, const std::string &hash) {
        std::lock_guard lock(cache_files_mutex);
        if (!previous.empty()) {
            pinned_hashes.erase(previous);
        }
        pinned_hashes.insert(hash);
    }

    bool Spool::is_hash_cached(std::string_view hash) {
        if (hash.empty()) {
            return false;
        }
        const auto path = std::format("{}/audio/{}", paths::cache_dir().native(), hash);
        {
            std::lock_guard lock(cache_files_mutex);
            if (pending_files.contains(path)) {
                return true;
            }
        }
        struct stat st{};
        return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
    }

    Spool::CacheStats Spool::cache_stats() {
        std::error_code ec;
        const auto dir = paths::cache_dir() / "audio";
        if (!std::filesystem::exists(dir, ec)) {
            return {};
        }
        CacheStats out;
        for (const auto &de : std::filesystem::directory_iterator(dir, ec)) {
            if (!de.is_regular_file(ec)) {
                continue;
            }
            const auto name = de.path().filename();
            if (name.native().starts_with(".tmp.")) {
                continue;
            }
            const uint64_t sz = de.file_size(ec);
            if (!ec) {
                out.total += sz;
                if (pinned_file(name.native())) {
                    out.pinned += sz;
                }
            }
        }
        return out;
    }

    void Spool::update_cache(CacheAction action, std::move_only_function<void(CacheStats)> done) {
        if (!done) {
            return;
        }
        if (action == CacheAction::clear_unpinned) {
            drop_pending_files(false);
        }
        cache_writer().update_cache(action, std::move(done));
    }

    uint64_t Spool::clear_cache(bool include_pinned) {
        drop_pending_files(include_pinned);
        return prune_audio_cache(audio_cache_dir(), 0, {}, include_pinned).freed;
    }

    void Ranges::add(uint64_t b, uint64_t e) {
        if (b >= e) {
            return;
        }
        auto it = std::lower_bound(r_.begin(), r_.end(), b, [](const Span &s, uint64_t v) {
            return s.second < v;
        });
        auto last = it;
        for (; last != r_.end() && last->first <= e; ++last) {
            b = std::min(b, last->first), e = std::max(e, last->second);
        }
        if (it != last) {
            *it = {b, e};
            r_.erase(it + 1, last);
        } else {
            r_.insert(it, {b, e});
        }
    }

    uint64_t Ranges::available(uint64_t off) const {
        auto it = std::upper_bound(r_.begin(), r_.end(), off, [](uint64_t v, const Span &s) {
            return v < s.first;
        });
        if (it == r_.begin()) {
            return 0;
        }
        --it;
        return off < it->second ? it->second - off : 0;
    }

    Ranges::Span Ranges::gap(uint64_t from, uint64_t size) const {
        auto it = std::upper_bound(r_.begin(), r_.end(), from, [](uint64_t v, const Span &s) {
            return v < s.first;
        });
        uint64_t b = from;
        if (it != r_.begin() && std::prev(it)->second > b) {
            b = std::prev(it)->second;
        }
        if (b >= size) {
            return {size, size};
        }
        return {b, it != r_.end() ? std::min(it->first, size) : size};
    }

    uint64_t Ranges::total() const {
        uint64_t n = 0;
        for (auto [b, e] : r_) {
            n += e - b;
        }
        return n;
    }

    std::shared_ptr<Spool> Spool::file(const std::string &path) {
        std::shared_ptr<Spool> s(new Spool);
        struct stat st;
        s->fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (s->fd_ < 0 || fstat(s->fd_, &st) < 0) {
            s->error_ = std::format("{}: {}", path, std::strerror(errno));
            s->size_ = 0;
            return s;
        }
        s->size_ = static_cast<uint64_t>(st.st_size);
        s->have_.add(0, s->size_);
        s->known_size_.store(s->size_, std::memory_order_release);
        s->complete_.store(true, std::memory_order_release);
        return s;
    }

    namespace {
        std::pair<int, uint64_t> open_ready_cache(const std::string &path) {
            const int cfd = open_cached(path);
            struct stat st{};
            if (cfd < 0 || fstat(cfd, &st) != 0 || st.st_size <= 0) {
                if (cfd >= 0) {
                    ::close(cfd);
                }
                return {-1, 0};
            }
            ::futimens(cfd, nullptr);
            return {cfd, static_cast<uint64_t>(st.st_size)};
        }
    } // namespace

    std::shared_ptr<Spool> Spool::cached_file(std::string_view hash) {
        if (hash.empty()) {
            return {};
        }
        const std::string path = (audio_cache_dir() / hash).string();
        const auto [cfd, size] = open_ready_cache(path);
        if (cfd < 0) {
            return {};
        }
        std::shared_ptr<Spool> s(new Spool);
        s->cache_path_ = path;
        s->fd_ = cfd;
        s->size_ = size;
        s->have_.add(0, size);
        s->known_size_.store(size, std::memory_order_release);
        s->complete_.store(true, std::memory_order_release);
        s->cache_hit_ = true;
        return s;
    }

    std::shared_ptr<Spool> Spool::url(net::Http &http, std::string url, std::string cache_key, std::move_only_function<void(bool ok)> on_complete,
                                      std::vector<std::string> headers) {
        std::shared_ptr<Spool> s(new Spool);
        s->headers_ = std::move(headers);
        const std::string hash = cache_hash(cache_key);
        const bool persist = !hash.empty() && (cache_limit() > 0 || pinned_file(hash));
        const auto dir = persist ? audio_cache_dir() : paths::cache_dir();
        s->on_complete_ = std::move(on_complete);
        if (persist) {
            s->cache_path_ = (dir / hash).string();
            if (const auto [cfd, size] = open_ready_cache(s->cache_path_); cfd >= 0) {
                s->fd_ = cfd;
                s->size_ = size;
                s->have_.add(0, size);
                s->known_size_.store(size, std::memory_order_release);
                s->complete_.store(true, std::memory_order_release);
                s->cache_hit_ = true;
                log::debug("audio cache hit: {} ({} bytes)", cache_key, s->size_);
                if (s->on_complete_) {
                    auto cb = std::move(s->on_complete_);
                    cb(true);
                }
                return s;
            }
        }
        s->http_ = &http;
        s->url_ = std::move(url);
        s->fd_ = open_temp_spool(dir, persist, s->tmp_path_);
        if (s->fd_ < 0) {
            s->error_ = std::format("cache file: {}", std::strerror(errno));
            s->size_ = 0;
            if (s->on_complete_) {
                auto cb = std::move(s->on_complete_);
                cb(false);
            }
            return s;
        }
        std::lock_guard lk(s->m_);
        s->fetch(0);
        return s;
    }

    Spool::~Spool() {
        if (http_id_) {
            http_->cancel(http_id_);
        }
        if (fd_ >= 0) {
            ::close(fd_);
        }
        if (!tmp_path_.empty()) {
            ::unlink(tmp_path_.c_str());
        }
    }

    void Spool::fetch(uint64_t from, std::chrono::milliseconds delay) {
        if (http_id_) {
            http_->cancel(http_id_);
        }
        http_id_ = 0;
        auto [b, e] = have_.gap(from, size_);
        if (b >= e) {
            return;
        }
        start_ = pos_ = b, end_ = e;
        progressed_ = false;
        uint64_t req = ++req_;
        std::weak_ptr<Spool> w = weak_from_this();
        http_id_ =
            http_->stream({.url = url_, .from = b, .end = e >= size_ ? 0 : e, .headers = headers_, .delay = delay}, {.head =
                                                                                                                         [w, req](uint64_t off, uint64_t total) {
                                                                                                                             if (auto s = w.lock()) {
                                                                                                                                 s->on_head(req, off, total);
                                                                                                                             }
                                                                                                                         },
                                                                                                                     .data =
                                                                                                                         [w, req](uint64_t off, std::span<const std::byte> d) {
                                                                                                                             if (auto s = w.lock()) {
                                                                                                                                 s->on_data(req, off, d);
                                                                                                                             }
                                                                                                                         },
                                                                                                                     .done =
                                                                                                                         [w, req](long status, std::string err) {
                                                                                                                             if (auto s = w.lock()) {
                                                                                                                                 s->on_done(req, status, std::move(err));
                                                                                                                             }
                                                                                                                         }});
    }

    void Spool::on_head(uint64_t req, uint64_t offset, uint64_t total) {
        std::lock_guard lk(m_);
        if (total && size_ == unknown) {
            size_ = total;
            known_size_.store(total, std::memory_order_release);
        }
        if (req == req_ && offset != start_) {
            // The server ignored the Range header and sends the whole file; take it as it comes.
            no_ranges_ = true;
            start_ = pos_ = offset;
        }
        cv_.notify_all();
    }

    void Spool::on_data(uint64_t req, uint64_t offset, std::span<const std::byte> d) {
        // Bytes from a cancelled request are still the right bytes.
        for (size_t done = 0; done < d.size();) {
            ssize_t n = ::pwrite(fd_, d.data() + done, d.size() - done, static_cast<off_t>(offset + done));
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n <= 0) {
                net::Http::Id cancel_id = 0;
                std::move_only_function<void(bool)> cb;
                {
                    std::lock_guard lk(m_);
                    error_ = std::format("cache write: {}", std::strerror(errno));
                    cancel_id = std::exchange(http_id_, 0);
                    cb = std::move(on_complete_);
                    cv_.notify_all();
                }
                if (http_ && cancel_id) {
                    http_->cancel(cancel_id);
                }
                if (cb) {
                    cb(false);
                }
                return;
            }
            done += static_cast<size_t>(n);
        }
        std::unique_lock lk(m_);
        const bool new_bytes = have_.available(offset) < d.size();
        have_.add(offset, offset + d.size());
        if (req == req_) {
            progressed_ |= new_bytes;
            pos_ = offset + d.size();
        }
        if (size_ != unknown && have_.available(0) == size_) {
            if (req == req_ && !closed_ && error_.empty() && !tmp_path_.empty()) {
                return finish_cached_download(std::move(lk));
            }
            complete_.store(true, std::memory_order_release);
        }
        if (waiting_.load(std::memory_order_relaxed)) {
            cv_.notify_all();
        }
    }

    void Spool::finish_cached_download(std::unique_lock<std::mutex> lock) {
        cv_.notify_all();
        auto notify_done = [&](bool ok) {
            if (on_complete_) {
                auto cb = std::move(on_complete_);
                if (lock.owns_lock()) {
                    lock.unlock();
                }
                cb(ok);
            }
        };
        if (cache_path_.empty()) {
            return notify_done(false);
        }
        try {
            auto write = std::make_unique<CacheWrite>(cache_path_, size_, fd_, std::move(on_complete_));
            if (write->fd < 0) {
                lock.unlock();
                return;
            }
            bool over_limit = false;
            {
                std::lock_guard files(cache_files_mutex);
                if (size_ > cache_limit() && !pinned_hashes.contains(std::filesystem::path(cache_path_).filename().native())) {
                    over_limit = true;
                } else {
                    pending_files.insert_or_assign(cache_path_, write->fd);
                    write->tmp.swap(tmp_path_);
                }
            }
            // Publish the lock-free read path only after readers can also reopen the pending file.
            complete_.store(true, std::memory_order_release);
            lock.unlock();
            if (over_limit) {
                return;
            }
            cache_writer().submit(std::move(write));
        } catch (const std::exception &e) {
            log::warn("audio cache: {}", e.what());
            notify_done(false);
        }
    }

    void Spool::invalidate_cache() {
        std::string path;
        {
            std::lock_guard slk(m_);
            if (closed_ || !error_.empty()) {
                return;
            }
            path = std::exchange(cache_path_, {});
        }
        if (!path.empty()) {
            {
                std::lock_guard lock(cache_files_mutex);
                pending_files.erase(path);
            }
            ::unlink(path.c_str());
        }
    }

    void Spool::on_done(uint64_t req, long status, std::string error) {
        std::unique_lock lk(m_);
        if (req != req_ || closed_ || !error_.empty()) {
            return;
        }
        http_id_ = 0;
        if (error.empty() && pos_ == start_) {
            error = "empty response";
        }
        if (!error.empty()) {
            if (progressed_) {
                retries_ = 0;
            }
            log::warn("download at {}: {}", pos_, error);
            // Network trouble is worth retrying, after 0.5, 1 and 2 s; an answer like 403 (an expired link) is not.
            if (status >= 400 || ++retries_ > 3) {
                status_ = status;
                error_ = std::move(error);
                auto cb = std::move(on_complete_);
                cv_.notify_all();
                lk.unlock();
                if (cb) {
                    cb(false);
                }
                return;
            }
            fetch(pos_, std::chrono::milliseconds(250 << retries_));
            return;
        }
        retries_ = 0;
        if (size_ == unknown && status != 206 && start_ == 0 && end_ == unknown) {
            size_ = pos_; // a full non-range response without Content-Length ran to the end
            known_size_.store(size_, std::memory_order_release);
        }
        auto g = have_.gap(read_pos_, size_);
        if (g.first >= g.second) {
            g = have_.gap(0, size_);
        }
        if (g.first < g.second) {
            fetch(g.first);
        } else {
            log::debug("download complete: {} bytes", size_);
            if (size_ != unknown && have_.available(0) == size_) {
                if (!tmp_path_.empty() && size_ > 0) {
                    return finish_cached_download(std::move(lk));
                }
                complete_.store(true, std::memory_order_release);
            }
            if (on_complete_) {
                auto cb = std::move(on_complete_);
                cv_.notify_all();
                lk.unlock();
                cb(false);
                return;
            }
        }
        cv_.notify_all();
    }

    size_t Spool::pread_at(uint64_t off, void *buf, size_t n) {
        ssize_t r;
        do {
            r = ::pread(fd_, buf, n, static_cast<off_t>(off));
        } while (r < 0 && errno == EINTR);
        if (r < 0) {
            std::lock_guard err_lk(m_);
            if (error_.empty()) {
                error_ = std::format("cache read: {}", std::strerror(errno));
            }
            cv_.notify_all();
            return 0;
        }
        return static_cast<size_t>(r);
    }

    size_t Spool::read(uint64_t off, void *buf, size_t n) {
        if (closed_.load(std::memory_order_acquire)) {
            return 0;
        }
        if (complete_.load(std::memory_order_acquire)) {
            const uint64_t sz = known_size_.load(std::memory_order_relaxed);
            return off >= sz ? 0 : pread_at(off, buf, std::min<uint64_t>(n, sz - off));
        }
        constexpr uint64_t near = 256 << 10;
        std::unique_lock lk(m_);
        for (;;) {
            if (closed_.load(std::memory_order_relaxed) || off >= size_) {
                return 0;
            }
            if (uint64_t a = have_.available(off)) {
                lk.unlock();
                return pread_at(off, buf, std::min<uint64_t>(n, a));
            }
            if (!error_.empty()) {
                return 0;
            }
            read_pos_ = off;
            bool coming = http_id_ && pos_ <= off && off < end_ && (off < pos_ + near || no_ranges_);
            if (!coming) {
                fetch(off);
            }
            waiting_.store(true, std::memory_order_relaxed);
            cv_.wait(lk);
            waiting_.store(false, std::memory_order_relaxed);
        }
    }

    bool Spool::read_exact(uint64_t off, void *buf, size_t n) {
        auto *p = static_cast<char *>(buf);
        while (n) {
            size_t k = read(off, p, n);
            if (!k) {
                return false;
            }
            off += k, p += k, n -= k;
        }
        return true;
    }

    uint64_t Spool::size() {
        if (closed_.load(std::memory_order_acquire)) {
            return 0;
        }
        if (const uint64_t sz = known_size_.load(std::memory_order_acquire); sz != unknown) {
            return sz;
        }
        std::unique_lock lk(m_);
        cv_.wait(lk, [&] {
            return size_ != unknown || closed_.load(std::memory_order_relaxed) || !error_.empty();
        });
        return size_ == unknown || closed_.load(std::memory_order_relaxed) ? 0 : size_;
    }

    void Spool::close() {
        std::lock_guard lk(m_);
        closed_.store(true, std::memory_order_release);
        if (http_id_) {
            http_->cancel(http_id_);
        }
        http_id_ = 0;
        cv_.notify_all();
    }

    bool Spool::closed() const {
        return closed_.load(std::memory_order_acquire);
    }

    std::string Spool::error() const {
        std::lock_guard lk(m_);
        return error_;
    }

    long Spool::status() const {
        std::lock_guard lk(m_);
        return status_;
    }

    bool Spool::waiting() const {
        return waiting_.load(std::memory_order_relaxed);
    }

    bool Spool::cache_hit() const {
        std::lock_guard lk(m_);
        return cache_hit_;
    }

    bool Spool::cacheable() const {
        std::lock_guard lk(m_);
        return !cache_path_.empty();
    }

    std::pair<uint64_t, uint64_t> Spool::progress(std::vector<Ranges::Span> *partial) const {
        std::lock_guard lk(m_);
        const auto bytes = have_.total(), size = size_ == unknown ? 0 : size_;
        if (partial) {
            if (bytes && bytes < size) {
                *partial = have_.spans();
            } else {
                partial->clear();
            }
        }
        return {bytes, size};
    }

} // namespace lyren::audio
