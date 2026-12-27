#pragma once
#include <array>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/env.hpp"
#include "app/images.hpp"
#include "app/model/accounts.hpp"
#include "app/model/browser.hpp"
#include "app/model/comments.hpp"
#include "app/model/library.hpp"
#include "app/model/local_playlists.hpp"
#include "app/model/pins.hpp"
#include "app/model/playback.hpp"
#include "app/model/social.hpp"
#include "app/model/updates.hpp"
#include "app/state.hpp"
#include "app/store.hpp"
#include "app/view/account_dialog.hpp"
#include "app/view/chrome.hpp"
#include "app/view/comments_view.hpp"
#include "app/view/desktop.hpp"
#include "app/view/dialogs.hpp"
#include "app/view/feed.hpp"
#include "app/view/pages.hpp"
#include "app/view/player_bar.hpp"
#include "app/view/profile.hpp"
#include "app/view/settings.hpp"
#include "app/view/side_panel.hpp"
#include "app/view/stage.hpp"
#include "app/view/tracks.hpp"
#include "audio/player.hpp"
#include "local/local.hpp"
#include "sys/bus.hpp"
#include "sys/gnome_extension.hpp"
#include "sys/portal_shortcuts.hpp"
#include "ui/layout.hpp"
#include "ui/shortcuts.hpp"
#include "ui/ui.hpp"

namespace lyren {

    struct WindowActions {
        std::move_only_function<void(bool)> set_fullscreen;
        std::move_only_function<bool() const> visible;
        std::move_only_function<void()> show;
        std::move_only_function<void()> close;
        std::move_only_function<void()> quit;
        std::move_only_function<uint32_t() const> input_serial;
        std::move_only_function<bool(std::string bytes, uint32_t serial)> copy_png;
        std::move_only_function<gfx::Readback(uint32_t width, uint32_t height, float scale, std::function_ref<void(ui::Painter &)>)> render_offscreen;
    };

    // What the window content needs from the app.
    struct ShellDeps {
        Loop &loop;
        net::Http &http;
        audio::Player &player;
        Providers providers;
        Images &images;
        Store *store = nullptr;
        const Config &config;
        // Applies one or more TOML setting changes atomically; config reflects them once this returns.
        std::move_only_function<void(std::span<const SettingChange>)> set_settings;
        // Live in-memory font preview while picking fonts; nullopt reverts to the saved config.
        std::move_only_function<void(std::optional<text::FontSpec>)> preview_fonts;
        std::move_only_function<void()> desktop_changed;
        std::move_only_function<void()> open_config;                  // in the user's editor
        std::move_only_function<void()> purge_data;                   // delete all Lyren data/config and quit
        std::move_only_function<void(std::string_view url)> open_url; // in the user's browser
        std::move_only_function<void()> redraw;                       // async results arrived
        std::move_only_function<double()> now;                        // the UI clock
        bool silent;                                                  // scripted runs: the stream volume stays 0
        Bus &bus;                                                     // for the media controls; get() is null without a session bus
        std::move_only_function<void(std::string_view token)> raise;  // bring the window forward
        local::LocalProvider *local = nullptr;                        // local music library provider (optional in tests)
        std::move_only_function<std::vector<std::pair<std::string, std::string>>()> list_outputs;
        WindowActions window;
    };

    // The window's content. It owns what the app knows (the models) and what it shows (the parts), lays the parts out,
    // and is where one part reaches another.
    class Shell {
    public:
        Shell(ShellDeps deps, SavedState saved);
        ~Shell();
        Shell(const Shell &) = delete;
        Shell &operator=(const Shell &) = delete;

        // Computes and advances this frame's sidebar width so the title bar and shell share the same seam.
        float sidebar_width(ui::Ui &ui, float total_w);
        // area: below the title bar. The now-playing stage covers the whole window in the stage theme.
        void draw(ui::Ui &ui, ui::Rect area, const ui::Theme &stage_theme);
        // Accent taken from the current cover, cross-faded after a change; returns fallback while idle or before the first cover loads.
        ui::Color accent(double now, bool dark, bool &animating, ui::Color fallback);
        // Immediate dark-surface cover accent without animation. When fetch is false, reuses the last resolved accent without triggering a cover download.
        ui::Color stage_accent(ui::Color fallback, bool fetch = false);
        // window: the size to remember, unless the window is maximized. flush_accounts: block to flush credentials on exit.
        void save(std::optional<std::pair<int, int>> window = {}, bool flush_accounts = false);

        // What the parts ask of the window and of each other.
        void changed(); // something worth saving changed
        // Back closes the listening view first, then returns through the pages.
        void back();
        void forward();
        bool compact() const {
            return compact_hyst_.active;
        }
        float page_alpha() const {
            return page_alpha_;
        }
        float page_dx() const {
            return page_dx_;
        }
        // This frame's stage theme.
        const ui::Theme &stage_theme() const {
            return *stage_theme_;
        }
        // Opens the comments on something in the panel. follows: the current song's, which the stage keeps up with.
        void open_comments(Source source, Subject subject, std::string id, std::string title, std::string cover, bool follows = false);
        bool comments_open(Source source, Subject subject, std::string_view id, bool follows = false) const;
        void toggle_comments(Source source, Subject subject, std::string id, std::string title, std::string cover, bool follows = false);
        void set_setting(std::string_view section, std::string_view key, std::string_view value) {
            const SettingChange one{section, key, value};
            set_settings_({&one, 1});
        }
        void set_settings(std::span<const SettingChange> changes) {
            set_settings_(changes);
        }
        bool can_switch_quality(const Track *track) const;
        void set_quality(Quality quality);
        std::vector<ui::MenuItem> quality_menu_items(ui::Ui &ui);
        void open_quality_menu(ui::Ui &ui, float x, float y);
        void set_speed(double speed);
        std::vector<ui::MenuItem> speed_menu_items();
        void open_speed_menu(ui::Ui &ui, float x, float y, bool align_right = false);
        void preview_fonts(std::optional<text::FontSpec> fonts) {
            if (preview_fonts_) {
                preview_fonts_(std::move(fonts));
            }
        }
        void open_config() {
            open_config_();
        }
        void purge_data() {
            if (purge_data_) {
                purge_data_();
            }
        }
        void open_url(std::string_view url) {
            if (open_url_) {
                open_url_(url);
            }
        }
        void desktop_changed() {
            desktop_changed_();
        }
        std::vector<std::pair<std::string, std::string>> list_outputs() {
            return list_outputs_ ? list_outputs_() : std::vector<std::pair<std::string, std::string>>{};
        }
        // Opens a supported share URL or local file/directory path. Returns false if unrecognized.
        bool open_uri(std::string_view input);
        // Opens one or more URIs/paths (share URLs, local audio files/directories, or playlist files).
        bool open_uris(std::span<const std::string> uris);
        // Opens the keyboard shortcut reference sheet modal.
        void show_shortcuts(ui::Ui &ui);
        void reload_shortcuts() {
            shortcuts = ShortcutMap::from(env.config.shortcuts);
        }

        WindowActions window;
        Env env;
        ShortcutMap shortcuts = ShortcutMap::from(env.config.shortcuts);
        ui::ThemeEnv theme_env;
        Images &images;
        Pins pins;
        Playback playback;
        Library library;
        Social social;
        Comments comments;
        Browser browser;
        Accounts accounts;
        LocalPlaylists local_playlists;
        Updates updates;
        local::LocalProvider *local = nullptr;
        GlobalShortcuts *global_shortcuts = nullptr;
        GnomeExtension *gnome_extension = nullptr;

        Chrome chrome;
        Pages pages;
        Tracks tracks;
        Dialogs dialogs;
        AccountDialog account;
        SettingsPage settings;
        ProfileView profile;
        PostFeed feed;
        SidePanel panel;
        CommentsView comments_view;
        PlayerBar bar;
        Stage stage;
        DesktopLyrics desktop;

    private:
        void sync_frame(ui::Ui &ui);
        void sync_stage_comments();
        Task<void> open_song_link(uint64_t gen, Source source, std::string id);
        Task<void> open_local_paths(uint64_t gen, std::vector<std::string> paths);
        void page(ui::Ui &ui, ui::Rect area);
        void keys(ui::Ui &ui);

        struct PendingImport {
            std::string content;
            std::string name;
            std::filesystem::path base_dir;
        };
        std::shared_ptr<int> life_ = std::make_shared<int>(0);
        uint64_t uri_gen_ = 0;
        std::move_only_function<void(std::span<const SettingChange>)> set_settings_;
        std::move_only_function<void(std::optional<text::FontSpec>)> preview_fonts_;
        std::move_only_function<void()> open_config_, desktop_changed_, purge_data_;
        std::move_only_function<void(std::string_view)> open_url_;
        std::move_only_function<std::vector<std::pair<std::string, std::string>>()> list_outputs_;
        std::optional<PendingImport> pending_import_;
        const ui::Theme *stage_theme_ = nullptr;
        ui::Hysteresis compact_hyst_;
        bool side_compact_ = false;
        bool side_w_ready_ = false;
        float side_w_ = 220.f;
        bool recording_shortcut_ = false;
        uint64_t visit_ = 0; // the page visit on show last frame
        Page last_page_ = Page::recommend;
        float page_alpha_ = 1.f;
        float page_dx_ = 0.f;
        Loop::TimerId save_timer_ = 0;
        Loop::TimerId update_timer_ = 0;
        StateCache state_cache_;
        std::optional<std::pair<int, int>> window_;

        // The accent: the hue it follows, and where a change set off from, on light and on dark backgrounds.
        float accent_hue_ = -2;
        std::array<ui::Color, 2> accent_from_{};
        std::array<std::optional<ui::Color>, 2> accent_to_;
        double accent_time_ = -10;
    };

} // namespace lyren
