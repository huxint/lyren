#include "app/view/shell.hpp"

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <fstream>
#include <inplace_vector>
#include <ranges>
#include <sstream>

#include "app/view/draw.hpp"
#include "sys/paths.hpp"
#include "core/i18n.hpp"
#include "ui/shortcuts.hpp"

namespace lyren {

    using ui::Rect;
    namespace ease = ui::ease;

    namespace {
        std::optional<std::filesystem::path> resolve_local_uri(std::string_view input) {
            std::string_view sv = trim(input);
            if (sv.empty()) {
                return std::nullopt;
            }
            if (!sv.starts_with("file://") && !sv.starts_with("~/") && !sv.starts_with('/')) {
                return std::nullopt;
            }
            auto p = paths::expand_user_path(sv);
            std::error_code ec;
            if (std::filesystem::exists(p, ec)) {
                return p;
            }
            return std::nullopt;
        }

        bool is_playlist_file(const std::filesystem::path &p) {
            const auto ext = ascii_lower(p.extension().string());
            return ext == ".m3u8" || ext == ".m3u" || ext == ".json";
        }
    } // namespace

    Shell::Shell(ShellDeps d, SavedState saved)
    : window(std::move(d.window)),
      env{.loop = d.loop,
          .http = d.http,
          .providers = d.providers,
          .config = d.config,
          .redraw = std::move(d.redraw),
          .now = std::move(d.now),
          .prefetch_image =
              [&images = d.images](std::string_view url, uint32_t px, bool logical) {
                  images.prefetch(url, logical ? static_cast<uint32_t>(Images::tier(static_cast<float>(px) * images.scale())) : px);
              },
          .store = d.store},
      images(d.images),
      pins(env, d.silent),
      playback(env, d.player, d.silent, saved),
      library(env),
      social(env, library),
      comments(env, library),
      browser(env, library, social, saved.source, std::move(saved.source_instance)),
      accounts(env, library, browser),
      local_playlists(env),
      updates(env, app_version(), std::move(saved.notified_version)),
      local(d.local),
      chrome(*this),
      pages(*this),
      tracks(*this),
      dialogs(*this),
      account(*this),
      settings(*this),
      profile(*this),
      feed(*this),
      panel(*this),
      comments_view(*this),
      bar(*this),
      mini_player(*this, saved),
      stage(*this, saved),
      desktop(*this, saved),
      set_settings_(std::move(d.set_settings)),
      preview_fonts_(std::move(d.preview_fonts)),
      open_config_(std::move(d.open_config)),
      desktop_changed_(std::move(d.desktop_changed)),
      open_url_(std::move(d.open_url)),
      list_outputs_(std::move(d.list_outputs)) {
        set_language(env.config.interface.language);
        if (saved.width > 0) {
            window_ = std::pair{saved.width, saved.height};
        }
        playback.on_change = [this] {
            if (!playback.current()) {
                accent_hue_ = -2;
                accent_to_ = {};
            }
            changed();
        };
        playback.connect(library);
        playback.connect(pins);
        browser.on_change = [this] {
            changed();
        };
        local_playlists.on_change = [this] {
            auto &route = browser.route();
            if (route.page == Page::local_playlist) {
                if (auto updated = local_playlists.card(route.card.id)) {
                    route.card = std::move(*updated);
                }
            }
            env.redraw();
        };
        playback.connect(
            d.bus, std::move(d.raise),
            [this](std::span<const std::string> uris) {
                open_uris(uris);
            },
            [this] {
                desktop.set_enabled(!desktop.enabled());
            });
        updates.on_change = [this] {
            changed();
        };
        updates.on_open = [this](std::string_view url) {
            open_url(url);
        };
        if (!d.silent && env.config.interface.check_updates) {
            update_timer_ = env.loop.after(3s, [this] {
                update_timer_ = 0;
                if (env.config.interface.check_updates) {
                    updates.check(true);
                }
            });
        }
    }

    Shell::~Shell() {
        env.loop.cancel(save_timer_);
        env.loop.cancel(update_timer_);
    }

    void Shell::changed() {
        env.loop.cancel(save_timer_);
        save_timer_ = env.loop.after(2s, [this] {
            save_timer_ = 0;
            save();
        });
    }

    void Shell::save(std::optional<std::pair<int, int>> window, bool flush_accounts) {
        if (window) {
            window_ = window;
        }
        SavedStateView state{.source = browser.active(), .source_instance = browser.active_key().instance};
        if (window_) {
            state.width = window_->first, state.height = window_->second;
        }
        playback.save(state);
        stage.save(state);
        desktop.save(state);
        mini_player.save(state);
        updates.save(state);
        if (flush_accounts) {
            save_state(state, &state_cache_, playback.queue_version(), playback.recent_version());
            accounts.flush();
        } else {
            save_state_async(state, &state_cache_, playback.queue_version(), playback.recent_version());
        }
    }

    ui::Color Shell::accent(double now, bool dark, bool &animating, ui::Color fallback) {
        const Track *track = playback.current();
        float hue = -2; // unknown until the cover loads, -1 for a colourless cover
        if (track) {
            const auto &art = images.get(track->cover, static_cast<uint32_t>(Images::tier(stage.cover_px())));
            hue = art.ready ? art.hue : art.failed ? -1.f : -2.f;
        }
        if (accent_hue_ == -2 && hue == -2) {
            accent_to_[dark] = fallback;
            return fallback;
        }

        const double duration = 0.8 * env.config.theme.motion;
        float k = duration > 0 ? ease::standard(std::clamp(static_cast<float>((now - accent_time_) / duration), 0.f, 1.f)) : 1.f;
        if (hue != -2 && hue != accent_hue_) {
            const bool fade = duration > 0 && (accent_to_[0] || accent_to_[1]);
            for (bool on_dark : {false, true}) {
                auto &to = accent_to_[on_dark];
                const auto next = hue >= 0 ? ui::accent_for_hue(hue, on_dark) : on_dark ? ui::Color{0.86f, 0.86f, 0.88f, 1} : ui::Color{0.29f, 0.33f, 0.40f, 1};
                accent_from_[on_dark] = accent_hue_ == -2 ? to.value_or(next) : accent_from_[on_dark].mix_oklab(*to, k);
                to = next;
            }
            accent_hue_ = hue;
            accent_time_ = fade ? now : now - duration;
            k = fade ? 0.f : 1.f;
        }
        animating |= k < 1;
        return k < 1 ? accent_from_[dark].mix_oklab(*accent_to_[dark], k) : *accent_to_[dark];
    }

    void Shell::back() {
        if (stage.open()) {
            stage.show(false);
        } else {
            browser.back();
        }
    }

    void Shell::forward() {
        if (!stage.open()) {
            browser.forward();
        }
    }

    bool Shell::open_uri(std::string_view input) {
        auto link = parse_share_url(input);
        if (!link) {
            if (resolve_local_uri(input)) {
                const std::string one(trim(input));
                return open_uris({&one, 1});
            }
            return false;
        }
        if (!env.providers.contains(link->source)) {
            env.notify(lyren::trf("{} is not available", lyren::tr(platform(link->source).name)), "circle-alert", true);
            return true;
        }
        switch (link->kind) {
            case ShareLink::Kind::playlist:
                browser.open(Page::playlist, {.kind = CardKind::playlist, .source = link->source, .id = std::move(link->id)});
                return true;
            case ShareLink::Kind::album:
                browser.open(Page::album, {.kind = CardKind::album, .source = link->source, .id = std::move(link->id)});
                return true;
            case ShareLink::Kind::artist:
                browser.open(Page::artist, {.kind = CardKind::artist, .source = link->source, .id = std::move(link->id)});
                return true;
            case ShareLink::Kind::user:
                if (env.provider(link->source).capabilities.profiles) {
                    browser.open_profile(link->source, std::move(link->id), {}, {});
                } else {
                    env.notify(std::string(lyren::tr("No profile content available on this service")), "circle-alert", true);
                }
                return true;
            case ShareLink::Kind::song:
                spawn(open_song_link(++uri_gen_, link->source, std::move(link->id)));
                return true;
        }
        return false;
    }

    bool Shell::open_uris(std::span<const std::string> uris) {
        if (uris.empty()) {
            return false;
        }
        std::vector<std::string> local_paths;
        std::optional<std::filesystem::path> playlist_file;
        std::vector<std::string_view> share_urls;
        for (const auto &raw : uris) {
            const std::string_view sv = trim(raw);
            if (sv.empty()) {
                continue;
            }
            if (auto path = resolve_local_uri(sv)) {
                std::error_code ec;
                if (!std::filesystem::is_directory(*path, ec) && is_playlist_file(*path)) {
                    playlist_file = std::move(*path);
                } else if (std::filesystem::is_directory(*path, ec) || local::is_supported_audio_file(*path)) {
                    local_paths.push_back(path->string());
                }
            } else {
                share_urls.push_back(sv);
            }
        }
        if (!local_paths.empty() && local) {
            spawn(open_local_paths(++uri_gen_, std::move(local_paths)));
            return true;
        }
        if (playlist_file) {
            std::ifstream in(*playlist_file, std::ios::binary);
            if (in) {
                std::ostringstream ss;
                ss << in.rdbuf();
                pending_import_ = PendingImport{
                    .content = ss.str(),
                    .name = playlist_file->stem().string(),
                    .base_dir = playlist_file->parent_path(),
                };
                env.redraw();
                return true;
            }
        }
        for (const std::string_view url : share_urls) {
            if (parse_share_url(url) && open_uri(url)) {
                return true;
            }
        }
        return false;
    }

    Task<void> Shell::open_song_link(uint64_t gen, Source source, std::string id) {
        const std::weak_ptr<int> alive = life_;
        auto result = co_await env.provider(source).track_detail(std::move(id));
        if (alive.expired() || gen != uri_gen_) {
            co_return;
        }
        if (!result) {
            env.notify(lyren::trf("Could not open link: {}", lyren::tr(result.error())), "circle-alert", true);
            co_return;
        }
        playback.play({std::move(*result)}, 0);
        env.redraw();
    }

    Task<void> Shell::open_local_paths(uint64_t gen, std::vector<std::string> paths) {
        const std::weak_ptr<int> alive = life_;
        auto tracks = co_await local->resolve_paths(std::move(paths));
        if (alive.expired() || gen != uri_gen_ || tracks.empty()) {
            co_return;
        }
        const size_t n = tracks.size();
        playback.play(std::move(tracks), 0);
        if (n > 1) {
            env.notify(lyren::trf("Playing {} local songs", n), "folder");
        }
        env.redraw();
    }

    void Shell::open_comments(Source source, Subject subject, std::string id, std::string title, std::string cover, bool follows) {
        comments.close_replies();
        comments.open(source, subject, std::move(id), std::move(title), std::move(cover), follows);
        panel.show(SidePanel::Kind::comments);
    }

    bool Shell::comments_open(Source source, Subject subject, std::string_view id, bool follows) const {
        const auto &thread = comments.thread();
        return panel.kind() == SidePanel::Kind::comments && thread.follows == follows && thread.is(source, subject, id);
    }

    void Shell::toggle_comments(Source source, Subject subject, std::string id, std::string title, std::string cover, bool follows) {
        if (comments_open(source, subject, id, follows)) {
            panel.show(SidePanel::Kind::none);
        } else {
            open_comments(source, subject, std::move(id), std::move(title), std::move(cover), follows);
        }
    }

    void Shell::sync_stage_comments() {
        const auto &thread = comments.thread();
        if (const Track *track = playback.current(); track && stage.open() && env.provider(*track).capabilities.comments[0] &&
                                                     !(panel.kind() == SidePanel::Kind::comments && !thread.follows) &&
                                                     !(thread.follows && thread.is(track->source, Subject::song, track->id))) {
            comments.open(track->source, Subject::song, track->id, track->title + " · " + track->artist, track->cover, true);
        }
    }

    void Shell::sync_frame(ui::Ui &ui) {
        for (auto &notice : env.notices) {
            ui.toast(std::move(notice.text), std::move(notice.icon), notice.error, std::move(notice.action_label), std::move(notice.on_action));
        }
        env.notices.clear();
        if (std::exchange(reset_mini_ui_, false)) {
            ui.dismiss_overlays();
            recording_shortcut_ = false;
        }
        if (!ui.modal_open()) {
            recording_shortcut_ = false;
        }
        // A closed account dialog cannot install a late sign-in (whether in normal or mini view).
        if (accounts.sign_in().source && !ui.modal_open()) {
            accounts.cancel();
            images.erase("qr");
        }
    }

    void Shell::set_mini(bool on) {
        if (mini_ == on) {
            return;
        }
        if (on) {
            stage.show(false);
            panel.show(SidePanel::Kind::none);
            reset_mini_ui_ = true;
            recording_shortcut_ = false;
        }
        mini_player.cancel_drag();
        mini_ = on;
        if (window.set_mini) {
            window.set_mini(on);
        }
        env.redraw();
    }

    void Shell::draw_mini(ui::Ui &ui, Rect area) {
        sync_frame(ui);
        mini_player.draw(ui, area);
        keys(ui);
        images.end_frame();
    }

    ui::Rect Shell::draw_mini_overlay(ui::Ui &ui, float surface_w, float surface_h) {
        sync_frame(ui);
        const Rect hit = mini_player.draw_overlay(ui, surface_w, surface_h);
        keys(ui);
        images.end_frame();
        return hit;
    }

    void Shell::draw(ui::Ui &ui, Rect area, const ui::Theme &stage_theme) {
        stage_theme_ = &stage_theme;
        const auto &t = ui.theme();
        sync_frame(ui);
        if (pending_import_ && !ui.modal_open()) {
            auto req = std::move(*pending_import_);
            pending_import_.reset();
            dialogs.import_playlist(ui, std::move(req.content), std::move(req.name), std::move(req.base_dir));
        }
        // Going anywhere leaves the stage.
        if (const uint64_t visit = browser.navigations(); visit != visit_) {
            visit_ = visit;
            stage.show(false);
        }

        const Rect strip = ui::cut_bottom(area, PlayerBar::height);
        // A small dead band keeps resizing near the breakpoint from repeatedly folding the sidebar.
        if (area.w < 888) {
            compact_ = true;
        } else if (area.w > 912) {
            compact_ = false;
        }
        sync_stage_comments();
        const float target_panel_w = SidePanel::width(panel.kind(), ui.width);
        const float page_if_expanded = area.w - 220.f - 8.f - target_panel_w;
        if (compact_ || (target_panel_w > 0.f && page_if_expanded < 468.f)) {
            side_compact_ = true;
        } else if (!compact_ && (target_panel_w <= 0.f || page_if_expanded > 492.f)) {
            side_compact_ = false;
        }
        const Rect side = ui::cut_left(area, ui.spring(ui.id("side-w"), side_compact_ ? 64 : 220, 280));
        ui::cut_right(area, 8);
        // The panel beside the page slides in from the right.
        const float panel_w = ui.spring(ui.id("panel-w"), target_panel_w, 320);
        const Rect slot = panel_w > 0.5f ? ui::cut_right(area, panel_w) : Rect{};

        // The now-playing stage comes up over the whole window; once it covers it the sidebar and page are not drawn.
        tracks.begin_frame();
        const float up = stage.raised(ui);
        if (!(stage.open() && up >= 1)) {
            page(ui, area);
            chrome.sidebar(ui, side);
        }
        const Rect stage_page{side.x + 8, area.y, area.right() - side.x - 8, area.h};
        const float wide = stage.fit(ui, stage_page);
        if (up > 0) {
            UseTheme on_stage(ui, stage_theme);
            stage.draw(ui, {0, 0, ui.width, ui.height}, stage_page, up, wide);
        }
        {
            // The panel and the player take the stage's colours as it comes up.
            const ui::Theme over = t.mix(stage_theme, up);
            UseTheme use(ui, over);
            if (slot.w > 0) {
                panel.draw(ui, slot, up);
            }
            bar.draw(ui, strip, up);
            stage.art(ui, strip, stage_page, up, wide);
        }
        keys(ui);
        images.end_frame();
    }

    void Shell::page(ui::Ui &ui, Rect area) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Page on = browser.route().page;
        if (last_page_ != on) {
            if (last_page_ == Page::settings) {
                settings.release_cache();
            } else if (last_page_ == Page::profile) {
                profile.release_cache();
            } else if (last_page_ == Page::stats || last_page_ == Page::local_playlist) {
                pages.release_cache(on);
            }
            last_page_ = on;
        }
        // The page is an architectural sheet with a whisper wash of its own colour at the top.
        p.rect(area, t.surface, t.radius_l(), t.surface_edge(1.1f), 1);
        const float enter = ui.progress(browser.entered, browser.peer_switch ? 180.f : ui::pace::glide);
        if (on != Page::search && on != Page::settings && on != Page::profile && on != Page::recommend && on != Page::stats) {
            const float hue = pages.hue(ui);
            const ui::Color tint = hue >= 0 ? ui::hsl(hue, 0.45f, 0.5f) : t.accent;
            const float wash = ((hue < 0 && t.neutral_accent) ? (t.dark ? 0.04f : 0.03f) : (t.dark ? 0.075f : 0.055f)) * pages.wash_scale(ui);
            if (wash > 0.001f) {
                p.gradient({area.x, area.y, area.w, 240}, tint.with_alpha(wash * enter), tint.with_alpha(0), t.radius_l());
            }
        }
        ui.push_clip(area);
        {
            page_alpha_ = p.alpha();
            Fade fade(p, enter);
            Rect r = area;
            if (browser.peer_switch) {
                page_dx_ = 0.f;
                r.y += (1.f - enter) * 6.f;
            } else {
                page_dx_ = (1.f - enter) * 12.f * static_cast<float>(browser.direction);
                r.x += page_dx_;
            }
            if (on == Page::profile) {
                profile.draw(ui, r);
            } else if (on == Page::settings) {
                settings.draw(ui, r);
            } else {
                pages.draw(ui, r);
            }
        }
        ui.pop_clip();
    }

    void Shell::show_shortcuts(ui::Ui &ui) {
        if (mini_) {
            set_mini(false);
        }
        struct State {
            std::optional<ShortcutAction> recording;
        };
        ui.open_modal(680, 500, [this, st = State{}](ui::Ui &u, Rect r) mutable {
            auto &p = u.painter();
            const auto &t = u.theme();
            const auto &sc = env.config.shortcuts;
            const auto all_specs = shortcut_specs();

            // Capture key press before Ui::end() handles Escape so Escape cancels recording instead of closing the modal.
            if (!u.modal_open()) {
                st.recording.reset();
            } else if (st.recording && !u.input().keys.empty()) {
                auto &pressed = u.input().keys;
                while (!pressed.empty() && st.recording) {
                    const wl::KeyEvent k = pressed.front();
                    pressed.erase(pressed.begin());
                    if (is_modifier_keysym(k.keysym)) {
                        continue;
                    }
                    const auto &spec = shortcut_spec(*st.recording);
                    const uint32_t mods = k.mods & (wl::mod_ctrl | wl::mod_alt | wl::mod_shift | wl::mod_super);
                    if (k.keysym == XKB_KEY_Escape && mods == 0) {
                        st.recording.reset();
                    } else if ((k.keysym == XKB_KEY_BackSpace || k.keysym == XKB_KEY_Delete) && mods == 0) {
                        set_setting("shortcuts", spec.key, "\"\"");
                        st.recording.reset();
                    } else if (auto captured = capture_shortcut(k)) {
                        if (is_reserved_shortcut(*captured)) {
                            u.toast(std::string(lyren::tr("This shortcut is reserved")), "keyboard");
                            st.recording.reset();
                        } else {
                            const std::string canonical = format_shortcut(*captured, false);
                            const std::string quoted = toml_quote(canonical);
                            std::inplace_vector<SettingChange, 2> batch;
                            batch.push_back({"shortcuts", spec.key, quoted});
                            std::string_view replaced_label;
                            if (auto conflict = shortcuts.find(*captured, spec.action)) {
                                const auto &other = shortcut_spec(*conflict);
                                batch.push_back({"shortcuts", other.key, "\"\""});
                                replaced_label = other.label;
                            }
                            set_settings(batch);
                            if (!replaced_label.empty()) {
                                u.toast(lyren::trf("Cleared conflicting shortcut for {}", lyren::tr(replaced_label)), "keyboard");
                            }
                            st.recording.reset();
                        }
                    }
                    u.redraw();
                    break;
                }
            }

            static const Config::Shortcuts default_bindings;
            const bool modified = sc != default_bindings;
            const auto reset_lbl = lyren::tr("Reset");
            const float reset_w = modified ? u.button_width(reset_lbl, true) : 0.f;
            if (modified) {
                const Rect reset_r{r.right() - 40 - reset_w, r.y + 1, reset_w, 28};
                if (u.button(u.id("sc-reset"), reset_r, reset_lbl, ui::ButtonKind::ghost, "rotate-ccw")) {
                    st.recording.reset();
                    std::inplace_vector<SettingChange, 20> defaults;
                    defaults.push_back({"shortcuts", "single_key", "true"});
                    std::array<std::string, std::to_underlying(ShortcutAction::count)> quoted;
                    for (size_t i = 0; i < all_specs.size(); ++i) {
                        quoted[i] = toml_quote(default_bindings.*all_specs[i].member);
                        defaults.push_back({"shortcuts", all_specs[i].key, quoted[i]});
                    }
                    set_settings(defaults);
                    u.toast(std::string(lyren::tr("Shortcuts reset")), "rotate-ccw");
                }
            }
            dialog_title(u, {r.x, r.y, r.w - (modified ? reset_w + 12 : 0.f), r.h}, lyren::tr("Keyboard shortcuts"));
            p.rect({r.x, r.y + 40, r.w, 1}, t.line(0.8f));

            // Single-key shortcut switch directly under the header.
            {
                const Rect bar{r.x, r.y + 46, r.w, 40};
                p.text(bar.x, bar.y + 15, lyren::tr("Single-key shortcuts"), t.style(ui::type::body, t.text), bar.w - 60);
                p.text(bar.x, bar.y + 32, lyren::tr("Click a shortcut to rebind, Backspace to clear"), t.style(ui::type::micro, t.faint()), bar.w - 60);
                bool single = sc.single_key;
                if (u.toggle(u.id("sc-single-key"), {bar.right() - 44, bar.y + (bar.h - 24) / 2, 44, 24}, single)) {
                    set_setting("shortcuts", "single_key", single ? "true" : "false");
                }
            }
            p.rect({r.x, r.y + 92, r.w, 1}, t.line(0.6f));

            struct FixedEntry {
                std::array<std::string_view, 5> keys;
                std::string_view label;
            };
            static constexpr std::array<FixedEntry, 4> fixed_nav{{
                {{"Alt", "+", "←", "/", "→"}, "Back / Forward"},
                {{"Enter"}, "Play selected song"},
                {{"Ctrl", "+", "A"}, "Select all songs"},
                {{"Esc"}, "Close / Cancel"},
            }};
            struct CliCmd {
                std::string_view cmd, label;
            };
            static constexpr std::array<CliCmd, 4> cli_cmds{{
                {"lyren --toggle", "Play / Pause"},
                {"lyren --next", "Next"},
                {"lyren --prev", "Previous"},
                {"lyren --lyrics", "Desktop lyrics"},
            }};

            constexpr float group_h = 24, row_h = 30, gap = 14, cap_h = 22, col_gap = 28, cli_row_h = 32;
            const bool two_col = u.width >= 660;
            const auto count_group = [&](std::string_view g) {
                return static_cast<float>(std::ranges::count(all_specs, g, &ShortcutSpec::group));
            };
            const float playback_h = group_h + count_group("Playback") * row_h;
            const float view_h = group_h + count_group("View") * row_h;
            const float nav_h = group_h + (count_group("Navigation") + static_cast<float>(fixed_nav.size())) * row_h;
            const bool has_portal = global_shortcuts != nullptr;
            const float portal_h = has_portal ? 42.f : 0.f;
            const float cli_h = static_cast<float>(cli_cmds.size()) * (cli_row_h + 6.f) - 6.f;
            const float global_h = group_h + portal_h + 22.f + cli_h;
            const float left_h = playback_h + gap + view_h;
            const float right_h = nav_h + gap + global_h;
            const float total_h = two_col ? std::max(left_h, right_h) : left_h + gap + right_h;

            u.resize_modal(std::min(two_col ? 700.f : 480.f, u.width - 40), std::min(u.height - 56, total_h + 150));
            const Rect view{r.x, r.y + 100, r.w, std::max(0.f, r.h - 100)};
            const bool scrolls = total_h + 4 > view.h;
            const float content_w = view.w - (scrolls ? 10.f : 0.f);
            const float off = u.begin_scroll(u.id("shortcuts-scroll"), view, total_h + 4);

            const auto head_st = t.style(ui::type::caption, t.faint(), text::semibold);
            const auto desc_st = t.style(ui::type::label, t.text);
            const auto key_st = t.style(ui::type::micro, t.text.with_alpha(0.86f), text::medium);
            const auto sep_st = t.style(ui::type::micro, t.faint());
            const float cap_r = std::min(5.f, t.radius_s());

            auto draw_group = [&](std::string_view group, float gx, float &gy, float gw, bool include_fixed) {
                u.label({gx, gy, gw, group_h}, lyren::tr(group), head_st);
                gy += group_h;
                for (const auto &spec : all_specs) {
                    if (spec.group != group) {
                        continue;
                    }
                    const bool rec = st.recording == spec.action;
                    const auto &[parsed, key_label] = shortcuts.binding(spec.action);
                    const bool muted_single = parsed && !sc.single_key && is_single_key(*parsed);
                    const std::string_view display = rec ? lyren::tr("Press keys...") : parsed ? std::string_view(key_label) : lyren::tr("Unbound");
                    const auto pill_st = t.style(ui::type::micro, rec ? t.accent : (!parsed || muted_single) ? t.faint() : t.text.with_alpha(0.88f), text::medium);
                    const float pill_w = std::clamp(std::ceil(p.measure(display, pill_st)) + 16.f, 44.f, gw * 0.48f);
                    const Rect pill{gx + gw - pill_w, gy + (row_h - cap_h) / 2, pill_w, cap_h};
                    const ui::Id bid = u.id(spec.key);
                    const auto it = u.interact(bid, pill);
                    if (it.hovered) {
                        u.cursor = wl::Cursor::pointer;
                    }
                    const float hot = u.anim(bid, it.hovered ? 1.f : 0.f, ui::pace::quick);
                    const ui::Color bg = rec ? t.accent.with_alpha(0.14f) : t.fill(1.05f + 0.55f * hot);
                    const ui::Color edge = rec ? t.accent.with_alpha(0.85f) : t.surface_edge(1.4f + 0.4f * hot);
                    p.rect(pill, bg, cap_r, edge, 1);
                    u.label(pill, display, pill_st, ui::Align::center);
                    u.label({gx, gy, std::max(0.f, pill.x - gx - 10), row_h}, lyren::tr(spec.label), muted_single ? t.style(ui::type::label, t.text_dim) : desc_st);
                    if (it.clicked) {
                        st.recording = rec ? std::nullopt : std::optional{spec.action};
                    }
                    gy += row_h;
                }
                if (include_fixed) {
                    for (const auto &item : fixed_nav) {
                        float right = gx + gw;
                        for (const auto key : item.keys | std::views::reverse) {
                            if (key.empty()) {
                                continue;
                            }
                            const bool separator = key == "+" || key == "/";
                            const auto &style = separator ? sep_st : key_st;
                            const float text_w = std::ceil(p.measure(key, style));
                            const float width = separator ? text_w + (key == "+" ? 6.f : 10.f) : std::max(24.f, text_w + 12.f);
                            right -= width;
                            Rect rect{right, gy, width, row_h};
                            if (!separator) {
                                rect = {right, gy + (row_h - cap_h) / 2, width, cap_h};
                                p.rect(rect, t.fill(0.95f), cap_r, t.surface_edge(1.3f), 1);
                            }
                            u.label(rect, key, style, ui::Align::center);
                        }
                        u.label({gx, gy, std::max(0.f, right - gx - 10), row_h}, lyren::tr(item.label), t.style(ui::type::label, t.text_dim));
                        gy += row_h;
                    }
                }
            };

            auto draw_global = [&](float gx, float &gy, float gw) {
                u.label({gx, gy, gw, group_h}, lyren::tr("Global control"), head_st);
                gy += group_h;
                if (has_portal) {
                    const bool avail = global_shortcuts->available();
                    const size_t bound_n = static_cast<size_t>(std::ranges::count_if(global_shortcuts->shortcuts(), [](const GlobalShortcutInfo &i) {
                        return !i.trigger.empty();
                    }));
                    const std::string status = !avail        ? std::string(lyren::tr("Portal unavailable on this desktop"))
                                               : bound_n > 0 ? lyren::trf("{} global shortcuts active", bound_n)
                                                             : std::string(lyren::tr("Ready to bind via desktop portal"));
                    const auto cfg_lbl = lyren::tr("Configure");
                    const float bw = avail ? u.button_width(cfg_lbl) : 0.f;
                    const Rect prow{gx, gy, gw, 36};
                    p.text(prow.x, prow.y + 13, lyren::tr("Desktop global shortcuts"), desc_st, prow.w - bw - 10);
                    p.text(prow.x, prow.y + 30, status, t.style(ui::type::micro, t.faint()), prow.w - bw - 10);
                    if (avail && u.button(u.id("gs-configure"), {prow.right() - bw, prow.y + 4, bw, 28}, cfg_lbl, ui::ButtonKind::secondary)) {
                        global_shortcuts->configure();
                    }
                    gy += portal_h;
                }
                u.label({gx, gy, gw, 20}, lyren::tr("CLI commands (for Sway, Niri, or custom keybinds)"), t.style(ui::type::micro, t.faint()));
                gy += 22;

                const auto cmd_st = t.style(ui::type::micro, t.text, text::mono);
                const auto lbl_st = t.style(ui::type::micro, t.text_dim);
                u.push_id(u.id("cli-cmds"));
                for (size_t i = 0; i < cli_cmds.size(); ++i) {
                    const Rect cell{gx, gy, gw, cli_row_h};
                    const ui::Id cid = u.id(static_cast<uint64_t>(i));
                    const auto it = u.interact(cid, cell);
                    if (it.hovered) {
                        u.cursor = wl::Cursor::pointer;
                    }
                    const float hot = u.anim(cid, it.hovered ? 1.f : 0.f, ui::pace::quick);
                    p.rect(cell, t.fill(0.85f + 0.65f * hot), t.radius_s(), t.surface_edge(1.1f + 0.4f * hot), 1);
                    const float cmd_w = std::min(cell.w - 60.f, std::ceil(p.measure(cli_cmds[i].cmd, cmd_st)) + 4.f);
                    u.label({cell.x + 10, cell.y, cmd_w, cell.h}, cli_cmds[i].cmd, cmd_st);
                    const float lbl_x = cell.x + 14 + cmd_w;
                    if (cell.right() - 30 - lbl_x > 24) {
                        u.label({lbl_x, cell.y, cell.right() - 30 - lbl_x, cell.h}, lyren::tr(cli_cmds[i].label), lbl_st, ui::Align::right);
                    }
                    p.icon("copy", {cell.right() - 24, cell.y + (cell.h - 13) / 2, 13, 13}, t.text_dim.mix(t.text, hot));
                    if (it.clicked) {
                        u.copy = std::string(cli_cmds[i].cmd);
                        u.toast(lyren::trf("Copied: {}", cli_cmds[i].cmd), "copy");
                    }
                    gy += cli_row_h + 6.f;
                }
                u.pop_id();
            };

            const float top_y = view.y - off;
            if (two_col) {
                const float col_w = (content_w - col_gap) / 2;
                float ly = top_y, ry = top_y;
                draw_group("Playback", view.x, ly, col_w, false);
                ly += gap;
                draw_group("View", view.x, ly, col_w, false);
                p.rect({view.x + col_w + col_gap / 2, top_y + 4, 1, total_h - 8}, t.line(0.45f));
                draw_group("Navigation", view.x + col_w + col_gap, ry, col_w, true);
                ry += gap;
                draw_global(view.x + col_w + col_gap, ry, col_w);
            } else {
                float y = top_y;
                draw_group("Playback", view.x, y, content_w, false);
                y += gap;
                draw_group("View", view.x, y, content_w, false);
                y += gap;
                draw_group("Navigation", view.x, y, content_w, true);
                y += gap;
                draw_global(view.x, y, content_w);
            }
            u.end_scroll();
            recording_shortcut_ = st.recording.has_value() && u.modal_open();
        });
    }

    void Shell::keys(ui::Ui &ui) {
        auto &pressed = ui.input().keys;

        // Application quit stays reachable from normal modals and menus, yielding only to the shortcut recorder.
        if (!recording_shortcut_) {
            for (auto key = pressed.begin(); key != pressed.end();) {
                if (shortcuts.matches(ShortcutAction::quit, *key, ui.focus != 0)) {
                    if (window.quit) {
                        window.quit();
                    }
                    key = pressed.erase(key);
                    ui.redraw();
                    return;
                }
                ++key;
            }
        }

        if (ui.modal_open()) {
            return;
        }
        if (!mini_) {
            for (auto &action : ui.input().actions) {
                if (action.press && !action.consumed && (action.button == BTN_SIDE || action.button == BTN_EXTRA)) {
                    action.consumed = true;
                    if (action.button == BTN_SIDE) {
                        back();
                    } else {
                        forward();
                    }
                    ui.redraw();
                }
            }
        }
        for (auto key = pressed.begin(); key != pressed.end();) {
            const uint32_t mods = key->mods & (wl::mod_ctrl | wl::mod_alt | wl::mod_shift | wl::mod_super);
            const bool plain = !(mods & (wl::mod_ctrl | wl::mod_alt | wl::mod_super));
            const bool no_input = !ui.focus && !ui.menu_open();
            const bool escape = key->keysym == XKB_KEY_Escape && mods == 0 && !ui.menu_open();
            const bool up_key = key->keysym == XKB_KEY_Up || key->keysym == XKB_KEY_KP_Up;
            const bool down_key = key->keysym == XKB_KEY_Down || key->keysym == XKB_KEY_KP_Down;
            const bool enter_key = key->keysym == XKB_KEY_Return || key->keysym == XKB_KEY_KP_Enter;
            auto match = [&](ShortcutAction a) -> bool {
                return !ui.menu_open() && shortcuts.matches(a, *key, ui.focus != 0);
            };
            bool used = true;
            if (escape && panel.kind() == SidePanel::Kind::comments) {
                panel.show(SidePanel::Kind::none);
            } else if (escape && stage.selecting()) {
                stage.cancel_selection();
            } else if (escape && stage.open()) {
                if (!stage.exit_fullscreen()) {
                    stage.show(false);
                }
            } else if (escape && mini_) {
                set_mini(false);
            } else if (escape && browser.selection().choosing) {
                browser.reset_selection();
            } else if (escape && tracks.filtering()) {
                tracks.clear_filter();
            } else if (escape && browser.selection().selected >= 0) {
                browser.selection().selected = -1;
            } else if (!mini_ && mods == wl::mod_ctrl && (key->keysym == XKB_KEY_a || key->keysym == XKB_KEY_A) && tracks.has_list() && no_input && !stage.open()) {
                tracks.select_all();
            } else if (!mini_ && mods == wl::mod_alt && key->keysym == XKB_KEY_Left) {
                back();
            } else if (!mini_ && mods == wl::mod_alt && key->keysym == XKB_KEY_Right) {
                forward();
            } else if (!mini_ && mods == 0 && no_input && enter_key && !key->repeat && !stage.open() && tracks.has_selected()) {
                tracks.play_selected();
            } else if (!mini_ && plain && no_input && (up_key || down_key) && !stage.open() && tracks.has_selected()) {
                tracks.move_selection(ui, up_key ? -1 : 1);
            } else if (match(ShortcutAction::fullscreen)) {
                if (mini_) {
                    set_mini(false);
                }
                stage.toggle_fullscreen();
            } else if (match(ShortcutAction::mini_player)) {
                set_mini(!mini_);
            } else if (!mini_ && !stage.open() && match(ShortcutAction::search)) {
                ui.focus = ui.id("search");
            } else if (match(ShortcutAction::play_pause)) {
                playback.toggle();
            } else if (match(ShortcutAction::next)) {
                playback.skip(1);
            } else if (match(ShortcutAction::previous)) {
                playback.skip(-1);
            } else if (match(ShortcutAction::seek_back) || match(ShortcutAction::seek_forward)) {
                if (playback.current()) {
                    const auto tl = playback.timeline();
                    if (const double dur = tl.duration(); dur > 0) {
                        const auto [lo, hi] = tl.playable_span();
                        const double delta = match(ShortcutAction::seek_forward) ? 5.0 : -5.0;
                        playback.seek(std::clamp(playback.song_time() + delta, lo * dur, hi * dur));
                    }
                }
            } else if (match(ShortcutAction::volume_up)) {
                playback.set_volume(playback.volume() + 0.05f);
            } else if (match(ShortcutAction::volume_down)) {
                playback.set_volume(playback.volume() - 0.05f);
            } else if (match(ShortcutAction::mute)) {
                playback.toggle_mute();
            } else if (match(ShortcutAction::stage)) {
                if (mini_) {
                    set_mini(false);
                }
                stage.show(!stage.open());
            } else if (!mini_ && match(ShortcutAction::queue)) {
                panel.toggle(SidePanel::Kind::queue);
            } else if (!mini_ && match(ShortcutAction::comments)) {
                if (panel.kind() == SidePanel::Kind::comments) {
                    panel.show(SidePanel::Kind::none);
                } else if (const Track *track = playback.current(); track && env.provider(*track).capabilities.comments[0]) {
                    open_comments(track->source, Subject::song, track->id, track->title + " · " + track->artist, track->cover, stage.open());
                } else if (!stage.open() && browser.route().page == Page::album && browser.route().list && browser.route().list->loaded &&
                           env.provider(browser.route().card).capabilities.comments[1]) {
                    const auto &card = browser.route().card;
                    open_comments(card.source, Subject::album, browser.route().list->album.thread, card.title, card.cover, false);
                } else if (!stage.open() && browser.route().page == Page::playlist && browser.route().card.commentable &&
                           env.provider(browser.route().card).capabilities.comments[2]) {
                    const auto &card = browser.route().card;
                    open_comments(card.source, Subject::playlist, card.thread.empty() ? card.id : card.thread, card.title, card.cover, false);
                }
            } else if (match(ShortcutAction::desktop_lyrics)) {
                desktop.set_enabled(!desktop.enabled());
            } else if (match(ShortcutAction::shortcuts)) {
                show_shortcuts(ui);
            } else if (!mini_ && !stage.open() && !ui.menu_open() && shortcuts.search_alias(*key)) {
                ui.focus = ui.id("search");
            } else {
                used = false;
            }
            if (used) {
                key = pressed.erase(key);
                ui.redraw();
            } else {
                ++key;
            }
        }
    }

} // namespace lyren
