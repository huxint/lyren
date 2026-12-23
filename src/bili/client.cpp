#include "bili/client.hpp"

#include "net/fetch.hpp"

#include <chrono>
#include <format>

#include "bili/wbi.hpp"
#include "core/encoding.hpp"
#include "core/i18n.hpp"
#include "core/time.hpp"

namespace lyren::bili {

    namespace {
        constexpr std::string_view referer = "Referer: https://www.bilibili.com/";

        std::string join(std::string base, std::string_view path) {
            if (!path.empty() && path.front() == '/' && base.ends_with('/')) {
                base.pop_back();
            }
            base.append(path);
            return base;
        }

        Result<json::Value> parse_body(std::string_view body) {
            json::Value value;
            if (!json::read_lax(value, body) || (!value.is_object() && !value.is_array())) {
                return std::unexpected("Bilibili returned an invalid response");
            }
            return value;
        }

        void add_cookie(net::CookieJar &jar, std::string_view name, std::string_view value, int64_t expires) {
            const auto line = std::format(".bilibili.com\tTRUE\t/\tFALSE\t{}\t{}\t{}\n", expires, name, value);
            const net::CookieJar before = jar;
            auto after = net::CookieJar::from_netscape(jar.netscape() + line);
            jar.merge(before, after);
        }
    } // namespace

    Client::Client(Loop &loop, net::Http &http, std::string api, std::string passport, std::string search)
    : loop_(loop),
      http_(http),
      api_(std::move(api)),
      passport_(std::move(passport)),
      search_(std::move(search)) {}

    bool Client::logged_in() const {
        return get("cookie_jar").contains("SESSDATA");
    }

    void Client::load_session() {
        cookies_ = net::CookieJar::from_netscape(get("cookie_jar"));
    }

    void Client::clear_login() {
        ++session_gen;
        cookies_ = {};
        session.erase("cookie_jar");
        session.erase("mid");
        session.erase("name");
        session.erase("avatar");
        session.erase("vip");
        touch();
    }

    void Client::touch() {
        if (on_session) {
            on_session();
        }
    }

    void Client::remember(const net::CookieJar &before, const net::CookieJar &after) {
        const std::string previous = cookies_.netscape();
        cookies_.merge(before, after);
        const std::string now = cookies_.netscape();
        if (now == previous) {
            return;
        }
        if (now.empty()) {
            session.erase("cookie_jar");
        } else {
            session["cookie_jar"] = now;
        }
        touch();
    }

    Task<Result<void>> Client::ensure_identity() {
        if (!cookies_.get("buvid3", "api.bilibili.com").empty()) {
            co_return Result<void>{};
        }
        const uint64_t gen = session_gen;
        net::Request request{.url = join(api_, "/x/frontend/finger/spi"), .headers = {std::string(referer)}, .cookie_jar = cookies_};
        auto response = co_await net::fetch_retry(loop_, http_, std::move(request));
        if (gen != session_gen) {
            co_return std::unexpected("Bilibili session changed; retry the action");
        }
        if (!response.error.empty()) {
            co_return std::unexpected("Network connection failed");
        }
        remember(cookies_, response.cookie_jar);
        if (auto body = parse_body(response.body)) {
            const auto &data = json::field(*body, "data");
            const int64_t expires = unix_timestamp() + 3600;
            if (const auto buvid = json::text(data, "b_3"); !buvid.empty() && cookies_.get("buvid3", "api.bilibili.com").empty()) {
                add_cookie(cookies_, "buvid3", buvid, expires);
            }
            if (const auto buvid = json::text(data, "b_4"); !buvid.empty() && cookies_.get("buvid4", "api.bilibili.com").empty()) {
                add_cookie(cookies_, "buvid4", buvid, expires);
            }
            const std::string now = cookies_.netscape();
            if (session["cookie_jar"] != now && !now.empty()) {
                session["cookie_jar"] = now;
                touch();
            }
        }
        co_return Result<void>{};
    }

    Task<Result<std::string>> Client::mixin(bool refresh) {
        const int64_t now = unix_timestamp();
        if (!refresh && mixin_.size() == 32 && now < mixin_until_) {
            co_return mixin_;
        }
        const uint64_t gen = session_gen;
        net::Request request{.url = join(api_, "/x/web-interface/nav"), .headers = {std::string(referer)}, .cookie_jar = cookies_};
        auto response = co_await net::fetch_retry(loop_, http_, std::move(request));
        if (gen != session_gen) {
            co_return std::unexpected("Bilibili session changed; retry the action");
        }
        if (!response.error.empty()) {
            co_return std::unexpected("Network connection failed");
        }
        remember(cookies_, response.cookie_jar);
        auto body = parse_body(response.body);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        const auto &img = json::field(json::field(*body, "data"), "wbi_img");
        auto key = mixin_key(json::text(img, "img_url"), json::text(img, "sub_url"));
        if (key.empty()) {
            co_return std::unexpected("Bilibili returned an invalid response");
        }
        mixin_ = std::move(key);
        mixin_until_ = now + 600;
        co_return mixin_;
    }

    Task<Result<json::Value>> Client::get(std::string path, Query query, bool wbi) {
        if (auto identity = co_await ensure_identity(); !identity) {
            co_return std::unexpected(identity.error());
        }
        for (int attempt = 0; attempt < 2; ++attempt) {
            std::string url = join(api_, path);
            if (wbi) {
                auto key = co_await mixin(attempt > 0);
                if (!key) {
                    co_return std::unexpected(key.error());
                }
                url += '?';
                url += sign_query(query, *key, unix_timestamp());
            } else if (!query.empty()) {
                url += '?';
                url += encoding::query_string(query);
            }
            const uint64_t gen = session_gen;
            const net::CookieJar before = cookies_;
            net::Request request{.url = std::move(url), .headers = {std::string(referer)}, .cookie_jar = cookies_};
            auto response = co_await net::fetch_retry(loop_, http_, std::move(request));
            if (gen != session_gen) {
                co_return std::unexpected("Bilibili session changed; retry the action");
            }
            if (!response.error.empty()) {
                co_return std::unexpected("Network connection failed");
            }
            if (response.status < 200 || response.status >= 300) {
                co_return std::unexpected(lyren::trf("Bilibili request failed (HTTP {})", response.status));
            }
            remember(before, response.cookie_jar);
            auto body = parse_body(response.body);
            if (!body || (!body->is_object() && !body->is_array())) {
                co_return std::unexpected(body ? "Bilibili returned an invalid response" : body.error());
            }
            const int code = json::count(json::field(*body, "code"), -1);
            if (wbi && code == -352 && attempt == 0) {
                mixin_.clear();
                mixin_until_ = 0;
                continue;
            }
            co_return std::move(*body);
        }
        co_return std::unexpected("Bilibili returned an invalid response");
    }

    Task<Result<json::Value>> Client::post(std::string path, Query form) {
        if (!logged_in()) {
            co_return std::unexpected("Sign in to Bilibili and try again");
        }
        const auto csrf = cookies_.get("bili_jct", "api.bilibili.com");
        if (csrf.empty()) {
            co_return std::unexpected("Sign in to Bilibili and try again");
        }
        form.emplace_back("csrf", csrf);
        const uint64_t gen = session_gen;
        const net::CookieJar before = cookies_;
        net::Request request{.url = join(api_, path),
                             .body = encoding::query_string(form, encoding::UrlStyle::form),
                             .headers = {std::string(referer), "Content-Type: application/x-www-form-urlencoded"},
                             .cookie_jar = cookies_};
        auto response = co_await net::fetch(loop_, http_, std::move(request));
        if (gen != session_gen) {
            co_return std::unexpected("Bilibili session changed; retry the action");
        }
        if (!response.error.empty()) {
            co_return std::unexpected("Network connection failed");
        }
        if (response.status < 200 || response.status >= 300) {
            co_return std::unexpected(lyren::trf("Bilibili request failed (HTTP {})", response.status));
        }
        remember(before, response.cookie_jar);
        auto body = parse_body(response.body);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        co_return std::move(*body);
    }

    Task<Result<json::Value>> Client::get_url(std::string url) {
        const uint64_t gen = session_gen;
        const net::CookieJar before = cookies_;
        net::Request request{.url = std::move(url), .headers = {std::string(referer)}, .cookie_jar = cookies_};
        auto response = co_await net::fetch_retry(loop_, http_, std::move(request));
        if (gen != session_gen) {
            co_return std::unexpected("Bilibili session changed; retry the action");
        }
        if (!response.error.empty()) {
            co_return std::unexpected("Network connection failed");
        }
        if (response.status < 200 || response.status >= 300) {
            co_return std::unexpected(lyren::trf("Bilibili request failed (HTTP {})", response.status));
        }
        remember(before, response.cookie_jar);
        auto body = parse_body(response.body);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        co_return std::move(*body);
    }

} // namespace lyren::bili
