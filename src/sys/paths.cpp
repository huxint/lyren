#include "sys/paths.hpp"

#include <systemd/sd-path.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <string_view>

#include "core/encoding.hpp"
#include "core/string_map.hpp"
#include "core/time.hpp"

namespace lyren::paths {

    namespace {
        struct CachedXdg {
            std::mutex m;
            std::string env_key;
            std::filesystem::path dir;
        };

        std::filesystem::path system_path(uint64_t type, const char *suffix = nullptr) {
            std::unique_ptr<char, decltype(&std::free)> path(nullptr, &std::free);
            if (int r = sd_path_lookup(type, suffix, std::out_ptr(path)); r < 0) {
                throw std::system_error(-r, std::generic_category(), "sd_path_lookup");
            }
            return path.get();
        }

        std::filesystem::path cached_xdg(CachedXdg &slot, uint64_t type, const char *env_var) {
            const char *v = std::getenv(env_var);
            const char *h = std::getenv("HOME");
            const std::string_view sv = v ? v : "";
            const std::string_view hv = h ? h : "";
            std::lock_guard lock(slot.m);
            if (!slot.dir.empty() && slot.env_key.size() == sv.size() + 1 + hv.size() && slot.env_key.starts_with(sv) && slot.env_key[sv.size()] == '\0' &&
                std::string_view(slot.env_key).substr(sv.size() + 1) == hv) {
                return slot.dir;
            }
            std::filesystem::path dir = system_path(type, "lyren");
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            slot.env_key.clear();
            slot.env_key.reserve(sv.size() + 1 + hv.size());
            slot.env_key.append(sv);
            slot.env_key.push_back('\0');
            slot.env_key.append(hv);
            slot.dir = dir;
            return dir;
        }
    } // namespace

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

    std::string file_uri(const std::filesystem::path &path) {
        const std::string raw = path.string();
        std::string out = "file://";
        out.reserve(out.size() + raw.size());
        size_t pos = 0;
        while (pos < raw.size()) {
            const size_t slash = raw.find('/', pos);
            const size_t end = slash == raw.npos ? raw.size() : slash;
            encoding::append_url_encoded(out, std::string_view(raw).substr(pos, end - pos));
            if (slash == raw.npos) {
                break;
            }
            out += '/';
            pos = slash + 1;
        }
        return out;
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
        static CachedXdg slot;
        return cached_xdg(slot, SD_PATH_USER_CONFIGURATION, "XDG_CONFIG_HOME");
    }
    std::filesystem::path state_dir() {
        static CachedXdg slot;
        return cached_xdg(slot, SD_PATH_USER_STATE_PRIVATE, "XDG_STATE_HOME");
    }
    std::filesystem::path cache_dir() {
        static CachedXdg slot;
        return cached_xdg(slot, SD_PATH_USER_STATE_CACHE, "XDG_CACHE_HOME");
    }
    std::filesystem::path data_home() {
        return system_path(SD_PATH_USER_SHARED, nullptr);
    }
    UserDataDirs user_data_dirs() {
        return {
            .config = system_path(SD_PATH_USER_CONFIGURATION, "lyren"),
            .state = system_path(SD_PATH_USER_STATE_PRIVATE, "lyren"),
            .cache = system_path(SD_PATH_USER_STATE_CACHE, "lyren"),
            .gnome_extension = data_home() / "gnome-shell" / "extensions" / "lyren-lyrics@huxint.github.io",
        };
    }
    bool remove_user_data_dirs(const UserDataDirs &dirs) {
        bool ok = true;
        auto remove_entry = [&](const std::filesystem::path &p) {
            if (p.empty()) {
                return;
            }
            std::error_code ec;
            const auto st = std::filesystem::symlink_status(p, ec);
            if (ec || st.type() == std::filesystem::file_type::not_found) {
                return;
            }
            if (std::filesystem::is_symlink(st)) {
                std::filesystem::remove(p, ec);
            } else {
                std::filesystem::remove_all(p, ec);
            }
            if (ec) {
                ok = false;
            }
        };
        remove_entry(dirs.gnome_extension);
        remove_entry(dirs.cache);
        remove_entry(dirs.state);
        remove_entry(dirs.config);
        return ok;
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

    std::string atomic_write_file(const std::filesystem::path &path, std::string_view bytes) {
        static std::atomic<uint64_t> seq{0};
        const auto tmp = path.parent_path() / std::format(".tmp.{}.{}.{}", path.filename().string(), ::getpid(), ++seq);
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            out.close();
            if (!out) {
                std::error_code ec;
                std::filesystem::remove(tmp, ec);
                return "could not write " + tmp.string();
            }
        }
        if (std::rename(tmp.c_str(), path.c_str()) != 0) {
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
            return "could not replace " + path.string();
        }
        return {};
    }

} // namespace lyren::paths
