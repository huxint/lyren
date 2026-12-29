#include "sys/config.hpp"

#include <sys/epoll.h>
#include <sys/inotify.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <glaze/toml.hpp>

#include "core/log.hpp"
#include "core/loop.hpp"
#include "core/string_map.hpp"
#include "sys/paths.hpp"

template <>
struct glz::meta<lyren::GpuChoice> {
    using enum lyren::GpuChoice;
    static constexpr auto value = enumerate(integrated, discrete);
};
template <>
struct glz::meta<lyren::Quality> {
    using enum lyren::Quality;
    static constexpr auto value = enumerate(standard, higher, exhigh, lossless, hires, master);
};
template <>
struct glz::meta<lyren::TrialMode> {
    using enum lyren::TrialMode;
    static constexpr auto value = enumerate(skip, play);
};
template <>
struct glz::meta<lyren::ThemeMode> {
    using enum lyren::ThemeMode;
    static constexpr auto value = enumerate(dark, light, system);
};

template <>
struct glz::meta<lyren::ProgressStyle> {
    using enum lyren::ProgressStyle;
    static constexpr auto value = enumerate(wave, line);
};
template <>
struct glz::meta<lyren::LyricAlign> {
    using enum lyren::LyricAlign;
    static constexpr auto value = enumerate(center, left);
};
template <>
struct glz::meta<lyren::Language> {
    using enum lyren::Language;
    static constexpr auto value = enumerate(en, zh);
};
template <>
struct glz::meta<lyren::LocalAlbumGroup> {
    using enum lyren::LocalAlbumGroup;
    static constexpr auto value = enumerate(tag, folder, album);
};
template <>
struct glz::meta<lyren::LocalAlbumSort> {
    using enum lyren::LocalAlbumSort;
    static constexpr auto value = enumerate(title, artist, date, modified);
};

namespace lyren {

    static const unsigned char default_config[] = {
#embed "default-config.toml"
    };

    std::string_view default_config_text() {
        return {reinterpret_cast<const char *>(default_config), sizeof default_config};
    }

    std::expected<Config, std::string> parse_config(std::string_view toml) {
        Config c;
        std::string buf(toml);
        if (auto ec = glz::read<glz::opts{.format = glz::TOML}>(c, buf)) {
            return std::unexpected(glz::format_error(ec, buf));
        }
        c.interface.scroll_speed = clamp_scroll_speed(c.interface.scroll_speed);
        c.playback.crossfade = clamp_crossfade(c.playback.crossfade);
        return c;
    }

    // glaze reports "line:col: code" followed by the offending line.
    std::string describe_config_error(const std::string &err) {
        auto nl = err.find('\n');
        std::string head = err.substr(0, nl), context;
        if (nl != std::string::npos) {
            auto end = err.find('\n', nl + 1);
            context = err.substr(nl + 1, end == std::string::npos ? std::string::npos : end - nl - 1);
            context.erase(0, context.find_first_not_of(' '));
        }
        auto colon = head.find(':');
        std::string line = head.substr(0, colon);
        std::string code = head.substr(head.find(": ") == std::string::npos ? head.size() : head.find(": ") + 2);
        return std::format("Config line {} is invalid ({}): {}; previous settings were kept", line, code, context);
    }

    static size_t value_size(std::string_view text) {
        char quote = 0;
        bool multiline = false;
        int depth = 0;
        bool in_comment = false;
        size_t end = 0;
        for (; end < text.size(); ++end) {
            const char c = text[end];
            if (in_comment) {
                if (c == '\n') {
                    in_comment = false;
                    if (depth == 0) {
                        break;
                    }
                }
                continue;
            }
            if (quote) {
                if (multiline) {
                    if (c == quote && end + 2 < text.size() && text[end + 1] == quote && text[end + 2] == quote) {
                        end += 2;
                        // TOML allows 1 or 2 trailing quotes directly before the closing delimiter.
                        while (end + 1 < text.size() && text[end + 1] == quote) {
                            ++end;
                        }
                        quote = 0;
                        multiline = false;
                    } else if (quote == '"' && c == '\\' && end + 1 < text.size()) {
                        ++end;
                    }
                } else {
                    if (c == quote) {
                        quote = 0;
                    } else if (quote == '"' && c == '\\' && end + 1 < text.size()) {
                        ++end;
                    }
                }
                continue;
            }
            if (c == '#') {
                if (depth == 0) {
                    break;
                }
                in_comment = true;
            } else if (c == '"' || c == '\'') {
                quote = c;
                if (end + 2 < text.size() && text[end + 1] == c && text[end + 2] == c) {
                    multiline = true;
                    end += 2;
                }
            } else if (c == '[' || c == '{') {
                ++depth;
            } else if ((c == ']' || c == '}') && depth > 0) {
                --depth;
            } else if (c == '\n' && depth == 0) {
                break;
            }
        }
        return trim(text.substr(0, end)).size();
    }

    std::string set_config_value(std::string_view toml, std::string_view section, std::string_view key, std::string_view value) {
        std::string line = std::format("{} = {}", key, value);
        std::string_view current;               // "" before the first header
        size_t insert = std::string_view::npos; // end of the section's header or last setting
        for (size_t pos = 0; pos < toml.size();) {
            size_t end = std::min(toml.find('\n', pos), toml.size());
            std::string_view l = trim(toml.substr(pos, end - pos));
            if (l.starts_with('[')) {
                current = trim(l.substr(1, l.find(']') - 1));
                if (current == section) {
                    insert = end;
                }
            } else if (!l.empty() && !l.starts_with('#')) {
                if (current == section && l.starts_with(key) && trim(l.substr(key.size())).starts_with('=')) {
                    auto old = l.substr(l.find('=') + 1);
                    old.remove_prefix(std::min(old.find_first_not_of(" \t"), old.size()));
                    const size_t begin = static_cast<size_t>(old.data() - toml.data());
                    const size_t span = value_size(toml.substr(begin));
                    if (value.empty()) {
                        const size_t del_end = std::min(toml.find('\n', begin + span), toml.size());
                        return std::string(toml.substr(0, pos)) + std::string(toml.substr(std::min(del_end + 1, toml.size())));
                    }
                    return std::format("{}{}{}", toml.substr(0, begin), value, toml.substr(begin + span));
                }
                // Advance past multiline array/string values in EVERY section so inner lines aren't misread as headers or keys.
                if (const size_t eq = l.find('='); eq != std::string_view::npos) {
                    auto rhs = l.substr(eq + 1);
                    rhs.remove_prefix(std::min(rhs.find_first_not_of(" \t"), rhs.size()));
                    const size_t begin = static_cast<size_t>(rhs.data() - toml.data());
                    const size_t span = value_size(toml.substr(begin));
                    end = std::min(toml.find('\n', begin + span), toml.size());
                }
                if (current == section) {
                    insert = end;
                }
            }
            pos = end + 1;
        }
        if (value.empty()) {
            return std::string(toml);
        }
        if (insert != std::string_view::npos) {
            return std::format("{}\n{}{}", toml.substr(0, insert), line, toml.substr(insert));
        }
        std::string out(toml);
        if (!out.empty() && out.back() != '\n') {
            out += '\n';
        }
        std::format_to(std::back_inserter(out), "\n[{}]\n{}\n", section, line);
        return out;
    }

    static bool is_subsonic_array_header(std::string_view line) {
        if (!line.starts_with("[[")) {
            return false;
        }
        const size_t close = line.find("]]");
        return close != std::string_view::npos && trim(line.substr(2, close - 2)) == "subsonic";
    }

    std::string set_subsonic_servers(std::string_view toml, std::span<const Config::SubsonicServer> servers) {
        std::string out;
        out.reserve(toml.size() + servers.size() * 96);
        bool skipping = false;
        for (size_t pos = 0; pos < toml.size();) {
            size_t end = std::min(toml.find('\n', pos), toml.size());
            const std::string_view raw_line = toml.substr(pos, end - pos);
            const std::string_view l = trim(raw_line);
            if (l.starts_with('[')) {
                skipping = is_subsonic_array_header(l);
                if (skipping) {
                    // Trim a single blank line directly above the removed [[subsonic]] header.
                    while (out.ends_with("\n\n")) {
                        out.pop_back();
                    }
                    pos = end + 1;
                    continue;
                }
            } else if (!l.empty() && !l.starts_with('#')) {
                if (const size_t eq = l.find('='); eq != std::string_view::npos) {
                    auto rhs = l.substr(eq + 1);
                    rhs.remove_prefix(std::min(rhs.find_first_not_of(" \t"), rhs.size()));
                    const size_t begin = static_cast<size_t>(rhs.data() - toml.data());
                    const size_t span = value_size(toml.substr(begin));
                    end = std::min(toml.find('\n', begin + span), toml.size());
                }
            }
            if (!skipping) {
                out.append(toml.substr(pos, std::min(end + 1, toml.size()) - pos));
            }
            pos = end + 1;
        }
        while (out.ends_with("\n\n")) {
            out.pop_back();
        }
        for (const auto &s : servers) {
            if (!out.empty() && out.back() != '\n') {
                out.push_back('\n');
            }
            if (!out.empty()) {
                out.push_back('\n');
            }
            std::format_to(std::back_inserter(out), "[[subsonic]]\nid = {}\nname = {}\nurl = {}\n", toml_quote(s.id), toml_quote(s.name), toml_quote(s.url));
            if (!s.username.empty()) {
                std::format_to(std::back_inserter(out), "username = {}\n", toml_quote(s.username));
            }
        }
        return out;
    }

    std::string make_subsonic_id(std::string_view name, std::string_view url, std::span<const Config::SubsonicServer> existing) {
        auto slugify = [](std::string_view text) {
            std::string out;
            bool dash = false;
            for (unsigned char c : text) {
                if (c >= 'A' && c <= 'Z') {
                    out.push_back(static_cast<char>(c - 'A' + 'a'));
                    dash = false;
                } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') {
                    out.push_back(static_cast<char>(c));
                    dash = false;
                } else if (!out.empty() && !dash) {
                    out.push_back('-');
                    dash = true;
                }
                if (out.size() >= 32) {
                    break;
                }
            }
            while (out.ends_with('-')) {
                out.pop_back();
            }
            return out;
        };
        std::string base = slugify(name);
        if (base.empty()) {
            std::string_view host = url;
            if (const auto scheme = host.find("://"); scheme != host.npos) {
                host.remove_prefix(scheme + 3);
            }
            host = host.substr(0, host.find_first_of("/:"));
            base = slugify(host);
        }
        if (base.empty()) {
            base = "server";
        }
        auto taken = [&](std::string_view candidate) {
            return std::ranges::any_of(existing, [&](const Config::SubsonicServer &s) {
                return s.id == candidate;
            });
        };
        if (!taken(base)) {
            return base;
        }
        for (int n = 2;; ++n) {
            std::string cand = std::format("{}-{}", base, n);
            if (!taken(cand)) {
                return cand;
            }
        }
    }

    audio::EqSettings Config::Playback::Eq::to_settings() const {
        audio::EqSettings out;
        out.enabled = enabled;
        out.preamp = static_cast<float>(preamp);
        bool all_zero = true;
        for (size_t i = 0; i < audio::eq_band_count; ++i) {
            out.bands[i] = static_cast<float>(bands[i]);
            all_zero &= std::abs(out.bands[i]) < 0.01f;
        }
        if (all_zero && !preset.empty() && preset != "flat" && preset != "custom") {
            if (const auto *p = audio::find_eq_preset(preset)) {
                out.bands = p->bands;
            }
        }
        return out;
    }

    std::string toml_quote(std::string_view value) {
        std::string out;
        out.reserve(value.size() + 2);
        out.push_back('"');
        for (unsigned char ch : value) {
            switch (ch) {
                case '\\':
                    out += "\\\\";
                    break;
                case '"':
                    out += "\\\"";
                    break;
                case '\n':
                    out += "\\n";
                    break;
                case '\r':
                    out += "\\r";
                    break;
                case '\t':
                    out += "\\t";
                    break;
                default:
                    if (ch < 0x20 || ch == 0x7f) {
                        std::format_to(std::back_inserter(out), "\\u{:04x}", ch);
                    } else {
                        out.push_back(static_cast<char>(ch));
                    }
                    break;
            }
        }
        out.push_back('"');
        return out;
    }

    ConfigFile load_config() {
        ConfigFile f{.path = paths::config_dir() / "config.toml"};
        if (!std::filesystem::exists(f.path)) {
            std::ofstream(f.path) << default_config_text();
            log::info("wrote default config to {}", f.path.string());
        }
        std::ifstream in(f.path, std::ios::binary | std::ios::ate);
        if (const auto sz = in.tellg(); sz > 0) {
            f.text.resize(static_cast<size_t>(sz));
            in.seekg(0);
            in.read(f.text.data(), sz);
            f.text.resize(static_cast<size_t>(in.gcount()));
        }
        if (auto c = parse_config(f.text)) {
            f.config = std::move(*c);
        } else {
            f.error = c.error();
        }
        return f;
    }

    Result<void> save_settings(ConfigFile &f, std::span<const SettingChange> changes) {
        errno = 0;
        std::ifstream in(f.path);
        if (!in && errno != ENOENT) {
            return std::unexpected(std::format("Settings were not saved: could not read {} ({})", f.path.string(), std::strerror(errno)));
        }
        std::string text = in ? std::string{std::istreambuf_iterator<char>(in), {}} : std::string(default_config_text());
        for (const auto &change : changes) {
            text = set_config_value(text, change.section, change.key, change.value);
        }
        auto c = parse_config(text);
        if (!c) {
            return std::unexpected(describe_config_error(c.error()));
        }
        if (const std::string err = paths::atomic_write_file(f.path, text); !err.empty()) {
            return std::unexpected("Settings were not saved: " + err);
        }
        f.config = std::move(*c);
        f.error.clear();
        f.text = std::move(text);
        return {};
    }

    Result<void> save_subsonic_servers(ConfigFile &f, std::span<const Config::SubsonicServer> servers) {
        errno = 0;
        std::ifstream in(f.path);
        if (!in && errno != ENOENT) {
            return std::unexpected(std::format("Settings were not saved: could not read {} ({})", f.path.string(), std::strerror(errno)));
        }
        std::string text = in ? std::string{std::istreambuf_iterator<char>(in), {}} : std::string(default_config_text());
        text = set_subsonic_servers(text, servers);
        auto c = parse_config(text);
        if (!c) {
            return std::unexpected(describe_config_error(c.error()));
        }
        if (const std::string err = paths::atomic_write_file(f.path, text); !err.empty()) {
            return std::unexpected("Settings were not saved: " + err);
        }
        f.config = std::move(*c);
        f.error.clear();
        f.text = std::move(text);
        return {};
    }

    void ConfigWatcher::rebind_themes() {
        if (themes_wd_ >= 0) {
            inotify_rm_watch(fd_, themes_wd_);
            themes_wd_ = -1;
        }
        const auto dir = path_.parent_path() / "themes";
        themes_wd_ = inotify_add_watch(fd_, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR);
    }

    ConfigWatcher::ConfigWatcher(Loop &loop, std::filesystem::path path, std::move_only_function<void(bool themes_changed)> on_change)
    : loop_(loop),
      path_(std::move(path)),
      on_change_(std::move(on_change)),
      fd_(inotify_init1(IN_CLOEXEC | IN_NONBLOCK)) {
        if (fd_ < 0) {
            return;
        }
        // Editors save by rename, so watch the config directory (which also catches themes/ creation and replacement).
        dir_wd_ = inotify_add_watch(fd_, path_.parent_path().c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_MOVED_FROM);
        rebind_themes();
        loop_.watch(fd_, EPOLLIN, [this](uint32_t) {
            alignas(inotify_event) std::array<char, 4096> buf;
            bool hit = false, themes = false, rebind = false;
            ssize_t n;
            while ((n = read(fd_, buf.data(), buf.size())) > 0) {
                for (char *p = buf.data(); p < buf.data() + n;) {
                    auto *e = reinterpret_cast<inotify_event *>(p);
                    const std::string_view name = e->len ? std::string_view(e->name) : std::string_view{};
                    if (e->wd == dir_wd_) {
                        rebind |= name == "themes";
                        hit |= name == path_.filename();
                    } else if (e->wd == themes_wd_ && themes_wd_ >= 0) {
                        rebind |= (e->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) != 0;
                        themes |= name.ends_with(".toml");
                    } else if (e->mask & IN_Q_OVERFLOW) {
                        rebind = true;
                    }
                    p += sizeof(inotify_event) + e->len;
                }
            }
            if (rebind) {
                rebind_themes();
                themes = true;
            }
            if (!hit && !themes) {
                return;
            }
            themes_changed_ |= themes;
            loop_.cancel(pending_);
            pending_ = loop_.after(150ms, [this] {
                on_change_(std::exchange(themes_changed_, false));
            });
        });
    }

    ConfigWatcher::~ConfigWatcher() {
        if (fd_ >= 0) {
            loop_.unwatch(fd_);
            close(fd_);
        }
        loop_.cancel(pending_);
    }

} // namespace lyren
