#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/json.hpp"
#include "core/result.hpp"
#include "core/string_map.hpp"
#include "core/task.hpp"
#include "net/http.hpp"

namespace lyren::bili {

    using Query = std::vector<std::pair<std::string, std::string>>;

    class Client {
    public:
        Client(Loop &loop, net::Http &http, std::string api = "https://api.bilibili.com", std::string passport = "https://passport.bilibili.com",
               std::string search = "https://s.search.bilibili.com");

        StringMap<std::string> session;
        std::move_only_function<void()> on_session;
        uint64_t session_gen = 0;

        const std::string &get(std::string_view key) const {
            return lyren::get(session, key);
        }
        bool logged_in() const;
        void load_session();
        void clear_login();

        Task<Result<json::Value>> get(std::string path, Query query, bool wbi);
        Task<Result<json::Value>> post(std::string path, Query form);
        Task<Result<json::Value>> get_url(std::string url);

        const std::string &api() const {
            return api_;
        }
        const std::string &passport() const {
            return passport_;
        }
        const std::string &search() const {
            return search_;
        }
        std::string cookie(std::string_view name) const {
            return cookies_.get(name, "api.bilibili.com");
        }

    private:
        Task<Result<void>> ensure_identity();
        Task<Result<std::string>> mixin(bool refresh);
        void remember(const net::CookieJar &before, const net::CookieJar &after);
        void touch();

        Loop &loop_;
        net::Http &http_;
        std::string api_, passport_, search_;
        net::CookieJar cookies_;
        std::string mixin_;
        int64_t mixin_until_ = 0;
    };

} // namespace lyren::bili
