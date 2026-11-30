#include "sys/paths.hpp"

#include <systemd/sd-path.h>

#include <cerrno>
#include <cstdlib>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <string_view>

#include "core/encoding.hpp"
#include "core/string_map.hpp"
#include "core/time.hpp"

namespace lyren::paths {

    std::filesystem::path expand_user_path(std::string_view input) {
        input = trim(input);
        if (input.starts_with("file://")) {
            input.remove_prefix(7);
            if (input.starts_with("localhost/")) {
                input.remove_prefix(9);
            }
            return encoding::url_decode(input);
        }
        if (input == "~" || input.starts_with("~/")) {
            if (const char *home = std::getenv("HOME"); home && *home) {
                return input.size() <= 2 ? std::filesystem::path(home) : std::filesystem::path(home) / input.substr(2);
            }
        }
        return input;
    }

    static std::filesystem::path system_path(uint64_t type, const char *suffix = nullptr) {
        std::unique_ptr<char, decltype(&std::free)> path(nullptr, &std::free);
        if (int r = sd_path_lookup(type, suffix, std::out_ptr(path)); r < 0) {
            throw std::system_error(-r, std::generic_category(), "sd_path_lookup");
        }
        return path.get();
    }

    static std::filesystem::path xdg(uint64_t type) {
        auto dir = system_path(type, "lyren");
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        return dir;
    }

    static std::filesystem::path xdg_user_dir(const char *name, std::string_view fallback) {
        if (const char *dir = std::getenv(name); dir && *dir == '/') {
            return std::filesystem::path(dir) / "Lyren";
        }
        const char *home = std::getenv("HOME");
        std::ifstream in(system_path(SD_PATH_USER_CONFIGURATION, "user-dirs.dirs"));
        for (std::string line; std::getline(in, line);) {
            auto value = trim(line);
            const auto eq = value.find('=');
            if (eq == value.npos || value.substr(0, eq) != name) {
                continue;
            }
            value.remove_prefix(eq + 1);
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
                value = value.substr(1, value.size() - 2);
            }
            if (value.starts_with("$HOME/") && home && *home) {
                return std::filesystem::path(home) / value.substr(6) / "Lyren";
            }
            if (value.starts_with('/')) {
                return std::filesystem::path(value) / "Lyren";
            }
        }
        return home && *home ? std::filesystem::path(home) / fallback / "Lyren" : std::filesystem::path{};
    }

    std::filesystem::path config_dir() {
        return xdg(SD_PATH_USER_CONFIGURATION);
    }
    std::filesystem::path state_dir() {
        return xdg(SD_PATH_USER_STATE_PRIVATE);
    }
    std::filesystem::path cache_dir() {
        return xdg(SD_PATH_USER_STATE_CACHE);
    }
    std::filesystem::path pictures_dir() {
        auto dir = xdg_user_dir("XDG_PICTURES_DIR", "Pictures");
        return dir.empty() ? cache_dir() / "pictures" : dir;
    }
    std::filesystem::path music_dir() {
        auto dir = xdg_user_dir("XDG_MUSIC_DIR", "Music");
        return dir.empty() ? state_dir() / "exports" : dir;
    }

    std::string save_unique_file(const std::filesystem::path &dir, std::string_view prefix, std::string_view ext, std::string_view bytes) {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (ec) {
            return {};
        }
        const auto [date, time] = local_calendar();
        const std::string stem = std::format("{}-{:%Y%m%d}-{:%H%M%S}", prefix, date, time);
        for (int n = 0; n < 1000; ++n) {
            const std::filesystem::path target = dir / (n == 0 ? std::format("{}.{}", stem, ext) : std::format("{}-{}.{}", stem, n, ext));
            std::ofstream out(target, std::ios::binary | std::ios::noreplace);
            if (!out.is_open()) {
                if (errno == EEXIST) {
                    continue;
                }
                return {};
            }
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            out.close();
            if (out.good()) {
                return target.filename().string();
            }
            std::filesystem::remove(target, ec);
            return {};
        }
        return {};
    }

} // namespace lyren::paths
