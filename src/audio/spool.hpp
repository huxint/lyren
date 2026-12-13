#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "core/crypto.hpp"
#include "core/string_map.hpp"
#include "net/http.hpp"

namespace lyren::audio {

    // Sorted, disjoint, non-touching [begin, end) byte ranges.
    class Ranges {
    public:
        using Span = std::pair<uint64_t, uint64_t>;
        void add(uint64_t b, uint64_t e);
        uint64_t available(uint64_t off) const;       // contiguous bytes present from off
        Span gap(uint64_t from, uint64_t size) const; // first missing range in [from, size); empty if none
        uint64_t total() const;
        const std::vector<Span> &spans() const {
            return r_;
        }

    private:
        std::vector<Span> r_;
    };

    struct SpotifyCrypto {
        crypto::Aes128Key key;
        uint32_t skip = 0;
    };

    // One track's bytes in an unlinked file under the cache directory, filled by HTTP Range requests (or a local file
    // that is complete from the start) and read by the decoder thread. Reading a missing offset far from the running
    // download restarts the download there; when a request finishes, the next gap is fetched.
    class Spool : public std::enable_shared_from_this<Spool> {
    public:
        static constexpr uint64_t unknown = UINT64_MAX;

        struct CacheStats {
            uint64_t total = 0;  // total bytes in persistent audio cache (pinned + unpinned)
            uint64_t pinned = 0; // bytes used by pinned cached tracks
        };

        static void set_cache_limit(uint64_t bytes);
        static uint64_t cache_limit();
        static std::string cache_hash(std::string_view cache_key);
        static void set_pinned_hashes(StringHashSet hashes);
        static bool is_hash_cached(std::string_view hash);
        // Scans the persistent audio cache directory once and returns all non-empty cached hashes.
        static StringHashSet cached_hashes();
        static CacheStats cache_stats();
        static void query_cache_stats(std::move_only_function<void(CacheStats)> done); // runs on background cache worker
        static uint64_t cache_usage();                                                 // total bytes in persistent audio cache (pinned + unpinned)
        static uint64_t pinned_cache_usage();                                          // bytes used by pinned cached tracks
        static uint64_t clear_cache(bool include_pinned = false, CacheStats *remaining = nullptr);
        static void shutdown_cache(); // drains in-flight cache writes and drops queued callbacks before Loop exits
        static std::shared_ptr<Spool> file(const std::string &path);
        static std::shared_ptr<Spool> cached_file(std::string_view hash);
        static std::shared_ptr<Spool> url(net::Http &http, std::string url, std::string cache_key = {}, std::move_only_function<void(bool ok)> on_complete = {},
                                          std::optional<SpotifyCrypto> spotify = {});
        ~Spool();

        // Blocks until bytes at off are present. Returns 0 at the end, after close() or on failure.
        size_t read(uint64_t off, void *buf, size_t n);
        bool read_exact(uint64_t off, void *buf, size_t n);
        uint64_t size(); // blocks until known; 0 on failure

        void close(); // any thread: stops the download and wakes readers for good
        bool closed() const;
        void invalidate_cache();
        std::string error() const;
        long status() const; // HTTP status of a failed download, 0 for network errors
        bool waiting() const;
        bool cache_hit() const; // opened directly from an already-cached file on disk
        bool cacheable() const; // backed by a persistent cache path
        // Bytes present and known size. The optional snapshot contains ranges only during a partial download.
        std::pair<uint64_t, uint64_t> progress(std::vector<Ranges::Span> *partial = nullptr) const;

    private:
        Spool() = default;
        void fetch(uint64_t from, std::chrono::milliseconds delay = {});
        void on_head(uint64_t req, uint64_t offset, uint64_t total);
        void on_data(uint64_t req, uint64_t offset, std::span<const std::byte> d);
        void on_done(uint64_t req, long status, std::string error);
        void finish_cached_download(std::unique_lock<std::mutex> lock);

        int fd_ = -1;
        net::Http *http_ = nullptr;
        std::string url_;
        std::optional<SpotifyCrypto> spotify_;
        std::string tmp_path_, cache_path_;
        mutable std::mutex m_;
        std::condition_variable cv_;
        Ranges have_;
        uint64_t size_ = unknown;
        bool closed_ = false, no_ranges_ = false, progressed_ = false, cache_hit_ = false;
        std::atomic<bool> waiting_{false};
        std::string error_;
        net::Http::Id http_id_ = 0; // running request, numbered req_
        uint64_t req_ = 0;
        uint64_t start_ = 0, pos_ = 0, end_ = 0; // its first byte, next byte, end
        uint64_t read_pos_ = 0;
        int retries_ = 0;
        long status_ = 0;
        bool pinned_ = false;
        std::move_only_function<void(bool ok)> on_complete_;
    };

    // Single-threaded 16 KiB read-ahead window over a Spool to avoid per-packet mutex locks and pread() syscalls.
    class BufferedSpool {
    public:
        static constexpr size_t window_size = 16u << 10;

        explicit BufferedSpool(Spool &s) noexcept
        : spool_(s) {}

        uint64_t size() const {
            return spool_.size();
        }

        size_t read(uint64_t off, void *dst, size_t n) {
            if (n == 0) {
                return 0;
            }
            if (off >= buf_off_ && off < buf_off_ + buf_len_) {
                const size_t take = std::min(n, static_cast<size_t>((buf_off_ + buf_len_) - off));
                std::memcpy(dst, buf_.get() + (off - buf_off_), take);
                return take;
            }
            if (n >= window_size) {
                return spool_.read(off, dst, n);
            }
            if (!buf_) {
                buf_ = std::make_unique_for_overwrite<uint8_t[]>(window_size);
            }
            const size_t got = spool_.read(off, buf_.get(), window_size);
            buf_off_ = off;
            buf_len_ = got;
            const size_t take = std::min(n, got);
            if (take > 0) {
                std::memcpy(dst, buf_.get(), take);
            }
            return take;
        }

        bool read_exact(uint64_t off, void *dst, size_t n) {
            auto *p = static_cast<uint8_t *>(dst);
            while (n > 0) {
                const size_t k = read(off, p, n);
                if (k == 0) {
                    return false;
                }
                off += k, p += k, n -= k;
            }
            return true;
        }

    private:
        Spool &spool_;
        std::unique_ptr<uint8_t[]> buf_;
        uint64_t buf_off_ = 0;
        size_t buf_len_ = 0;
    };

    // Sequential cursor over a Spool for C decoder read/seek/tell callbacks.
    struct SpoolCursor {
        Spool &spool;
        uint64_t pos = 0;
        BufferedSpool reader{spool};

        explicit SpoolCursor(Spool &s) noexcept
        : spool(s),
          reader(s) {}

        size_t read(void *buf, size_t n) {
            const size_t got = reader.read(pos, buf, n);
            pos += got;
            return got;
        }
        int64_t seek(int64_t off, int whence) {
            const auto size = static_cast<int64_t>(spool.size());
            const int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? static_cast<int64_t>(pos) : whence == SEEK_END ? size : -1;
            if (base < 0 || off < -base || off > size - base) {
                return -1;
            }
            pos = static_cast<uint64_t>(base + off);
            return static_cast<int64_t>(pos);
        }
        uint64_t size() const {
            return spool.size();
        }
        bool eof() const {
            return pos >= spool.size();
        }
    };

} // namespace lyren::audio
