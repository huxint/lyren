#pragma once
#include <string>
#include <string_view>
#include <vector>

#include "core/result.hpp"
#include "net/http.hpp"

namespace lyren::qq {

    // Client version embedded in the QQ login page; empty when the page has no valid version.
    std::string qr_version(std::string_view page);

    // Parse ptuiCB's string arguments without executing the response.
    Result<std::vector<std::string>> qr_callback(std::string_view body);
    Result<net::Request> qr_confirmation(std::string_view redirect);
    std::string query_value(std::string_view url, std::string_view name);

    // Extracts the QR UUID from open.weixin.qq.com/connect/qrconnect HTML; empty when missing.
    std::string wx_qr_uuid(std::string_view html);

    struct WxPoll {
        int code = 0;
        std::string wx_code;
    };
    // Parses window.wx_errcode=...;window.wx_code='...'; without executing JavaScript.
    Result<WxPoll> wx_qr_poll_result(std::string_view body);

} // namespace lyren::qq
