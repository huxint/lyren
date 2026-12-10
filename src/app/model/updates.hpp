#pragma once
#include <compare>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "app/env.hpp"
#include "app/state.hpp"

namespace lyren {

    // Build version from CMakeLists.txt (e.g. "0.1.2").
    std::string_view app_version();

    struct Version {
        int major = 0, minor = 0, patch = 0;
        std::string prerelease; // empty for stable releases

        bool operator==(const Version &) const = default;
        std::strong_ordering operator<=>(const Version &other) const;
    };

    // Parses "v0.1.2", "0.1.2", "1.0.0-rc.1+meta" into a SemVer triple and optional prerelease tag.
    std::optional<Version> parse_version(std::string_view text);
    // Extracts the release tag from a GitHub release URL or redirect Location header.
    std::optional<std::string> extract_release_tag(std::string_view url);

    // Checks GitHub Releases for newer stable versions without touching the rate-limited REST API.
    class Updates {
    public:
        enum class Status : uint8_t {
            idle,
            checking,
            up_to_date,
            available,
            failed
        };

        Updates(Env &env, std::string_view current = app_version(), std::string notified_version = {}, std::string endpoint = "https://github.com/huxint/lyren/releases/latest");
        ~Updates();
        Updates(const Updates &) = delete;
        Updates &operator=(const Updates &) = delete;

        Status status() const {
            return status_;
        }
        std::string_view current() const {
            return current_;
        }
        std::string_view latest() const {
            return latest_;
        }
        std::string_view release_url() const {
            return release_url_;
        }
        std::string_view notified_version() const {
            return notified_version_;
        }
        bool has_update() const {
            return status_ == Status::available;
        }
        void save(SavedStateView &to) const {
            to.notified_version = notified_version_;
        }
        void set_endpoint(std::string endpoint) {
            endpoint_ = std::move(endpoint);
        }

        // automatic: startup check fails silently and shows the toast at most once per version.
        void check(bool automatic = false);
        void open_release();

        std::move_only_function<void()> on_change;
        std::move_only_function<void(std::string_view url)> on_open;

    private:
        void finish(uint64_t gen, bool automatic, net::Response res);

        Env &env_;
        std::shared_ptr<int> life_ = std::make_shared<int>(0);
        std::string current_;
        std::string notified_version_;
        std::string endpoint_;
        Status status_ = Status::idle;
        std::string latest_;
        std::string release_url_;
        net::Http::Id req_ = 0;
        uint64_t gen_ = 0;
    };

} // namespace lyren
