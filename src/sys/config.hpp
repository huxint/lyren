#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "audio/eq.hpp"
#include "core/i18n.hpp"
#include "core/result.hpp"
#include "media/lyrics.hpp"
#include "media/quality.hpp"
#include "text/style.hpp"

namespace lyren {

    class Loop;

    enum class GpuChoice : uint8_t {
        integrated,
        discrete
    };
    enum class TrialMode : uint8_t {
        skip,
        play
    };
    enum class ThemeMode : uint8_t {
        dark,
        light,
        system
    };

    enum class ProgressStyle : uint8_t {
        wave,
        line
    };

    inline constexpr double min_scroll_speed = 0.5, max_scroll_speed = 3.0;
    inline double clamp_scroll_speed(double speed) {
        return std::isfinite(speed) ? std::clamp(speed, min_scroll_speed, max_scroll_speed) : 1.0;
    }
    inline constexpr int max_crossfade_seconds = 12;
    inline int clamp_crossfade(int seconds) {
        return std::clamp(seconds, 0, max_crossfade_seconds);
    }

    struct Config {
        struct Interface {
            Language language = Language::zh;
            ProgressStyle progress = ProgressStyle::wave;
            double scroll_speed = 1.0; // scroll step multiplier (0.5..3.0)
            bool close_to_background = false;
            bool check_updates = true;
        } interface;
        struct Gpu {
            GpuChoice device = GpuChoice::integrated;
        } gpu;
        struct Render {
            int max_fps = 0;
        } render;
        struct Playback {
            Quality quality = Quality::master; // default audio quality for tracks without a per-track preference
            TrialMode trial = TrialMode::skip;
            bool normalize = false;        // apply the loudness gain the service reports for each track
            int cache_size = 512;          // persistent audio cache limit in MiB; 0 disables keeping tracks on disk
            bool auto_fallback = false;    // match and play from another platform when unavailable
            bool lyric_fallback = true;    // match and load lyrics from another platform when missing or lacking word timing
            std::string output_device;     // PipeWire Audio/Sink node.name; empty follows the system default
            bool exclusive = false;        // request exclusive PipeWire sink access while playing (also matches sample rate)
            bool rate_passthrough = false; // request PipeWire to match the track sample rate
            int crossfade = 0;             // crossfade duration in seconds (0 = gapless, 1..12)
            struct Eq {
                bool enabled = false;
                std::string preset = "flat";
                double preamp = 0.0;
                std::array<double, audio::eq_band_count> bands{};
                bool operator==(const Eq &) const = default;
                audio::EqSettings to_settings() const;
            } eq;
        } playback;
        struct Theme {
            ThemeMode mode = ThemeMode::dark;
            std::string dark_scheme = "obsidian";
            std::string light_scheme = "paper";
            std::string accent = "auto";
            double font_size = 14;
            double radius = 10;
            double motion = 1.0;
            text::FontSpec fonts;
            struct Colors {
                std::optional<std::string> bg, surface, elevated, border, text, text_dim, danger;
                bool operator==(const Colors &) const = default;
            } colors;
        } theme;
        struct DesktopLyrics {
            double font_size = 30;
            std::string highlight = "accent";
            std::string color = "#ffffff";
            std::string outline = "#000000a0";
            double opacity = 1.0; // overall overlay opacity, 0.2..1.0
            int lines = 2;        // 1 or 2 lines in floating mode
            LyricAlign align = LyricAlign::center;
            bool auto_hide = false; // fade out floating lyrics when paused or without lyrics
            std::string output;     // Wayland output name (empty = compositor default)
            struct Island {
                bool cover = true, progress = true; // the ring goes round the cover, so it needs it
                bool translation = false;           // show lyric translation when expanded
            } island;
        } desktop_lyrics;
        struct Local {
            std::vector<std::string> folders; // local music library folders to scan
            LocalAlbumGroup album_group = LocalAlbumGroup::tag;
            LocalAlbumSort album_sort = LocalAlbumSort::title;
            bool operator==(const Local &) const = default;
        } local;
        struct SubsonicServer {
            std::string id;       // unique instance slug (ASCII [a-z0-9_-])
            std::string name;     // display name shown in platform switcher
            std::string url;      // server base URL (secrets stay in encrypted credentials store)
            std::string username; // optional username hint for reconnect
            bool operator==(const SubsonicServer &) const = default;
        };
        std::vector<SubsonicServer> subsonic;
        struct Shortcuts {
            bool single_key = true; // allow single-key shortcuts without Ctrl/Alt/Super
            std::string play_pause = "Space";
            std::string seek_back = "Left";
            std::string seek_forward = "Right";
            std::string seek_chorus;
            std::string previous = "Ctrl+Left";
            std::string next = "Ctrl+Right";
            std::string volume_up = "Up";
            std::string volume_down = "Down";
            std::string mute = "M";
            std::string stage = "L";
            std::string fullscreen = "F11";
            std::string queue = "Q";
            std::string comments = "C";
            std::string desktop_lyrics = "D";
            std::string search = "/";
            std::string shortcuts = "?";
            std::string quit = "Ctrl+Q";
            bool operator==(const Shortcuts &) const = default;
        } shortcuts;
    };

    // Parses TOML; the error string includes the line and column.
    std::expected<Config, std::string> parse_config(std::string_view toml);
    std::string_view default_config_text();
    // A parse error as a message for the user.
    std::string describe_config_error(const std::string &err);

    // Formats a basic TOML string literal ("..."), escaping backslashes, quotes, and control characters.
    std::string toml_quote(std::string_view value);

    // Sets key in [section] to value (TOML syntax), keeping the rest of the text and its comments. A missing key goes
    // after the section's last setting, a missing section at the end. An empty value removes the key.
    std::string set_config_value(std::string_view toml, std::string_view section, std::string_view key, std::string_view value);
    // Replaces all [[subsonic]] array-of-table blocks in toml while keeping all other sections and comments intact.
    std::string set_subsonic_servers(std::string_view toml, std::span<const Config::SubsonicServer> servers);
    // Builds a unique ASCII slug for a new Subsonic server from its name or URL host.
    std::string make_subsonic_id(std::string_view name, std::string_view url, std::span<const Config::SubsonicServer> existing);

    // Loads ~/.config/lyren/config.toml, writing the commented default on first run.
    struct ConfigFile {
        std::filesystem::path path;
        Config config;
        std::string error; // last load error; config keeps the previous good value
        std::string text;  // as last read or written, so saving the same text again changes nothing
    };
    struct SettingChange {
        std::string_view section, key, value;
    };

    ConfigFile load_config();
    // Writes one or more settings into the file in a single atomic replace and reloads f.config from the new text.
    // The file is left alone when the result does not parse, e.g. because of a broken hand edit elsewhere.
    Result<void> save_settings(ConfigFile &f, std::span<const SettingChange> changes);
    // Replaces [[subsonic]] entries in config.toml atomically and reloads f.config.
    Result<void> save_subsonic_servers(ConfigFile &f, std::span<const Config::SubsonicServer> servers);

    // Watches config.toml and its sibling themes/*.toml directory, calling on_change after saves (debounced).
    class ConfigWatcher {
    public:
        ConfigWatcher(Loop &loop, std::filesystem::path path, std::move_only_function<void(bool themes_changed)> on_change);
        ~ConfigWatcher();

    private:
        void rebind_themes();

        Loop &loop_;
        std::filesystem::path path_;
        std::move_only_function<void(bool themes_changed)> on_change_;
        int fd_;
        bool themes_changed_ = false;
        int dir_wd_ = -1;
        int themes_wd_ = -1;
        uint64_t pending_ = 0;
    };

} // namespace lyren
