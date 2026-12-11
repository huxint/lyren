#include "net/http.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <string_view>
#include <utility>

#include "core/log.hpp"
#include "core/string_map.hpp"

namespace lyren::net {

    namespace {

        using CookieFields = std::array<std::string_view, 7>;

        CookieFields cookie_fields(std::string_view entry) {
            if (entry.starts_with("#HttpOnly_")) {
                entry.remove_prefix(10);
            }
            CookieFields fields{};
            for (size_t i = 0; i < 6; ++i) {
                auto tab = entry.find('\t');
                if (tab == entry.npos) {
                    return {};
                }
                fields[i] = entry.substr(0, tab);
                entry.remove_prefix(tab + 1);
            }
            fields.back() = entry;
            return fields;
        }

        std::string cookie_key(std::string_view entry) {
            const auto f = cookie_fields(entry);
            std::string key;
            key.reserve(f[0].size() + f[1].size() + f[2].size() + f[5].size() + 3);
            for (unsigned char c : f[0]) {
                key.push_back(static_cast<char>(ascii_fold(c)));
            }
            key.push_back('\t');
            key.append(f[1]);
            key.push_back('\t');
            key.append(f[2]);
            key.push_back('\t');
            key.append(f[5]);
            return key;
        }

        bool matches(const CookieFields &fields, std::string_view host, std::string_view path, bool secure, int64_t now) {
            auto domain = fields[0], cookie_path = fields[2];
            domain.remove_prefix(domain.starts_with('.'));
            if (domain.empty() || cookie_path.empty()) {
                return false;
            }
            if (!std::ranges::ends_with(host, domain, {}, ascii_fold, ascii_fold) ||
                (host.size() != domain.size() && (fields[1] != "TRUE" || host[host.size() - domain.size() - 1] != '.'))) {
                return false;
            }
            if (!path.starts_with(cookie_path) || (path.size() != cookie_path.size() && !cookie_path.ends_with('/') && path[cookie_path.size()] != '/')) {
                return false;
            }
            int64_t expires = 0;
            std::from_chars(fields[4].data(), fields[4].data() + fields[4].size(), expires);
            return (!expires || expires > now) && (secure || fields[3] != "TRUE");
        }

    } // namespace

    CookieJar CookieJar::from_netscape(std::string_view text) {
        CURL *curl = curl_easy_init();
        curl_easy_setopt(curl, CURLOPT_COOKIEFILE, "");
        while (!text.empty()) {
            size_t end = std::min(text.find('\n'), text.size());
            std::string line(text.substr(0, end));
            curl_easy_setopt(curl, CURLOPT_COOKIELIST, line.c_str());
            text.remove_prefix(std::min(end + 1, text.size()));
        }
        curl_slist *cookies = nullptr;
        curl_easy_getinfo(curl, CURLINFO_COOKIELIST, &cookies);
        CookieJar jar;
        for (auto *entry = cookies; entry; entry = entry->next) {
            jar.entries_.emplace_back(entry->data);
        }
        curl_slist_free_all(cookies);
        curl_easy_cleanup(curl);
        return jar;
    }

    std::string CookieJar::netscape() const {
        std::string text;
        size_t size = 0;
        for (const auto &entry : entries_) {
            size += entry.size() + 1;
        }
        text.reserve(size);
        for (const auto &entry : entries_) {
            text += entry;
            text += '\n';
        }
        return text;
    }

    std::string CookieJar::header(std::string_view host, std::string_view path, bool secure) const {
        struct Cookie {
            std::string_view name, value;
            size_t path_size;
        };
        std::vector<Cookie> cookies;
        cookies.reserve(entries_.size());
        size_t size = 0;
        const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        for (const auto &entry : entries_) {
            auto fields = cookie_fields(entry);
            if (matches(fields, host, path, secure, now)) {
                cookies.push_back({fields[5], fields[6], fields[2].size()});
                size += fields[5].size() + fields[6].size() + 3;
            }
        }
        std::stable_sort(cookies.begin(), cookies.end(), [](const auto &a, const auto &b) {
            return a.path_size > b.path_size;
        });
        std::string header;
        header.reserve(size);
        for (const auto &cookie : cookies) {
            if (!header.empty()) {
                header += "; ";
            }
            header += cookie.name;
            header += '=';
            header += cookie.value;
        }
        return header;
    }

    std::string CookieJar::get(std::string_view name, std::string_view host, std::string_view path) const {
        std::string_view value;
        size_t domain_size = 0, path_size = 0;
        bool best_host_only = false;
        const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        for (const auto &entry : entries_) {
            auto fields = cookie_fields(entry);
            if (fields[5] != name || !matches(fields, host, path, true, now)) {
                continue;
            }
            auto d = fields[0];
            d.remove_prefix(d.starts_with('.'));
            const bool host_only = fields[1] != "TRUE";
            const auto rank = std::tuple(fields[2].size(), d.size(), host_only);
            const auto best = std::tuple(path_size, domain_size, best_host_only);
            if (rank >= best) {
                value = fields[6];
                domain_size = d.size();
                path_size = fields[2].size();
                best_host_only = host_only;
            }
        }
        return std::string(value);
    }

    void CookieJar::merge(const CookieJar &before, const CookieJar &after) {
        if (before.entries_ == after.entries_) {
            return;
        }
        StringHashMap<std::string_view> prev;
        prev.reserve(before.entries_.size());
        for (const auto &entry : before.entries_) {
            prev.emplace(cookie_key(entry), entry);
        }
        StringHashSet next_keys;
        next_keys.reserve(after.entries_.size());
        for (const auto &entry : after.entries_) {
            next_keys.insert(cookie_key(entry));
        }
        // Remove cookies that existed before this request and were cleared by the response.
        std::erase_if(entries_, [&](const std::string &entry) {
            const std::string key = cookie_key(entry);
            return prev.contains(key) && !next_keys.contains(key);
        });
        StringHashMap<size_t> index;
        index.reserve(entries_.size() + after.entries_.size());
        for (size_t i = 0; i < entries_.size(); ++i) {
            index.emplace(cookie_key(entries_[i]), i);
        }
        // Apply cookies added or updated by this response without clobbering sibling concurrent updates.
        for (const auto &entry : after.entries_) {
            const std::string key = cookie_key(entry);
            if (auto it = prev.find(key); it != prev.end() && it->second == entry) {
                continue;
            }
            if (auto existing = index.find(key); existing != index.end()) {
                entries_[existing->second] = entry;
            } else {
                index.emplace(key, entries_.size());
                entries_.push_back(entry);
            }
        }
    }

    struct Http::Transfer {
        Id id = 0;
        CURL *easy = nullptr;
        curl_slist *headers = nullptr;
        Stream cb;
        std::move_only_function<void(Response)> done; // whole-body request
        Response resp;
        std::string url;
        std::vector<std::string> req_headers;
        std::string method;
        std::optional<CookieJar> req_cookies;
        std::string post;
        uint64_t from = 0, req_end = 0, offset = 0, total = 0, at = 0, range_end = 0;
        size_t max_bytes = 32u << 20;
        bool follow_redirects = true, has_body = false;
        bool started = false, reserved = false, keep_cookies = false, has_range = false, range_error = false;
        std::chrono::steady_clock::time_point due;
        std::array<char, CURL_ERROR_SIZE> error{};

        ~Transfer() {
            if (easy) {
                curl_easy_cleanup(easy);
            }
            curl_slist_free_all(headers);
        }
    };

    static bool has_key(std::string_view line, std::string_view key) {
        return std::ranges::starts_with(line, key, {}, ascii_fold, ascii_fold);
    }

    // Keep cookies from the whole redirect chain; Location belongs to the final response.
    static size_t on_header(char *p, size_t, size_t n, void *ud) {
        auto *t = static_cast<Http::Transfer *>(ud);
        std::string_view line(p, n);
        if (line.starts_with("HTTP/")) {
            t->offset = t->total = t->range_end = 0;
            t->has_range = t->range_error = false;
            t->resp.location.clear();
            t->resp.verification = Verification::none;
        } else if (t->done && has_key(line, "set-cookie:")) {
            t->resp.cookies.emplace_back(trim(line.substr(11)));
        } else if (t->done && has_key(line, "location:")) {
            t->resp.location = trim(line.substr(9));
        } else if (t->done && (has_key(line, "bdturing-verify:") || has_key(line, "x-tt-verify-passport-decision:"))) {
            auto value = line.substr(line.find(':') + 1);
            if (!trim(value).empty()) {
                t->resp.verification = has_key(line, "bdturing-verify:") ? Verification::captcha : Verification::passport;
            }
        } else if (has_key(line, "content-range:")) {
            // content-range: bytes FROM-TO/TOTAL (or /*)
            t->has_range = false;
            auto v = trim(line.substr(14));
            if (has_key(v, "bytes ")) {
                v.remove_prefix(6);
                const auto dash = v.find('-'), slash = v.find('/', dash);
                uint64_t from = 0, to = 0, total = 0;
                if (dash != v.npos && slash != v.npos) {
                    const auto r1 = std::from_chars(v.data(), v.data() + dash, from);
                    const auto r2 = std::from_chars(v.data() + dash + 1, v.data() + slash, to);
                    const auto tail = v.substr(slash + 1);
                    bool total_ok = tail == "*";
                    if (!total_ok) {
                        const auto r3 = std::from_chars(tail.data(), tail.data() + tail.size(), total);
                        total_ok = r3.ec == std::errc{} && r3.ptr == tail.data() + tail.size() && total > to;
                    }
                    if (r1.ec == std::errc{} && r1.ptr == v.data() + dash && r2.ec == std::errc{} && r2.ptr == v.data() + slash && from == t->from && from <= to &&
                        to != UINT64_MAX && total_ok) {
                        t->offset = from;
                        t->total = total;
                        t->range_end = to + 1;
                        t->has_range = true;
                    }
                }
            }
        }
        return n;
    }

    static size_t on_write(char *p, size_t, size_t n, void *ud) {
        auto *t = static_cast<Http::Transfer *>(ud);
        if (t->done) {
            if (!t->reserved) {
                t->reserved = true;
                curl_off_t len = -1;
                if (curl_easy_getinfo(t->easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &len) == CURLE_OK && len > 0) {
                    t->resp.body.reserve(std::min<size_t>(static_cast<size_t>(len), t->max_bytes));
                }
            }
            if (n > t->max_bytes || t->resp.body.size() > t->max_bytes - n) {
                constexpr std::string_view msg = "Maximum file size exceeded";
                std::ranges::copy(msg, t->error.data());
                t->error[msg.size()] = '\0';
                return 0;
            }
            t->resp.body.append(p, n);
            return n;
        }
        if (!t->started) {
            t->started = true;
            long status = 0;
            curl_easy_getinfo(t->easy, CURLINFO_RESPONSE_CODE, &status);
            if (status == 206 && !t->has_range) {
                t->range_error = true;
                return 0;
            }
            if (status != 206) {
                t->has_range = false;
                curl_off_t len = -1;
                curl_easy_getinfo(t->easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &len);
                t->offset = 0;
                t->total = len > 0 ? static_cast<uint64_t>(len) : 0;
            }
            t->at = t->offset;
            t->cb.head(t->offset, t->total);
        }
        if (t->has_range && n > t->range_end - t->at) {
            t->range_error = true;
            return 0;
        }
        t->cb.data(t->at, {reinterpret_cast<const std::byte *>(p), n});
        t->at += n;
        return n;
    }

    Http::Http() {
        static const bool curl_inited = [] {
            curl_global_init(CURL_GLOBAL_DEFAULT);
            return true;
        }();
        static_cast<void>(curl_inited);
        multi_ = curl_multi_init();
        thread_ = std::thread([this] {
            run();
        });
    }

    Http::~Http() {
        quit_.store(true, std::memory_order_release);
        curl_multi_wakeup(multi_);
        thread_.join();
        for (auto &[id, t] : live_) {
            curl_multi_remove_handle(multi_, t->easy);
        }
        live_.clear();
        for (auto &pool : easy_pool_) {
            for (void *e : pool) {
                curl_easy_cleanup(static_cast<CURL *>(e));
            }
            pool.clear();
        }
        curl_multi_cleanup(multi_);
    }

    void *Http::acquire_easy(bool with_cookies) {
        auto &pool = easy_pool_[with_cookies ? 1 : 0];
        if (!pool.empty()) {
            void *e = pool.back();
            pool.pop_back();
            return e;
        }
        return curl_easy_init();
    }

    void Http::recycle_easy(void *easy, bool with_cookies) {
        if (!easy) {
            return;
        }
        auto *e = static_cast<CURL *>(easy);
        auto &pool = easy_pool_[with_cookies ? 1 : 0];
        if (pool.size() < 8) {
            if (with_cookies) {
                curl_easy_setopt(e, CURLOPT_COOKIELIST, "ALL");
            }
            curl_easy_reset(e);
            pool.push_back(e);
        } else {
            curl_easy_cleanup(e);
        }
    }

    void Http::prepare(Transfer &t) {
        CURL *e = t.easy;
        curl_easy_setopt(e, CURLOPT_URL, t.url.c_str());
        curl_easy_setopt(e, CURLOPT_PRIVATE, &t);
        curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, t.done ? (t.follow_redirects ? 1L : 0L) : 1L);
        curl_easy_setopt(e, CURLOPT_MAXREDIRS, 5L);
        curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, 10L);
        // A stalled connection fails instead of hanging; callers retry.
        curl_easy_setopt(e, CURLOPT_LOW_SPEED_LIMIT, 1024L);
        curl_easy_setopt(e, CURLOPT_LOW_SPEED_TIME, 15L);
        curl_easy_setopt(e, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(e, CURLOPT_USERAGENT, "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 Safari/537.36");
        curl_easy_setopt(e, CURLOPT_ERRORBUFFER, t.error.data());
        curl_easy_setopt(e, CURLOPT_HEADERFUNCTION, on_header);
        curl_easy_setopt(e, CURLOPT_HEADERDATA, &t);
        curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_write);
        curl_easy_setopt(e, CURLOPT_WRITEDATA, &t);
        for (const auto &h : t.req_headers) {
            t.headers = curl_slist_append(t.headers, h.c_str());
        }
        curl_easy_setopt(e, CURLOPT_HTTPHEADER, t.headers);
        if (t.done) {
            if (t.req_cookies) {
                curl_easy_setopt(e, CURLOPT_COOKIEFILE, "");
                for (const auto &cookie : t.req_cookies->entries_) {
                    curl_easy_setopt(e, CURLOPT_COOKIELIST, cookie.c_str());
                }
            }
            curl_easy_setopt(e, CURLOPT_ACCEPT_ENCODING, "");
            curl_easy_setopt(e, CURLOPT_TIMEOUT, 30L);
            curl_easy_setopt(e, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(t.max_bytes));
            if (t.has_body) {
                curl_easy_setopt(e, CURLOPT_POSTFIELDSIZE, static_cast<long>(t.post.size()));
                curl_easy_setopt(e, CURLOPT_POSTFIELDS, t.post.c_str());
            }
            if (!t.method.empty()) {
                curl_easy_setopt(e, CURLOPT_CUSTOMREQUEST, t.method.c_str());
            }
        } else {
            curl_easy_setopt(e, CURLOPT_FAILONERROR, 1L);
            curl_easy_setopt(e, CURLOPT_BUFFERSIZE, static_cast<long>(256u << 10));
            std::string range = std::to_string(t.from) + '-';
            if (t.req_end) {
                range += std::to_string(t.req_end - 1);
            }
            curl_easy_setopt(e, CURLOPT_RANGE, range.c_str());
        }
    }

    Http::Id Http::stream(Get get, Stream cb) {
        auto t = std::make_unique<Transfer>();
        t->cb = std::move(cb);
        t->url = std::move(get.url);
        t->req_headers = std::move(get.headers);
        t->from = get.from;
        t->req_end = get.end;
        log::debug("http: GET {} range {}-{}", std::string_view(t->url).substr(0, t->url.find('?')), t->from, t->req_end ? std::to_string(t->req_end - 1) : std::string{});
        return add(std::move(t), get.delay);
    }

    Http::Id Http::request(Request req, std::move_only_function<void(Response)> done) {
        auto t = std::make_unique<Transfer>();
        t->done = std::move(done);
        t->url = std::move(req.url);
        t->req_headers = std::move(req.headers);
        t->follow_redirects = req.follow_redirects;
        t->max_bytes = req.max_bytes;
        if (req.cookie_jar) {
            t->keep_cookies = true;
            t->req_cookies = std::move(*req.cookie_jar);
        }
        if (req.body) {
            t->has_body = true;
            t->post = std::move(*req.body);
        }
        t->method = std::move(req.method);
        log::debug("http: {} {}", t->method.empty() ? (t->has_body ? "POST" : "GET") : t->method, std::string_view(t->url).substr(0, t->url.find('?')));
        return add(std::move(t), {});
    }

    Http::Id Http::add(std::unique_ptr<Transfer> t, std::chrono::milliseconds delay) {
        t->due = std::chrono::steady_clock::now() + delay;
        Id id;
        {
            std::lock_guard lk(m_);
            id = t->id = next_++;
            adds_.push_back(std::move(t));
            pending_.store(true, std::memory_order_release);
        }
        curl_multi_wakeup(multi_);
        return id;
    }

    void Http::cancel(Id id) {
        {
            std::lock_guard lk(m_);
            cancels_.push_back(id);
            pending_.store(true, std::memory_order_release);
        }
        curl_multi_wakeup(multi_);
    }

    // Returns how long the next delayed request still waits.
    std::chrono::milliseconds Http::apply() {
        const auto now = std::chrono::steady_clock::now();
        // Curl supplies transfer deadlines; idle waits end when add(), cancel() or shutdown wakes the poll.
        auto wait = std::chrono::milliseconds(std::numeric_limits<int>::max());
        if (!pending_.exchange(false, std::memory_order_acq_rel) && now < next_due_) {
            if (next_due_ != std::chrono::steady_clock::time_point::max()) {
                wait = std::chrono::ceil<std::chrono::milliseconds>(next_due_ - now);
            }
            return wait;
        }
        std::vector<std::unique_ptr<Transfer>> due, dropped;
        std::vector<Id> cancels;
        next_due_ = std::chrono::steady_clock::time_point::max();
        {
            std::lock_guard lk(m_);
            cancels.swap(cancels_);
            if (!cancels.empty() && !adds_.empty()) {
                size_t keep = 0;
                for (size_t i = 0; i < adds_.size(); ++i) {
                    if (std::ranges::contains(cancels, adds_[i]->id)) {
                        dropped.push_back(std::move(adds_[i]));
                    } else {
                        if (keep != i) {
                            adds_[keep] = std::move(adds_[i]);
                        }
                        ++keep;
                    }
                }
                adds_.resize(keep);
            }
            size_t keep = 0;
            for (size_t i = 0; i < adds_.size(); ++i) {
                if (adds_[i]->due <= now) {
                    due.push_back(std::move(adds_[i]));
                } else {
                    next_due_ = std::min(next_due_, adds_[i]->due);
                    wait = std::min(wait, std::chrono::ceil<std::chrono::milliseconds>(adds_[i]->due - now));
                    if (keep != i) {
                        adds_[keep] = std::move(adds_[i]);
                    }
                    ++keep;
                }
            }
            adds_.resize(keep);
        }
        dropped.clear();
        for (Id id : cancels) {
            if (auto it = live_.find(id); it != live_.end()) {
                curl_multi_remove_handle(multi_, it->second->easy);
                recycle_easy(std::exchange(it->second->easy, nullptr), it->second->keep_cookies);
                live_.erase(it);
            }
        }
        for (auto &t : due) {
            t->easy = static_cast<CURL *>(acquire_easy(t->keep_cookies));
            prepare(*t);
            curl_multi_add_handle(multi_, t->easy);
            live_.emplace(t->id, std::move(t));
        }
        return wait;
    }

    void Http::run() {
        for (;;) {
            if (quit_.load(std::memory_order_acquire)) {
                return;
            }
            auto wait = apply();
            int running = 0, left = 0;
            curl_multi_perform(multi_, &running);
            while (CURLMsg *msg = curl_multi_info_read(multi_, &left)) {
                if (msg->msg != CURLMSG_DONE) {
                    continue;
                }
                CURLcode rc = msg->data.result;
                Transfer *t = nullptr;
                curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &t);
                curl_multi_remove_handle(multi_, t->easy);
                auto live_it = live_.find(t->id);
                auto owned = std::move(live_it->second);
                live_.erase(live_it);
                long status = 0;
                curl_easy_getinfo(owned->easy, CURLINFO_RESPONSE_CODE, &status);
                std::string err;
                if (!owned->done && owned->range_error) {
                    err = "Invalid HTTP byte range";
                } else if (rc != CURLE_OK) {
                    err = owned->error[0] ? owned->error.data() : curl_easy_strerror(rc);
                } else if (!owned->done && status == 206 && (!owned->has_range || owned->at != owned->range_end)) {
                    err = owned->has_range ? "Incomplete HTTP byte range" : "Invalid HTTP byte range";
                }
                log::debug("http {}: {} {}", owned->id, status, err);
                if (owned->done) {
                    owned->resp.status = status;
                    owned->resp.error = std::move(err);
                    owned->resp.tls_error = rc == CURLE_SSL_CONNECT_ERROR || rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CERTPROBLEM || rc == CURLE_SSL_CIPHER ||
                                            rc == CURLE_SSL_CACERT_BADFILE || rc == CURLE_SSL_INVALIDCERTSTATUS || rc == CURLE_SSL_PINNEDPUBKEYNOTMATCH;
                    char *url = nullptr;
                    curl_easy_getinfo(owned->easy, CURLINFO_EFFECTIVE_URL, &url);
                    if (url) {
                        owned->resp.url = url;
                    }
                    if (owned->keep_cookies) {
                        if (!owned->resp.cookies.empty()) {
                            curl_slist *list = nullptr;
                            curl_easy_getinfo(owned->easy, CURLINFO_COOKIELIST, &list);
                            std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> cookies(list, curl_slist_free_all);
                            for (auto *cookie = cookies.get(); cookie; cookie = cookie->next) {
                                owned->resp.cookie_jar.entries_.emplace_back(cookie->data);
                            }
                        } else if (owned->req_cookies) {
                            owned->resp.cookie_jar = std::move(*owned->req_cookies);
                        }
                    }
                    recycle_easy(std::exchange(owned->easy, nullptr), owned->keep_cookies);
                    owned->done(std::move(owned->resp));
                } else {
                    recycle_easy(std::exchange(owned->easy, nullptr), false);
                    owned->cb.done(status, std::move(err));
                }
            }
            curl_multi_poll(multi_, nullptr, 0, static_cast<int>(wait.count()), nullptr);
        }
    }

} // namespace lyren::net
