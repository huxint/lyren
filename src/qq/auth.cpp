#include "qq/auth.hpp"

#include "core/encoding.hpp"
#include <algorithm>
#include <charconv>

namespace lyren::qq {

    std::string qr_version(std::string_view page) {
        constexpr std::string_view key = "ptui_version", wrapper = "encodeURIComponent(";
        auto at = page.find(key);
        if (at == page.npos) {
            return {};
        }
        page.remove_prefix(at + key.size());
        auto skip_space = [&] {
            page.remove_prefix(std::min(page.size(), page.find_first_not_of(" \t\r\n")));
        };
        skip_space();
        if (!page.starts_with(':')) {
            return {};
        }
        page.remove_prefix(1);
        skip_space();
        if (page.starts_with(wrapper)) {
            page.remove_prefix(wrapper.size());
        }
        if (page.empty() || (page.front() != '\'' && page.front() != '"')) {
            return {};
        }
        char quote = page.front();
        page.remove_prefix(1);
        auto end = page.find_first_not_of("0123456789");
        if (end == 0 || end == page.npos || page[end] != quote) {
            return {};
        }
        return std::string(page.substr(0, end));
    }

    Result<std::vector<std::string>> qr_callback(std::string_view body) {
        auto start = body.find("ptuiCB(");
        if (start == body.npos) {
            return std::unexpected("Unrecognized QQ sign-in status");
        }
        body.remove_prefix(start + 7);
        std::vector<std::string> args;
        while (true) {
            body.remove_prefix(std::min(body.size(), body.find_first_not_of(" \t\r\n")));
            if (body.starts_with(')')) {
                break;
            }
            if (body.empty() || (body.front() != '\'' && body.front() != '"')) {
                return std::unexpected("Unrecognized QQ sign-in status");
            }
            char quote = body.front();
            body.remove_prefix(1);
            std::string value;
            while (!body.empty() && body.front() != quote) {
                if (body.front() == '\\') {
                    body.remove_prefix(1);
                    if (body.empty()) {
                        return std::unexpected("Unrecognized QQ sign-in status");
                    }
                }
                value += body.front();
                body.remove_prefix(1);
            }
            if (body.empty()) {
                return std::unexpected("Unrecognized QQ sign-in status");
            }
            body.remove_prefix(1);
            args.push_back(std::move(value));
            body.remove_prefix(std::min(body.size(), body.find_first_not_of(" \t\r\n")));
            if (body.starts_with(')')) {
                break;
            }
            if (!body.starts_with(',')) {
                return std::unexpected("Unrecognized QQ sign-in status");
            }
            body.remove_prefix(1);
        }
        if (args.size() < 6) {
            return std::unexpected("Incomplete QQ sign-in status");
        }
        return args;
    }

    std::string query_value(std::string_view url, std::string_view name) {
        auto question = url.find('?');
        if (question == url.npos) {
            return {};
        }
        url.remove_prefix(question + 1);
        url = url.substr(0, url.find('#'));
        while (!url.empty()) {
            auto amp = url.find('&');
            auto part = url.substr(0, amp);
            auto eq = part.find('=');
            if (part.substr(0, eq) == name && eq != part.npos) {
                return encoding::url_decode(part.substr(eq + 1), encoding::UrlStyle::form);
            }
            if (amp == url.npos) {
                break;
            }
            url.remove_prefix(amp + 1);
        }
        return {};
    }

    Result<net::Request> qr_confirmation(std::string_view redirect) {
        if (!redirect.starts_with("https://ssl.ptlogin2.graph.qq.com/check_sig?")) {
            return std::unexpected("Unrecognized QQ sign-in confirmation URL");
        }
        return net::Request{.url = std::string(redirect), .headers = {"Referer: https://xui.ptlogin2.qq.com/"}};
    }

    std::string wx_qr_uuid(std::string_view html) {
        for (std::string_view needle : {"connect/qrcode/", "qrconnect?uuid="}) {
            const size_t at = html.find(needle);
            if (at == html.npos) {
                continue;
            }
            const std::string_view tail = html.substr(at + needle.size());
            size_t len = 0;
            while (len < tail.size()) {
                const unsigned char c = static_cast<unsigned char>(tail[len]);
                if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '-') {
                    ++len;
                } else {
                    break;
                }
            }
            if (len > 0) {
                return std::string(tail.substr(0, len));
            }
        }
        return {};
    }

    Result<WxPoll> wx_qr_poll_result(std::string_view body) {
        constexpr std::string_view err_key = "wx_errcode=";
        const size_t err_at = body.find(err_key);
        if (err_at == body.npos) {
            return std::unexpected("Unrecognized WeChat sign-in status");
        }
        std::string_view rest = body.substr(err_at + err_key.size());
        int code = 0;
        const auto [end, ec] = std::from_chars(rest.data(), rest.data() + rest.size(), code);
        if (ec != std::errc{} || end == rest.data()) {
            return std::unexpected("Unrecognized WeChat sign-in status");
        }
        WxPoll out{.code = code};
        constexpr std::string_view code_key = "wx_code=";
        if (const size_t code_at = body.find(code_key); code_at != body.npos) {
            std::string_view val = body.substr(code_at + code_key.size());
            if (!val.empty() && (val.front() == '\'' || val.front() == '"')) {
                const char quote = val.front();
                val.remove_prefix(1);
                if (const size_t close = val.find(quote); close != val.npos) {
                    out.wx_code = std::string(val.substr(0, close));
                }
            }
        }
        return out;
    }

} // namespace lyren::qq
