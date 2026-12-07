#include "ncm/client.hpp"

#include <glaze/glaze.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <format>
#include <iterator>

#include "core/crypto.hpp"
#include "core/encoding.hpp"
#include "core/log.hpp"
#include "core/i18n.hpp"
#include "core/time.hpp"
#include "ncm/crypto.hpp"
#include "net/fetch.hpp"

namespace lyren::ncm {

    static constexpr const char *ua_eapi = "User-Agent: NeteaseMusic 9.0.90/5038 (iPhone; iOS 16.2; zh_CN)";
    static constexpr const char *ua_weapi =
        "User-Agent: Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36 Edg/124.0.0.0";
    static constexpr const char *ua_osx = "User-Agent: Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36";
    static constexpr const char *ua_xeapi = "User-Agent: NeteaseMusic/9.5.61.260802021928(9005061);Dalvik/2.1.0 (Linux; U; Android 12; HBN-AL00 Build/cd737a2.0)";
    static constexpr const char *form = "Content-Type: application/x-www-form-urlencoded";

    using Pairs = std::vector<std::pair<std::string, std::string>>;

    static std::string uri_encode(std::string_view s) {
        return encoding::url_encode(s, encoding::UrlStyle::uri_component);
    }

    static std::string form_body(const Pairs &fields) {
        return encoding::query_string(fields, encoding::UrlStyle::uri_component);
    }

    static std::string cookie_header(const Pairs &p) {
        std::string s = "Cookie: ";
        for (size_t i = 0; i < p.size(); ++i) {
            std::format_to(std::back_inserter(s), "{}{}={}", i ? "; " : "", uri_encode(p[i].first), uri_encode(p[i].second));
        }
        return s;
    }

    bool Client::logged_in() const {
        return !get("MUSIC_U").empty();
    }

    void Client::ensure_fingerprint() {
        auto &c = cookies;
        if (!c.contains("_ntes_nuid")) {
            c["_ntes_nuid"] = random_hex(32);
        }
        if (!c.contains("_ntes_nnid")) {
            c["_ntes_nnid"] = c["_ntes_nuid"] + ',' + std::to_string(unix_timestamp<std::chrono::milliseconds>());
        }
        if (!c.contains("WNMCID")) {
            c["WNMCID"] = crypto::random_string(6, "abcdefghijklmnopqrstuvwxyz") + '.' + std::to_string(unix_timestamp<std::chrono::milliseconds>()) + ".01.0";
        }
        c.try_emplace("WEVNSM", "1.0.0");
        if (!c.contains("deviceId")) {
            c["deviceId"] = random_hex(52, true);
        }
        if (!c.contains("NMTID")) {
            c["NMTID"] = "00O" + random_hex(38);
        }
        c.try_emplace("os", "pc");
        c.try_emplace("osver", "Microsoft-Windows-10-Professional-build-19045-64bit");
        c.try_emplace("appver", "3.1.17.204416");
        c.try_emplace("channel", "netease");
    }

    void Client::clear_login() {
        bool was_logged_in = logged_in();
        for (const char *k : {"MUSIC_U", "__csrf", "MUSIC_R_U", "MUSIC_SNS", "MUSIC_A_T", "MUSIC_R_T"}) {
            cookies.erase(k);
        }
        if (was_logged_in && on_cookies) {
            on_cookies();
        }
    }

    bool Client::apply_set_cookie(std::string_view raw) {
        std::string_view first = raw.substr(0, raw.find(';'));
        auto eq = first.find('=');
        if (eq == first.npos) {
            return false;
        }
        std::string_view key = trim(first.substr(0, eq)), value = trim(first.substr(eq + 1));
        const auto lower = ascii_lower(raw);
        bool expired = lower.contains("max-age=0") || lower.contains("max-age=-");
        if (expired || value.empty()) {
            if (auto it = cookies.find(key); it != cookies.end()) {
                cookies.erase(it);
                return true;
            }
            return false;
        }
        if (auto it = cookies.find(key); it != cookies.end()) {
            if (it->second == value) {
                return false;
            }
            it->second.assign(value);
            return true;
        }
        cookies.emplace(std::string(key), std::string(value));
        return true;
    }

    namespace {
        struct Status {
            glz::raw_json code;
            std::optional<std::string> message, msg;
        };
    } // namespace

    std::string Client::endpoint(std::string url) const {
        if (!base_url_.empty()) {
            url.replace(0, url.find('/', url.find("://") + 3), base_url_);
        }
        return url;
    }

    Task<Reply> Client::call(std::string uri, std::string fields, Api api, net::Retry retry, std::span<const int> accepted) {
        std::string sep = fields.empty() ? "" : ",";
        net::Request req;
        if (api != Api::weapi) {
            bool log = api == Api::clientlog;
            Pairs header{{"osver", log ? "15.5" : get("osver")},
                         {"deviceId", get("deviceId")},
                         {"os", log ? "osx" : get("os")},
                         {"appver", log ? "3.1.10.5100" : get("appver")},
                         {"versioncode", "140"},
                         {"mobilename", ""},
                         {"buildver", std::to_string(unix_timestamp())},
                         {"resolution", "1920x1080"},
                         {"__csrf", get("__csrf")},
                         {"channel", get("channel")},
                         {"requestId", std::format("{}_{:04}", unix_timestamp<std::chrono::milliseconds>(), crypto::random_u64() % 1000)}};
            if (logged_in()) {
                header.emplace_back("MUSIC_U", get("MUSIC_U"));
            } else if (!get("MUSIC_A").empty()) {
                header.emplace_back("MUSIC_A", get("MUSIC_A"));
            }
            header.emplace_back("NMTID", get("NMTID"));
            std::string text = std::format("{{{}{}\"header\":{},\"e_r\":false}}", fields, sep, glz::write_json(header).value());
            req.url = std::format("https://{}/eapi/{}", log ? "clientlog.music.163.com" : "interfacepc.music.163.com", uri.substr(5));
            req.body = "params=" + eapi(uri, text);
            req.headers = {log ? ua_osx : ua_eapi, cookie_header(header), form};
        } else {
            std::string text = std::format("{{{}{}\"csrf_token\":{}}}", fields, sep, glz::write_json(get("__csrf")).value());
            auto w = weapi(text);
            Pairs all(cookies.begin(), cookies.end());
            if (!logged_in()) {
                std::erase_if(all, [](auto &p) {
                    return p.first == "MUSIC_U";
                });
            }
            all.emplace_back("__remember_me", "true");
            all.emplace_back("ntes_kaola_ad", "1");
            req.url = "https://music.163.com/weapi/" + uri.substr(5);
            req.body = std::format("params={}&encSecKey={}", uri_encode(w.params), w.enc_sec_key);
            req.headers = {ua_weapi, "Referer: https://music.163.com", cookie_header(all), form};
        }

        co_return co_await exchange(std::move(uri), std::move(req), retry, false, accepted);
    }

    Task<Reply> Client::call_xeapi(std::string uri, Pairs fields) {
        if (!xeapi_key_) {
            const std::string nonce = crypto::random_string(16, "0123456789");
            const std::string timestamp = std::to_string(unix_timestamp<std::chrono::milliseconds>());
            net::Request req{.url = endpoint("https://interface.music.163.com/api/bsr/sk/get"),
                             .body = form_body({{"appVersion", "9.5.61"},
                                                {"currentKeyVersion", ""},
                                                {"deviceId", get("deviceId")},
                                                {"nonce", nonce},
                                                {"os", "android"},
                                                {"requestType", "active"},
                                                {"signature", xeapi_signature(timestamp, nonce)},
                                                {"t1", ""},
                                                {"t2", ""},
                                                {"timestamp", timestamp},
                                                {"uid", ""}}),
                             .headers = {ua_xeapi, form, cookie_header({{"deviceId", get("deviceId")}})}};
            auto reply = co_await net::fetch_retry(loop_, http_, std::move(req), net::Retry::network);
            if (!reply.error.empty()) {
                co_return Reply{.error = "Network connection failed"};
            }
            auto key = parse_xeapi_key(reply.body, nonce);
            if (!key) {
                co_return Reply{.code = reply.status, .error = std::move(key.error())};
            }
            xeapi_key_ = std::move(*key);
        }
        auto body = xeapi_encrypt(form_body(fields), *xeapi_key_);
        if (!body) {
            co_return Reply{.error = std::move(body.error())};
        }
        const std::string buildver = std::to_string(unix_timestamp());
        Pairs wire(cookies.begin(), cookies.end());
        std::erase_if(wire, [](const auto &field) {
            return field.first == "os" || field.first == "osver" || field.first == "appver" || field.first == "buildver" || field.first == "sDeviceId";
        });
        wire.append_range(Pairs{{"os", "android"}, {"osver", "16"}, {"appver", "9.1.65"}, {"buildver", buildver}, {"sDeviceId", get("deviceId")}});
        net::Request req{.url = "https://interface3.music.163.com/xeapi/" + uri.substr(5),
                         .body = form_body({{"C", body->c}, {"S", body->s}, {"R", body->r}}),
                         .headers = {ua_xeapi, "Content-Type: application/x-www-form-urlencoded;charset=utf-8", "X-Client-Enc-State: ENCRYPTED", "x-aeapi: true",
                                     "x-deviceid: " + get("deviceId"), "x-sdeviceid: " + get("deviceId"), "x-os: android", "x-osver: 16", "x-appver: 9.1.65",
                                     "x-buildver: " + buildver, cookie_header(wire)}};
        if (logged_in()) {
            req.headers.push_back("x-music-u: " + get("MUSIC_U"));
        }
        co_return co_await exchange(std::move(uri), std::move(req), net::Retry::network, true);
    }

    Task<Reply> Client::exchange(std::string uri, net::Request req, net::Retry retry, bool encrypted, std::span<const int> accepted) {
        req.url = endpoint(std::move(req.url));
        const std::string login = get("MUSIC_U");
        auto res = co_await net::fetch_retry(loop_, http_, std::move(req), retry);
        if (login != get("MUSIC_U")) {
            co_return Reply{.error = "NetEase Music session changed; retry the action"};
        }
        if (!res.cookies.empty()) {
            bool changed = false;
            for (auto &c : res.cookies) {
                changed |= apply_set_cookie(c);
            }
            if (changed && on_cookies) {
                on_cookies();
            }
        }
        Reply r;
        if (!res.error.empty()) {
            r.error = "Network connection failed";
            log::warn("ncm {}: {}", uri, res.error);
            co_return r;
        }
        if (encrypted && res.status == 200) {
            auto plain = xeapi_response(res.body);
            if (!plain) {
                co_return Reply{.code = res.status, .error = std::move(plain.error())};
            }
            res.body = std::move(*plain);
        }
        Status st;
        if (auto e = glz::read<glz::opts{.error_on_unknown_keys = false}>(st, res.body)) {
            r.code = res.status;
            r.error = "Unrecognized server response (HTTP " + std::to_string(res.status) + ')';
            log::warn("ncm {}: HTTP {}, {} bytes not JSON", uri, res.status, res.body.size());
            co_return r;
        }
        r.body = std::move(res.body);
        r.code = res.status;
        r.has_code = !st.code.str.empty();
        if (r.has_code) {
            std::string_view code = st.code.str;
            if (code.starts_with('"')) {
                code = code.substr(1, code.size() - 2);
            }
            const auto [end, ec] = std::from_chars(code.data(), code.data() + code.size(), r.code);
            if (ec != std::errc{} || end != code.data() + code.size()) {
                r.code = 0;
                r.error = "Could not parse server response";
                co_return r;
            }
        }
        if (res.status < 200 || res.status >= 300 || (r.code != 200 && !std::ranges::contains(accepted, r.code))) {
            r.error = st.message.value_or(st.msg.value_or(""));
            if (r.error.empty()) {
                r.error = lyren::trf("NetEase Music refused the request ({})", r.code);
            }
            if (r.code == 301) {
                r.error = "Session expired; scan again to sign in";
            }
            // A hidden listening ranking is an ordinary privacy state, rendered by the profile page.
            if (uri == "/api/v1/play/record" && r.code == -2) {
                log::debug("ncm {}: private ranking", uri);
            } else {
                log::warn("ncm {}: code {} {}", uri, r.code, r.error);
            }
        }
        co_return r;
    }

} // namespace lyren::ncm
