#pragma once
#include <string>
#include <string_view>

#include "core/result.hpp"
#include "core/string_map.hpp"
#include "net/fetch.hpp"

namespace lyren::kugou {

    using Params = StringMap<std::string>;
    inline constexpr std::string_view android_salt = "OIlwieks28dk2k092lksi2UIkp";
    inline constexpr std::string_view lite_android_salt = "LnT6xpN3khm36zse0QzvmgTZ3waWdRSA";
    inline constexpr std::string_view login_salt = "NVPh5oo715z5DIWAeQlhMDsWXXQV4hwt";

    enum class Edition : uint8_t {
        standard,
        lite
    };

    struct EditionProfile {
        std::string_view id;
        std::string_view appid;
        int appid_num;
        std::string_view clientver;
        int clientver_num;
        std::string_view android_salt;
        std::string_view url_key_salt;
        std::string_view pid;
        std::string_view page_id;
        std::string_view ppage_id;
        std::string_view public_key;
    };

    const EditionProfile &edition_profile(Edition edition);
    std::string sign(const Params &query, std::string_view body, std::string_view salt);
    std::string params_key(const Params &common, std::string_view data, Edition edition = Edition::standard);
    Result<std::string> rsa_encrypt(std::string_view plain, bool upper = false, bool raw = false, Edition edition = Edition::standard);
    net::Request request(std::string url, const Params &query = {}, std::optional<std::string> body = {}, std::string_view salt = {}, std::vector<std::string> headers = {},
                         std::string_view content_type = "application/json");
    Result<std::string> decrypt_cloud_response(std::string_view body, std::string_view secret);
    Result<std::string> parse_device_response(std::string_view body, std::string_view secret);

    class Client {
    public:
        Client(Loop &loop, net::Http &http, std::string base_url = {})
        : loop_(loop),
          http_(http),
          base_url_(std::move(base_url)) {}

        StringMap<std::string> session;
        std::move_only_function<void()> on_session;
        uint64_t session_gen = 0;

        const std::string &get(std::string_view name) const {
            return lyren::get(session, name);
        }
        Edition edition() const {
            return get("edition") == "lite" ? Edition::lite : Edition::standard;
        }
        const EditionProfile &profile() const {
            return edition_profile(edition());
        }
        std::string_view sign_salt() const {
            return profile().android_salt;
        }
        std::string params_key(const Params &query, std::string_view data) const {
            return kugou::params_key(query, data, edition());
        }
        Result<std::string> rsa_encrypt(std::string_view plain, bool upper = false, bool raw = false) const {
            return kugou::rsa_encrypt(plain, upper, raw, edition());
        }
        bool logged_in() const;
        Params common() const;
        Params common(Edition target) const;
        std::vector<std::string> headers(const Params &query, std::string_view router = {}) const;
        Result<net::Request> device_request(std::string_view secret) const;
        Result<net::Request> cloud_request(std::string url, std::string_view plain_body, std::string_view secret, bool signed_base64 = false) const;
        Task<Result<void>> write_cloud(std::string url, std::string body, bool signed_base64);
        void ensure_mid();
        Task<Result<void>> ensure_account();
        Task<Result<void>> ensure_device();
        Task<Result<std::string>> send(net::Request req, net::Retry retry = net::Retry::network);

    private:
        Loop &loop_;
        net::Http &http_;
        std::string base_url_;
    };

} // namespace lyren::kugou
