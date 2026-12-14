#include "qq/client.hpp"

#include <glaze/glaze.hpp>

#include <charconv>
#include <format>
#include <iterator>

#include "core/i18n.hpp"
#include "core/log.hpp"
#include "net/fetch.hpp"
#include "qq/crypto.hpp"

namespace lyren::qq {

    namespace {
        struct Top {
            int code = 0;
            std::optional<std::string> traceid;
        };
    } // namespace

    Task<Reply> Client::call(std::vector<Rpc> parts, Comm comm, net::Retry retry, bool renew_on_2001) {
        const uint64_t gen = session_gen;
        const bool authenticated = (comm == Comm::app || comm == Comm::android) && logged_in() && refresh_session;
        if (authenticated) {
            auto ready = co_await refresh_session(false);
            if (!ready) {
                co_return Reply{.error = ready.error()};
            }
            if (gen != session_gen) {
                co_return Reply{.error = "QQ Music session changed; retry the action"};
            }
        }
        const std::string key = get("musickey");
        auto reply = co_await request(parts, comm, retry);
        if (gen != session_gen) {
            co_return Reply{.error = "QQ Music session changed; retry the action"};
        }
        if (!authenticated || !reply.needs_login || !renew_on_2001) {
            co_return reply;
        }
        // Another request may have renewed this same session while our response was in flight.
        if (key == get("musickey")) {
            auto renewed = co_await refresh_session(true);
            if (!renewed) {
                co_return Reply{.error = renewed.error()};
            }
        }
        if (gen != session_gen) {
            co_return Reply{.error = "QQ Music session changed; retry the action"};
        }
        // A 2001 response failed authentication before running the operation; replay single-part writes once with the
        // renewed session, while keeping transport retries disabled.
        if (retry == net::Retry::never && parts.size() > 1) {
            co_return reply;
        }
        reply = co_await request(parts, comm, retry);
        if (gen != session_gen) {
            co_return Reply{.error = "QQ Music session changed; retry the action"};
        }
        co_return reply;
    }

    uint64_t Client::music_id() const {
        uint64_t id = 0;
        const auto &raw = get("musicid");
        const auto [end, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), id);
        return ec == std::errc{} && end == raw.data() + raw.size() ? id : 0;
    }

    Task<Reply> Client::request(const std::vector<Rpc> &parts, Comm comm, net::Retry retry) {
        // The signature covers these exact bytes, so the body is built once and sent as is.
        std::string body;
        const bool is_wechat = get("login_type") == "1" || get("musickey").starts_with("W_X");
        if (comm == Comm::android) {
            body = std::format(R"({{"comm":{{"ct":11,"cv":13020508,"tmeAppID":"qqmusic","uin":{},"authst":{}{}}})", logged_in() ? music_id() : 1,
                               glz::write_json(logged_in() ? get("musickey") : std::string("placeholder-musickey")).value(), is_wechat ? R"(,"tmeLoginType":1)" : "");
        } else if (comm == Comm::wechat) {
            body = R"({"comm":{"ct":19,"cv":1,"tmeAppID":"qqmusic","tmeLoginType":1})";
        } else {
            body = comm == Comm::app ? R"({"comm":{"ct":20,"cv":1770,"tmeAppID":"qqmusic"})" : R"({"comm":{"ct":19,"cv":1,"tmeAppID":"qqmusic"})";
            if (comm == Comm::app && logged_in()) {
                body.pop_back();
                std::format_to(std::back_inserter(body), R"(,"uin":{},"g_tk":{}{}}})", music_id(), hash33(get("musickey"), 5381), is_wechat ? R"(,"tmeLoginType":1)" : "");
            }
        }
        std::string what;
        for (size_t i = 0; i < parts.size(); ++i) {
            std::format_to(std::back_inserter(body), R"(,"req_{}":{{"module":"{}","method":"{}","param":{}}})", i, parts[i].module, parts[i].method, parts[i].param);
            std::format_to(std::back_inserter(what), "{}{}.{}", i ? ", " : "", parts[i].module, parts[i].method);
        }
        body += '}';
        std::string url = comm == Comm::app ? base_url_ + "musics.fcg?sign=" + sign(body) : base_url_ + "musicu.fcg";
        net::Request req{.url = std::move(url), .body = std::move(body), .headers = {"Content-Type: application/json", "Referer: https://y.qq.com/", "Origin: https://y.qq.com"}};
        if (logged_in()) {
            req.headers.push_back(std::format("Cookie: uin={0}; qqmusic_uin={0}; qqmusic_key={1}; qm_keyst={1}; qqmusic_version=17; qqmusic_miniversion=70; "
                                              "psrf_qqopenid={2}; psrf_qqaccess_token={3}",
                                              get("musicid"), get("musickey"), get("openid"), get("access_token")));
        }
        auto res = co_await net::fetch_retry(loop_, http_, std::move(req), retry);
        Reply r;
        if (!res.error.empty()) {
            r.error = "Network connection failed";
            log::warn("qq {}: {}", what, res.error);
            co_return r;
        }
        if (res.status < 200 || res.status >= 300) {
            r.error = lyren::trf("QQ Music request failed (HTTP {})", res.status);
            log::warn("qq {}: HTTP {}", what, res.status);
            co_return r;
        }
        Top top;
        if (auto e = glz::read<glz::opts{.error_on_unknown_keys = false}>(top, res.body)) {
            r.error = lyren::trf("Unrecognized QQ Music response (HTTP {})", res.status);
            log::warn("qq {}: HTTP {}, {} at byte {} ({} bytes)", what, res.status, glz::format_error(e.ec), e.count, res.body.size());
            co_return r;
        }
        r.needs_login = top.code == 2001;
        for (size_t i = 0; i < parts.size(); ++i) {
            if (auto code = glz::get_view_json(std::format("/req_{}/code", i), res.body)) {
                int value = 0;
                if (!glz::read_json(value, std::string_view(code->data(), code->size())) && value == 2001) {
                    r.needs_login = true;
                }
            }
        }
        r.body = std::move(res.body);
        if (top.code != 0) {
            r.error = lyren::trf("QQ Music request failed ({})", top.code);
            log::warn("qq {}: code {}, trace {}", what, top.code, top.traceid.value_or(""));
            co_return r;
        }
        log::debug("qq {}: HTTP {}, code {}, trace {}", what, res.status, top.code, top.traceid.value_or(""));
        co_return r;
    }

} // namespace lyren::qq
