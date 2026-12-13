#include "audio/spool.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <numeric>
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
        auto pinned_hashes = std::make_shared<const StringHashSet>();

        std::shared_ptr<const StringHashSet> pinned_snapshot() {
            std::lock_guard lock(cache_files_mutex);
            return pinned_hashes;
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
            const auto pinned = pinned_snapshot();
            std::error_code ec;
            struct Entry {
                std::filesystem::file_time_type mtime;
                uint64_t size;
                std::filesystem::path path;
                bool is_pinned;
            };
            std::vector<Entry> files;
            uint64_t evictable_total = 0;
            uint64_t pinned_total = 0;
            const auto now = std::filesystem::file_time_type::clock::now();
            for (const auto &de : std::filesystem::directory_iterator(dir, ec)) {
                if (!de.is_regular_file(ec)) {
                    continue;
                }
                const auto name = de.path().filename().string();
                const auto mtime = de.last_write_time(ec);
                if (name.starts_with(".tmp.")) {
                    if (!ec && now - mtime > std::chrono::hours(1)) {
                        std::filesystem::remove(de.path(), ec);
                    }
                    continue;
                }
                const uint64_t sz = de.file_size(ec);
                if (ec) {
                    continue;
                }
                const bool is_pinned = pinned->contains(name);
                if (is_pinned) {
                    pinned_total += sz;
                    if (!include_pinned) {
                        continue;
                    }
                }
                evictable_total += sz;
                if (de.path() != keep) {
                    files.push_back({mtime, sz, de.path(), is_pinned});
                }
            }
            uint64_t freed = 0;
            if (evictable_total > limit) {
                std::ranges::sort(files, {}, &Entry::mtime);
                const uint64_t kept_size = evictable_total - std::accumulate(files.begin(), files.end(), uint64_t{0}, [](uint64_t a, const Entry &e) {
                                               return a + e.size;
                                           });
                const uint64_t target = std::max(keep.empty() ? uint64_t{0} : kept_size, limit * 7 / 8);
                for (const auto &f : files) {
                    if (evictable_total <= target) {
                        break;
                    }
                    if (std::filesystem::remove(f.path, ec)) {
                        evictable_total -= std::min(evictable_total, f.size);
                        if (f.is_pinned) {
                            pinned_total -= std::min(pinned_total, f.size);
                        }
                        freed += f.size;
                    }
                }
            }
            const uint64_t total = include_pinned ? evictable_total : (evictable_total + pinned_total);
            return {.freed = freed, .remaining = {.total = total, .pinned = pinned_total}};
        }

        // Spotify encrypts every audio file with AES-128-CTR from a fixed IV. Counter mode can start at any
        // byte, so a seek only needs the counter for the block holding that byte.
        void spotify_xcrypt(const crypto::Aes128Key &key, uint64_t offset, std::span<std::byte> data) {
            std::array<unsigned char, 16> counter{
                0x72, 0xe0, 0x67, 0xfb, 0xdd, 0xcb, 0xcf, 0x77, 0xeb, 0xe8, 0xbc, 0x64, 0x3f, 0x63, 0x0d, 0x93,
            };
            uint64_t carry = offset / 16;
            for (size_t i = counter.size(); i > 0; --i) {
                carry += counter[i - 1];
                counter[i - 1] = static_cast<unsigned char>(carry & 0xff);
                carry >>= 8;
            }
            std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx{EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free};
            if (!ctx || EVP_EncryptInit_ex(ctx.get(), EVP_aes_128_ctr(), nullptr, key.data(), counter.data()) != 1) {
                log::error("Spotify audio cipher could not start at offset {}", offset);
                return;
            }
            std::array<unsigned char, 16> skipped{};
            int written = 0;
            if (const size_t prefix = offset % 16; prefix > 0 && EVP_EncryptUpdate(ctx.get(), skipped.data(), &written, skipped.data(), static_cast<int>(prefix)) != 1) {
                log::error("Spotify audio cipher could not skip {} bytes", prefix);
                return;
            }
            while (!data.empty()) {
                const size_t length = std::min(data.size(), static_cast<size_t>(INT_MAX));
                auto *buffer = reinterpret_cast<unsigned char *>(data.data());
                if (EVP_EncryptUpdate(ctx.get(), buffer, &written, buffer, static_cast<int>(length)) != 1 || written != static_cast<int>(length)) {
                    log::error("Spotify audio cipher could not decrypt {} bytes", length);
                    return;
                }
                data = data.subspan(length);
            }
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
            bool pinned = false;
            std::move_only_function<void(bool ok)> on_complete;

            CacheWrite(const std::string &path, uint64_t bytes, int source, bool is_pinned, std::move_only_function<void(bool ok)> done = {})
            : dst(path),
              size(bytes),
              fd(::fcntl(source, F_DUPFD_CLOEXEC, 0)),
              pinned(is_pinned),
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
                bool ok = false;
                uint64_t limit = 0;
                {
                    std::lock_guard lock(cache_files_mutex);
                    auto it = pending_files.find(dst);
                    limit = Spool::cache_limit();
                    const bool keep_pinned = pinned || pinned_hashes->contains(std::filesystem::path(dst).filename().string());
                    if (it != pending_files.end() && it->second == fd && (keep_pinned || size <= limit) && std::rename(tmp.c_str(), dst.c_str()) == 0) {
                        pending_files.erase(it);
                        tmp.clear();
                        ok = true;
                    }
                }
                if (ok) {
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

            void query_stats(std::move_only_function<void(Spool::CacheStats)> done) {
                if (!done) {
                    return;
                }
                {
                    std::lock_guard lock(mutex_);
                    ensure_started();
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
                    {
                        std::unique_lock lock(mutex_);
                        if (!ready_.wait(lock, stop, [this] {
                                return !queue_.empty() || !stats_waiters_.empty();
                            })) {
                            return;
                        }
                        batch.swap(queue_);
                        stats_batch.swap(stats_waiters_);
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
                    batch.clear();
                    if (!stats_batch.empty() && !stop.stop_requested()) {
                        const Spool::CacheStats stats = Spool::cache_stats();
                        for (auto &cb : stats_batch) {
                            if (stop.stop_requested()) {
                                break;
                            }
                            cb(stats);
                        }
                    }
                    stats_batch.clear();
                }
            }

            std::mutex mutex_;
            std::condition_variable_any ready_;
            std::vector<std::unique_ptr<CacheWrite>> queue_;
            std::vector<std::move_only_function<void(Spool::CacheStats)>> stats_waiters_;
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
                    return !pinned_hashes->contains(std::filesystem::path(kv.first).filename().string());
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
            drop_pending_files(false);
            prune_audio_cache(audio_cache_dir(), 0);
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
        auto next = std::make_shared<const StringHashSet>(std::move(hashes));
        std::lock_guard lock(cache_files_mutex);
        pinned_hashes.swap(next);
    }

    bool Spool::is_hash_cached(std::string_view hash) {
        if (hash.empty()) {
            return false;
        }
        const auto path = paths::cache_dir() / "audio" / hash;
        {
            std::lock_guard lock(cache_files_mutex);
            if (pending_files.contains(path.string())) {
                return true;
            }
        }
        struct stat st{};
        return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
    }

    StringHashSet Spool::cached_hashes() {
        StringHashSet out;
        const auto dir = paths::cache_dir() / "audio";
        {
            std::lock_guard lock(cache_files_mutex);
            for (const auto &[path, _] : pending_files) {
                auto name = std::filesystem::path(path).filename().string();
                if (!name.empty()) {
                    out.insert(std::move(name));
                }
            }
        }
        std::error_code ec;
        for (const auto &de : std::filesystem::directory_iterator(dir, ec)) {
            if (!de.is_regular_file(ec)) {
                continue;
            }
            const auto name = de.path().filename().string();
            if (!name.starts_with(".tmp.") && de.file_size(ec) > 0 && !ec) {
                out.insert(name);
            }
        }
        return out;
    }

    Spool::CacheStats Spool::cache_stats() {
        const auto pinned = pinned_snapshot();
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
            const auto name = de.path().filename().string();
            if (name.starts_with(".tmp.")) {
                continue;
            }
            const uint64_t sz = de.file_size(ec);
            if (!ec) {
                out.total += sz;
                if (pinned->contains(name)) {
                    out.pinned += sz;
                }
            }
        }
        return out;
    }

    void Spool::query_cache_stats(std::move_only_function<void(CacheStats)> done) {
        cache_writer().query_stats(std::move(done));
    }

    uint64_t Spool::cache_usage() {
        return cache_stats().total;
    }

    uint64_t Spool::pinned_cache_usage() {
        const auto pinned = pinned_snapshot();
        if (pinned->empty()) {
            return 0;
        }
        std::error_code ec;
        const auto dir = paths::cache_dir() / "audio";
        if (!std::filesystem::exists(dir, ec)) {
            return 0;
        }
        uint64_t total = 0;
        for (const auto &h : *pinned) {
            const uint64_t sz = std::filesystem::file_size(dir / h, ec);
            if (!ec) {
                total += sz;
            }
            ec.clear();
        }
        return total;
    }

    uint64_t Spool::clear_cache(bool include_pinned, CacheStats *remaining) {
        drop_pending_files(include_pinned);
        const auto res = prune_audio_cache(audio_cache_dir(), 0, {}, include_pinned);
        if (remaining) {
            *remaining = res.remaining;
        }
        return res.freed;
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
        r_.insert(r_.erase(it, last), {b, e});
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
        s->cache_hit_ = true;
        return s;
    }

    std::shared_ptr<Spool> Spool::url(net::Http &http, std::string url, std::string cache_key, std::move_only_function<void(bool ok)> on_complete,
                                      std::optional<SpotifyCrypto> spotify) {
        std::shared_ptr<Spool> s(new Spool);
        s->spotify_ = std::move(spotify);
        const std::string hash = cache_hash(cache_key);
        const bool pinned = !hash.empty() && pinned_snapshot()->contains(hash);
        const uint64_t limit = cache_limit();
        const bool persist = !hash.empty() && (pinned || limit > 0);
        const auto dir = persist ? audio_cache_dir() : paths::cache_dir();
        s->pinned_ = pinned;
        s->on_complete_ = std::move(on_complete);
        if (persist) {
            s->cache_path_ = (dir / hash).string();
            if (const auto [cfd, size] = open_ready_cache(s->cache_path_); cfd >= 0) {
                s->fd_ = cfd;
                s->size_ = size;
                s->have_.add(0, size);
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
        http_id_ = http_->stream({.url = url_, .from = b, .end = e >= size_ ? 0 : e, .delay = delay}, {.head =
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
            if (!closed_ && error_.empty() && !tmp_path_.empty() && size_ != unknown && have_.available(0) == size_) {
                return finish_cached_download(std::move(lk));
            }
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
        const bool keep_pinned = pinned_ || (!cache_path_.empty() && pinned_snapshot()->contains(std::filesystem::path(cache_path_).filename().string()));
        if (cache_path_.empty() || (!keep_pinned && size_ > cache_limit())) {
            return notify_done(false);
        }
        try {
            auto write = std::make_unique<CacheWrite>(cache_path_, size_, fd_, keep_pinned, std::move(on_complete_));
            if (write->fd < 0) {
                lock.unlock();
                return;
            }
            bool over_limit = false;
            {
                // A reader that sees the last byte can immediately reopen the finished download.
                std::lock_guard files(cache_files_mutex);
                if (!keep_pinned && size_ > cache_limit()) {
                    over_limit = true;
                } else {
                    pending_files.insert_or_assign(cache_path_, write->fd);
                    write->tmp.swap(tmp_path_);
                }
            }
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
        }
        auto g = have_.gap(read_pos_, size_);
        if (g.first >= g.second) {
            g = have_.gap(0, size_);
        }
        if (g.first < g.second) {
            fetch(g.first);
        } else {
            log::debug("download complete: {} bytes", size_);
            if (!tmp_path_.empty() && error_.empty() && size_ > 0 && size_ != unknown && have_.available(0) == size_) {
                return finish_cached_download(std::move(lk));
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

    size_t Spool::read(uint64_t off, void *buf, size_t n) {
        constexpr uint64_t near = 256 << 10;
        const uint64_t skip = spotify_ ? spotify_->skip : 0;
        std::unique_lock lk(m_);
        for (;;) {
            if (closed_ || (size_ != unknown && (size_ <= skip || off >= size_ - skip))) {
                return 0;
            }
            const uint64_t actual = off + skip;
            if (uint64_t a = have_.available(actual)) {
                lk.unlock();
                ssize_t r;
                do {
                    r = ::pread(fd_, buf, std::min<uint64_t>(n, a), static_cast<off_t>(actual));
                } while (r < 0 && errno == EINTR);
                if (r < 0) {
                    std::lock_guard err_lk(m_);
                    if (error_.empty()) {
                        error_ = std::format("cache read: {}", std::strerror(errno));
                    }
                    cv_.notify_all();
                    return 0;
                }
                if (spotify_ && r > 0) {
                    spotify_xcrypt(spotify_->key, actual, std::span<std::byte>(static_cast<std::byte *>(buf), static_cast<size_t>(r)));
                }
                return static_cast<size_t>(r);
            }
            if (!error_.empty()) {
                return 0;
            }
            read_pos_ = actual;
            bool coming = http_id_ && pos_ <= actual && actual < end_ && (actual < pos_ + near || no_ranges_);
            if (!coming) {
                fetch(actual);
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
        std::unique_lock lk(m_);
        cv_.wait(lk, [&] {
            return size_ != unknown || closed_ || !error_.empty();
        });
        if (size_ == unknown || closed_) {
            return 0;
        }
        const uint64_t skip = spotify_ ? spotify_->skip : 0;
        return size_ > skip ? size_ - skip : 0;
    }

    void Spool::close() {
        std::lock_guard lk(m_);
        closed_ = true;
        if (http_id_) {
            http_->cancel(http_id_);
        }
        http_id_ = 0;
        cv_.notify_all();
    }

    bool Spool::closed() const {
        std::lock_guard lk(m_);
        return closed_;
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
