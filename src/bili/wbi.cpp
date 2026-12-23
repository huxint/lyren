#include "bili/wbi.hpp"

#include <algorithm>
#include <array>

#include "core/crypto.hpp"
#include "core/encoding.hpp"

namespace lyren::bili {

    namespace {
        constexpr std::array<size_t, 64> mixin_index{
            46, 47, 18, 2,  53, 8,  23, 32, 15, 50, 10, 31, 58, 3,  45, 35, 27, 43, 5,  49, 33, 9,
            42, 19, 29, 28, 14, 39, 12, 38, 41, 13, 37, 48, 7,  16, 24, 55, 40, 61, 26, 17, 0,  1,
            60, 51, 30, 4,  22, 25, 54, 21, 56, 62, 6,  63, 57, 20, 34, 52, 59, 11, 36, 44,
        };

        std::string key_part(std::string_view url) {
            const auto slash = url.rfind('/');
            auto name = slash == url.npos ? url : url.substr(slash + 1);
            const auto dot = name.find('.');
            if (dot != name.npos) {
                name = name.substr(0, dot);
            }
            return std::string(name);
        }

        void filter_value(std::string &value) {
            std::erase_if(value, [](char c) {
                return c == '!' || c == '\'' || c == '(' || c == ')' || c == '*';
            });
        }
    } // namespace

    std::string mixin_key(std::string_view img_url, std::string_view sub_url) {
        const std::string raw = key_part(img_url) + key_part(sub_url);
        std::string key;
        key.reserve(32);
        for (const size_t index : mixin_index) {
            if (index < raw.size()) {
                key.push_back(raw[index]);
            }
            if (key.size() == 32) {
                break;
            }
        }
        return key.size() == 32 ? key : std::string{};
    }

    std::string sign_query(std::vector<std::pair<std::string, std::string>> params, std::string_view mixin, int64_t wts) {
        std::erase_if(params, [](const auto &item) {
            return item.first == "w_rid" || item.first == "wts";
        });
        for (auto &item : params) {
            filter_value(item.second);
        }
        params.emplace_back("wts", std::to_string(wts));
        std::ranges::sort(params, [](const auto &a, const auto &b) {
            return a.first < b.first;
        });
        std::string query = encoding::query_string(params);
        const std::string rid = crypto::md5_hex(query + std::string(mixin));
        if (!query.empty()) {
            query += '&';
        }
        query += "w_rid=";
        query += rid;
        return query;
    }

} // namespace lyren::bili
