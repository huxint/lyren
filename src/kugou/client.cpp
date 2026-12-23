#include "kugou/client.hpp"

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>

#include <array>
#include <cstdlib>
#include <chrono>
#include <format>
#include <memory>
#include <utility>

#include "core/crypto.hpp"
#include "core/encoding.hpp"
#include "core/time.hpp"
#include "kugou/json.hpp"

namespace lyren::kugou {

    namespace {
        constexpr std::array<EditionProfile, 2> edition_profiles{{
            {
                .id = "standard",
                .appid = "1005",
                .appid_num = 1005,
                .clientver = "20489",
                .clientver_num = 20489,
                .android_salt = android_salt,
                .url_key_salt = "57ae12eb6890223e355ccfcb74edf70d",
                .pid = "2",
                .page_id = "151369488",
                .ppage_id = "463467626,350369493,788954147",
                .public_key = "-----BEGIN PUBLIC KEY-----\n"
                              "MIGfMA0GCSqGSIb3DQEBAQUAA4GNADCBiQKBgQDIAG7QOELSYoIJvTFJhMpe1s/gbjDJ"
                              "X51HBNnEl5HXqTW6lQ7LC8jr9fWZTwusknp+sVGzwd40MwP6U5yDE27M/X1+UR4tvOG"
                              "Oqp94TJtQ1EPnWGWXngpeIW5GxoQGao1rmYWAu6oi1z9XkChrsUdC6DJE5E221wf/4WL"
                              "FxwAtRQIDAQAB\n-----END PUBLIC KEY-----\n",
            },
            {
                .id = "lite",
                .appid = "3116",
                .appid_num = 3116,
                .clientver = "11440",
                .clientver_num = 11440,
                .android_salt = lite_android_salt,
                .url_key_salt = "185672dd44712f60bb1736df5a377e82",
                .pid = "411",
                .page_id = "967177915",
                .ppage_id = "356753938,823673182,967485191",
                .public_key = "-----BEGIN PUBLIC KEY-----\n"
                              "MIGfMA0GCSqGSIb3DQEBAQUAA4GNADCBiQKBgQDECi0Np2UR87scwrvTr72L6oO01rBb"
                              "bBPriSDFPxr3Z5syug0O24QyQO8bg27+0+4kBzTBTBOZ/WWU0WryL1JSXRTXLgFVxtzI"
                              "Y41Pe7lPOgsfTCn5kZcvKhYKJesKnnJDNr5/abvTGf+rHG3YRwsCHcQ08/q6ifSioBsz"
                              "vb3QiwIDAQAB\n-----END PUBLIC KEY-----\n",
            },
        }};

        Result<std::string> rsa_portrait(std::string_view secret, json::Value uid, std::string_view token, bool upper, Edition edition) {
            return rsa_encrypt(json::write(json::Value{{"aes", std::string(secret)}, {"uid", std::move(uid)}, {"token", std::string(token)}}), upper, false, edition);
        }

        std::string aes_encrypt(std::string_view secret, std::string_view plain) {
            const auto digest = crypto::md5_hex(secret);
            const std::string_view view(digest);
            return crypto::aes_cbc_encrypt(view.substr(0, 16), view.substr(16, 16), plain);
        }

        std::string random_secret() {
            return crypto::random_string(6, "0123456789abcdefghijklmnopqrstuvwxyz");
        }

        Result<json::Value> decrypt_cloud_json(std::string_view body, std::string_view secret) {
            return decrypt_cloud_response(body, secret).and_then([](std::string text) -> Result<json::Value> {
                if (auto parsed = parse_json(text)) {
                    return std::move(*parsed);
                }
                return std::unexpected(std::string(tr("KuGou Music returned an unreadable encrypted response")));
            });
        }

        Result<std::string> extract_dfid(const json::Value &value) {
            const auto *dfid = json::field(json::field(value, "data"), "dfid").get_if<std::string>();
            if (!dfid || dfid->empty() || *dfid == "-") {
                return std::unexpected(std::string(tr("KuGou Music returned an invalid device registration")));
            }
            return *dfid;
        }
    } // namespace

    const EditionProfile &edition_profile(Edition edition) {
        return edition_profiles[std::to_underlying(edition)];
    }

    std::string params_key(const Params &common, std::string_view data, Edition edition) {
        const auto &prof = edition_profile(edition);
        const auto &appid = lyren::get(common, "appid");
        const auto &clientver = lyren::get(common, "clientver");
        return crypto::md5_hex(std::format("{}{}{}{}", appid.empty() ? prof.appid : std::string_view(appid), prof.android_salt,
                                           clientver.empty() ? prof.clientver : std::string_view(clientver), data));
    }

    Result<std::string> rsa_encrypt(std::string_view plain, bool upper, bool raw, Edition edition) {
        using KeyPtr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
        static const std::array<KeyPtr, 2> keys = [] {
            auto load = [](std::string_view pem) {
                std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())), BIO_free);
                return KeyPtr(bio ? PEM_read_bio_PUBKEY(bio.get(), nullptr, nullptr, nullptr) : nullptr, EVP_PKEY_free);
            };
            return std::array<KeyPtr, 2>{load(edition_profiles[0].public_key), load(edition_profiles[1].public_key)};
        }();
        const auto &key = keys[std::to_underlying(edition)];
        std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> rsa(key ? EVP_PKEY_CTX_new(key.get(), nullptr) : nullptr, EVP_PKEY_CTX_free);
        if (!rsa || EVP_PKEY_encrypt_init(rsa.get()) <= 0 || EVP_PKEY_CTX_set_rsa_padding(rsa.get(), raw ? RSA_NO_PADDING : RSA_PKCS1_PADDING) <= 0) {
            return std::unexpected(std::string(tr("Could not prepare KuGou Music encrypted request")));
        }
        const size_t key_size = static_cast<size_t>(EVP_PKEY_get_size(key.get()));
        std::string padded;
        const unsigned char *in_ptr = reinterpret_cast<const unsigned char *>(plain.data());
        size_t in_len = plain.size();
        if (raw) {
            if (plain.size() > key_size) {
                return std::unexpected(std::string(tr("Could not prepare KuGou Music encrypted request")));
            }
            padded.assign(key_size, '\0');
            std::ranges::copy(plain, padded.begin());
            in_ptr = reinterpret_cast<const unsigned char *>(padded.data());
            in_len = key_size;
        }
        size_t size = key_size;
        std::string encrypted(size, '\0');
        if (EVP_PKEY_encrypt(rsa.get(), reinterpret_cast<unsigned char *>(encrypted.data()), &size, in_ptr, in_len) != 1) {
            return std::unexpected(std::string(tr("Could not prepare KuGou Music encrypted request")));
        }
        encrypted.resize(size);
        return encoding::hex(encrypted, upper);
    }

    std::string sign(const Params &query, std::string_view body, std::string_view salt) {
        size_t size = salt.size() * 2 + body.size();
        for (const auto &[name, value] : query) {
            size += name.size() + 1 + value.size();
        }
        std::string input;
        input.reserve(size);
        input += salt;
        for (const auto &[name, value] : query) {
            input += name;
            input += '=';
            input += value;
        }
        input += body;
        input += salt;
        return crypto::md5_hex(input);
    }

    net::Request request(std::string url, const Params &query, std::optional<std::string> body, std::string_view salt, std::vector<std::string> headers,
                         std::string_view content_type) {
        if (!query.empty()) {
            url += '?' + encoding::query_string(query);
        }
        if (!salt.empty()) {
            url += query.empty() ? "?signature=" : "&signature=";
            url += sign(query, body ? std::string_view(*body) : std::string_view{}, salt);
        }
        if (body) {
            headers.emplace_back(std::format("Content-Type: {}", content_type));
        }
        return {.url = std::move(url), .body = std::move(body), .headers = std::move(headers)};
    }

    bool Client::logged_in() const {
        return !get("userid").empty() && !get("token").empty();
    }

    Params Client::common() const {
        return common(edition());
    }

    Params Client::common(Edition target) const {
        const auto &prof = edition_profile(target);
        const std::string_view dfid = target == edition() && !get("dfid").empty() ? std::string_view(get("dfid")) : std::string_view("-");
        return {{"dfid", std::string(dfid)},
                {"mid", get("mid")},
                {"uuid", "-"},
                {"appid", std::string(prof.appid)},
                {"clientver", std::string(prof.clientver)},
                {"clienttime", std::to_string(unix_timestamp())}};
    }

    std::vector<std::string> Client::headers(const Params &query, std::string_view router) const {
        std::vector<std::string> out{"dfid: " + query.at("dfid"), "mid: " + query.at("mid"), "clienttime: " + query.at("clienttime"),
                                     "User-Agent: Android712-AndroidPhone-11451-376-0-FeeCacheUpdate-wifi"};
        if (!router.empty()) {
            out.emplace_back("x-router: " + std::string(router));
        }
        return out;
    }

    Result<net::Request> Client::device_request(std::string_view secret) const {
        auto query = common();
        if (logged_in()) {
            query.insert({{"userid", get("userid")}, {"token", get("token")}});
        }
        auto p = rsa_portrait(secret, logged_in() ? json::Value(get("userid")) : json::Value(0), get("token"), false, edition());
        if (!p) {
            return std::unexpected(std::string(tr("Could not prepare KuGou Music device registration")));
        }
        query.insert({{"part", "1"}, {"platid", "1"}, {"p", std::move(*p)}});

        // Register this Linux client with its persistent ID; no phone hardware or sensor data is claimed.
        json::Value device{{"availableRamSize", 0}, {"availableRomSize", 0},    {"availableSDSize", 0}, {"basebandVer", ""}, {"batteryLevel", 0}, {"batteryStatus", 1},
                           {"brand", "Linux"},      {"buildSerial", "unknown"}, {"device", "lyren"},    {"imei", ""},        {"imsi", ""},        {"manufacturer", ""},
                           {"uuid", get("mid")}};
        for (auto sensor : {"accelerometer", "gravity", "gyroscope", "light", "magnetic", "orientation", "pressure", "step_counter", "temperature"}) {
            device[sensor] = false;
            device[std::string(sensor) + "Value"] = "";
        }
        const auto body = aes_encrypt(secret, json::write(device));
        return request("https://userservice.kugou.com/risk/v3/r_register_dev", query, encoding::base64(body), sign_salt(), headers(query), "application/x-www-form-urlencoded");
    }

    Result<net::Request> Client::cloud_request(std::string url, std::string_view plain_body, std::string_view secret, bool signed_base64) const {
        auto query = common();
        auto p = rsa_portrait(secret, logged_in() ? json::Value(get("userid")) : json::Value(0), get("token"), true, edition());
        if (!p) {
            return std::unexpected(p.error());
        }
        const auto &clienttime = query.at("clienttime");
        query["key"] = params_key(query, clienttime);
        query["p"] = std::move(*p);
        const auto encrypted = aes_encrypt(secret, plain_body);
        if (signed_base64) {
            query.insert({{"last_area", "gztx"}, {"last_time", clienttime}, {"userid", get("userid")}, {"token", get("token")}});
            return request(std::move(url), query, encoding::base64(encrypted), sign_salt(), headers(query, "cloudlist.service.kugou.com"), "application/x-www-form-urlencoded");
        }
        query.erase("uuid");
        auto hdrs = headers(query, "cloudlist.service.kugou.com");
        hdrs.insert(hdrs.end(), {"kg-rc: 1", "kg-thash: 5d816a0", "kg-rec: 1", "kg-rf: B9EDA08A64250DEFFBCADDEE00F8F25F"});
        return request(std::move(url), query, encrypted, {}, std::move(hdrs), "application/json;charset=utf-8");
    }

    Result<std::string> decrypt_cloud_response(std::string_view body, std::string_view secret) {
        // Service errors may be plain JSON; successful encrypted replies are raw or Base64 AES-CBC JSON bytes.
        if (parse_json(body)) {
            return std::string(body);
        }
        const auto digest = crypto::md5_hex(secret);
        const std::string_view view(digest);
        if (auto decoded = crypto::aes_cbc_decrypt(view.substr(0, 16), view.substr(16, 16), body); decoded && parse_json(*decoded)) {
            return std::move(*decoded);
        }
        if (const auto raw = encoding::unbase64(body); !raw.empty()) {
            if (auto decoded = crypto::aes_cbc_decrypt(view.substr(0, 16), view.substr(16, 16), raw); decoded && parse_json(*decoded)) {
                return std::move(*decoded);
            }
        }
        return std::unexpected(std::string(tr("KuGou Music returned an unreadable encrypted response")));
    }

    Result<std::string> parse_device_response(std::string_view body, std::string_view secret) {
        auto parsed = decrypt_cloud_json(body, secret);
        if (!parsed) {
            return std::unexpected(std::string(tr("KuGou Music returned an invalid device registration")));
        }
        return check_response(std::move(*parsed), true).and_then(extract_dfid);
    }

    Task<Result<void>> Client::write_cloud(std::string url, std::string body, bool signed_base64) {
        const auto secret = random_secret();
        auto req = co_await ok(cloud_request(std::move(url), body, secret, signed_base64));
        auto reply = co_await ok(co_await send(std::move(req), net::Retry::never));
        auto parsed = co_await ok(decrypt_cloud_json(reply, secret));
        co_return check_response(std::move(parsed), true).transform([](const auto &) {});
    }

    void Client::ensure_mid() {
        if (get("mid").empty()) {
            session["mid"] = crypto::random_hex(32);
            if (on_session) {
                on_session();
            }
        }
    }

    Task<Result<void>> Client::ensure_account() {
        if (!logged_in()) {
            co_return std::unexpected("Sign in to KuGou Music and try again");
        }
        co_return co_await ensure_device();
    }

    Task<Result<void>> Client::ensure_device() {
        ensure_mid();
        if (!get("dfid").empty() && get("dfid") != "-") {
            co_return Result<void>{};
        }
        for (int attempt = 0; attempt < 2; ++attempt) {
            const std::string secret = random_secret();
            auto req = co_await ok(device_request(secret));
            auto reply = co_await ok(co_await send(std::move(req), net::Retry::never));
            auto raw = decrypt_cloud_json(reply, secret);
            if (!raw) {
                co_return std::unexpected(std::string(tr("KuGou Music returned an invalid device registration")));
            }
            auto checked = check_response(std::move(*raw), true);
            if (!checked) {
                co_return std::unexpected(std::move(checked).error());
            }
            if (auto dfid = extract_dfid(*checked)) {
                session["dfid"] = std::move(*dfid);
                if (on_session) {
                    on_session();
                }
                co_return Result<void>{};
            } else {
                // Retry once when KuGou returns status=1, error_code=0 with empty data (transient risk-cluster drop).
                const bool empty_data = json::field(*checked, "data").is_array() && json::field(*checked, "data").empty();
                if (attempt == 0 && empty_data) {
                    continue;
                }
                co_return std::unexpected(std::move(dfid).error());
            }
        }
        co_return std::unexpected(std::string(tr("KuGou Music returned an invalid device registration")));
    }

    Task<Result<std::string>> Client::send(net::Request req, net::Retry retry) {
        if (!base_url_.empty()) {
            req.url.replace(0, req.url.find('/', req.url.find("://") + 3), base_url_);
        }
        const auto generation = session_gen;
        auto reply = co_await net::fetch_retry(loop_, http_, std::move(req), retry);
        if (generation != session_gen) {
            co_return std::unexpected("KuGou Music session changed; retry the action");
        }
        if (!reply.error.empty()) {
            co_return std::unexpected("Network connection failed");
        }
        if (reply.status < 200 || reply.status >= 300) {
            co_return std::unexpected(std::format("KuGou Music request failed (HTTP {})", reply.status));
        }
        co_return std::move(reply.body);
    }

} // namespace lyren::kugou
