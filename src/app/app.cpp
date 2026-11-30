#include "app/app.hpp"

#include <linux/input-event-codes.h>
#include <malloc.h>
#include <spawn.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <utility>

#include "core/i18n.hpp"
#include "core/log.hpp"
#include "gfx/image.hpp"
#include "sys/paths.hpp"
#include "text/icons.hpp"
#include "wl/clipboard.hpp"
#include "wl/input.hpp"

namespace lyren {

    constexpr float titlebar_h = 48;
    constexpr int shadow_margin = 28, resize_border = 8;

    static wl::Cursor cursor_for(uint32_t edges) {
        switch (edges) {
            case XDG_TOPLEVEL_RESIZE_EDGE_TOP:
                return wl::Cursor::n_resize;
            case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM:
                return wl::Cursor::s_resize;
            case XDG_TOPLEVEL_RESIZE_EDGE_LEFT:
                return wl::Cursor::w_resize;
            case XDG_TOPLEVEL_RESIZE_EDGE_RIGHT:
                return wl::Cursor::e_resize;
            case XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT:
                return wl::Cursor::nw_resize;
            case XDG_TOPLEVEL_RESIZE_EDGE_TOP_RIGHT:
                return wl::Cursor::ne_resize;
            case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT:
                return wl::Cursor::sw_resize;
            default:
                return wl::Cursor::se_resize;
        }
    }

    // Resize edges for a point in the band outside the w×h geometry; corners take 16 px along each side.
    static uint32_t edges_at(float x, float y, float w, float h) {
        constexpr float corner = 16;
        bool l = x < 0, r = x >= w, t = y < 0, b = y >= h;
        if (t || b) {
            l |= x < corner, r |= x >= w - corner;
        }
        if (l || r) {
            t |= y < corner, b |= y >= h - corner;
        }
        return (t ? XDG_TOPLEVEL_RESIZE_EDGE_TOP : 0) | (b ? XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM : 0) | (l ? XDG_TOPLEVEL_RESIZE_EDGE_LEFT : 0) |
               (r ? XDG_TOPLEVEL_RESIZE_EDGE_RIGHT : 0);
    }

    // What a frame puts on screen: an identical one need not be presented. Reused texture ids can carry new pixels
    // without changing any primitive, so the textures' version is part of it.
    static uint64_t frame_key(std::span<const gfx::Prim> prims, uint32_t w, uint32_t h, uint64_t textures) {
        return std::hash<std::string_view>{}({reinterpret_cast<const char *>(prims.data()), prims.size_bytes()}) ^ (static_cast<uint64_t>(w) << 32 | h) ^ textures;
    }

    static Providers make_providers(ncm::Netease &ncm, qq::Qq &qq, qishui::Qishui &qishui, kugou::Kugou &kugou, bodian::Bodian &bodian, local::LocalProvider &local) {
        Providers p{ncm, qq, qishui, kugou, bodian};
        p.add({.source = Source::local, .provider = &local});
        return p;
    }

    App::App(Loop &loop, Bus &bus, ConfigFile config, std::vector<std::string> script, std::vector<std::string> initial_uris)
    : loop_(loop),
      config_(std::move(config)),
      display_(loop),
      gpu_(display_.display),
      renderer_(gpu_),
      watcher_(loop, config_.path,
               [this](bool themes_changed) {
                   reload_config(themes_changed);
               }),
      store_(paths::state_dir() / "lyren.db"),
      player_(loop, http_),
      ncm_(loop, http_),
      qq_(loop, http_),
      qishui_(loop, http_),
      kugou_(loop, http_),
      bodian_(loop, http_),
      local_(loop, &store_),
      images_(
          loop, http_, renderer_,
          [this] {
              request_redraw();
          },
          [this] {
              return now();
          }),
      shell_(ShellDeps{.loop = loop,
                       .http = http_,
                       .player = player_,
                       .providers = make_providers(ncm_, qq_, qishui_, kugou_, bodian_, local_),
                       .images = images_,
                       .store = &store_,
                       .config = config_.config,
                       .set_settings =
                           [this](std::span<const SettingChange> changes) {
                               Config previous = config_.config;
                               if (auto r = save_settings(config_, changes); !r) {
                                   return toast(r.error());
                               }
                               for (const auto &c : changes) {
                                   log::info("config: {}.{} = {}", c.section, c.key, c.value);
                               }
                               config_updated(std::move(previous));
                           },
                       .desktop_changed =
                           [this] {
                               loop_.defer([this] {
                                   sync_desktop_lyrics();
                                   request_redraw();
                               });
                           },
                       .open_config =
                           [this] {
                               if (!script_.empty()) {
                                   return log::info("open config requested");
                               }
                               pid_t pid;
                               std::string path = config_.path.string();
                               std::array<const char *, 3> argv = {"xdg-open", path.c_str(), nullptr};
                               posix_spawnp(&pid, "xdg-open", nullptr, nullptr, const_cast<char *const *>(argv.data()), environ);
                           },
                       .redraw =
                           [this] {
                               request_redraw();
                           },
                       .now =
                           [this] {
                               return now();
                           },
                       .silent = !script.empty(),
                       .bus = bus,
                       .raise =
                           [this](std::string_view token) {
                               show_window(token);
                           },
                       .local = &local_,
                       .list_outputs =
                           [this] {
                               std::vector<std::pair<std::string, std::string>> out;
                               for (const auto &o : display_.outputs()) {
                                   if (!o.name.empty()) {
                                       out.emplace_back(o.name, o.description);
                                   }
                               }
                               return out;
                           },
                       .window = {.set_fullscreen =
                                      [this](bool on) {
                                          if (window_) {
                                              window_->set_fullscreen(on);
                                          }
                                      },
                                  .set_mini =
                                      [this](bool on) {
                                          apply_mini(on);
                                      },
                                  .close =
                                      [this] {
                                          handle_close();
                                      },
                                  .quit =
                                      [this] {
                                          loop_.quit();
                                      },
                                  .input_serial =
                                      [this] {
                                          return display_.input->serial();
                                      },
                                  .copy_png =
                                      [this](std::string bytes, uint32_t serial) {
                                          return display_.clipboard->set_png(std::move(bytes), serial);
                                      },
                                  .render_offscreen =
                                      [this](uint32_t w, uint32_t h, float scale, std::function_ref<void(ui::Painter &)> paint) {
                                          ui::Painter card(text_->atlas, text_->shaper, text_->fonts);
                                          return card.render_offscreen(renderer_, w, h, scale, paint);
                                      }}},
             std::move(saved_)),
      script_(std::move(script)),
      main_(
          loop,
          [this] {
              return window_ && window_->frame_pending();
          },
          [this] {
              render();
          }),
      overlay_(
          loop,
          [this] {
              return lyrics_ && lyrics_->frame_pending();
          },
          [this] {
              render_lyrics();
          }) {
        local_.on_change = [this] {
            request_redraw();
        };
        local_.set_folders(config_.config.local.folders);
        display_.on_outputs_changed = [this] {
            loop_.defer([this] {
                sync_desktop_lyrics();
                request_redraw();
            });
        };
        if (display_.clipboard) {
            display_.clipboard->on_drop = [this](std::vector<std::string> uris) {
                shell_.open_uris(uris);
                request_redraw();
            };
        }
        if (bus.get() && script_.empty()) {
            Tray::Pixmap icon;
            constexpr int icon_sz = 32;
            if (text::rasterize_svg_argb(text::app_icon_svg(), icon_sz, icon.argb)) {
                icon.width = icon_sz;
                icon.height = icon_sz;
            }
            tray_ = Tray::create(bus,
                                 {
                                     .activate =
                                         [this] {
                                             toggle_window();
                                         },
                                     .toggle =
                                         [this] {
                                             shell_.playback.toggle();
                                         },
                                     .previous =
                                         [this] {
                                             shell_.playback.skip(-1);
                                         },
                                     .next =
                                         [this] {
                                             shell_.playback.skip(1);
                                         },
                                     .toggle_lyrics =
                                         [this] {
                                             shell_.desktop.set_enabled(!shell_.desktop.enabled());
                                         },
                                     .toggle_mini =
                                         [this] {
                                             const bool next = !shell_.mini();
                                             shell_.set_mini(next);
                                             if (next && !window_) {
                                                 show_window("");
                                             }
                                         },
                                     .show_window =
                                         [this] {
                                             show_window("");
                                         },
                                     .quit =
                                         [this] {
                                             loop_.quit();
                                         },
                                     .scroll =
                                         [this](int delta, bool) {
                                             if (delta != 0) {
                                                 shell_.playback.set_volume(shell_.playback.volume() + (delta > 0 ? 0.05f : -0.05f));
                                             }
                                         },
                                 },
                                 std::move(icon));
            global_shortcuts_ = GlobalShortcuts::create(bus, {
                                                                 .toggle =
                                                                     [this] {
                                                                         shell_.playback.toggle();
                                                                     },
                                                                 .next =
                                                                     [this] {
                                                                         shell_.playback.skip(1);
                                                                     },
                                                                 .previous =
                                                                     [this] {
                                                                         shell_.playback.skip(-1);
                                                                     },
                                                                 .toggle_lyrics =
                                                                     [this] {
                                                                         shell_.desktop.set_enabled(!shell_.desktop.enabled());
                                                                     },
                                                                 .on_change =
                                                                     [this] {
                                                                         request_redraw();
                                                                     },
                                                             });
            shell_.global_shortcuts = global_shortcuts_.get();
            notifier_ = std::make_unique<Notifier>(bus, [this](std::string_view token) {
                show_window(token);
            });
            shell_.playback.on_publish = [this] {
                on_playback_publish();
            };
            update_tray();
            bus.watch_color_scheme([this](bool dark) {
                if (std::exchange(shell_.theme_env.system_dark, dark) != dark && config_.config.theme.mode == ThemeMode::system) {
                    loop_.defer([this] {
                        apply_config();
                    });
                }
            });
        }
        reload_custom_schemes();
        load_text();
        create_window();
        apply_config();
        if (!config_.error.empty()) {
            toast(describe_config_error(config_.error));
        }
        note_input();
        request_redraw();
        if (!initial_uris.empty()) {
            loop_.defer([this, uris = std::move(initial_uris)] {
                shell_.open_uris(uris);
            });
        }
        if (!script_.empty()) {
            loop_.after(500ms, [this] {
                run_script(0);
            });
        }
    }

    void App::create_window() {
        wl::Window::Callbacks cb{
            .configure =
                [this](std::optional<bool> fullscreen) {
                    if (fullscreen) {
                        shell_.stage.on_window_configure(*fullscreen);
                    }
                    if (!window_) {
                        return;
                    }
                    if (window_->activated()) {
                        cancel_pending_notification();
                    }
                    note_input();
                    main_.frames.request();
                },
            .close =
                [this] {
                    handle_close();
                },
            .frame =
                [this] {
                    main_.frames.frame_done();
                },
            .pointer =
                [this](const wl::PointerEvent &e) {
                    on_pointer(e);
                },
            .key =
                [this](const wl::KeyEvent &e) {
                    on_key(e);
                },
            .focus =
                [this](bool focused) {
                    if (focused) {
                        cancel_pending_notification();
                    }
                    request_redraw();
                },
            .text_input =
                [this](const wl::TextInputEvent &e) {
                    on_text_input(e);
                },
        };
        const int w = saved_w_ > 0 ? std::max(saved_w_, 720) : 1180, h = saved_h_ > 0 ? std::max(saved_h_, 480) : 760;
        if (shell_.mini()) {
            window_ = std::make_unique<wl::Window>(display_, std::move(cb), MiniPlayer::width, MiniPlayer::height, w, h, true);
        } else {
            window_ = std::make_unique<wl::Window>(display_, std::move(cb), w, h);
        }
        window_->set_title("Lyren");
        window_->set_shadow(shadow_margin, resize_border);
        main_.target = renderer_.create_target(display_.display, window_->surface());
        main_.hash = 0;
    }

    void App::handle_close() {
        if (config_.config.interface.close_to_background && script_.empty()) {
            loop_.defer([this] {
                hide_window();
            });
            return;
        }
        loop_.quit();
    }

    void App::hide_window() {
        if (!window_) {
            return;
        }
        std::tie(saved_w_, saved_h_) = window_->normal_size();
        shell_.stage.on_window_configure(false);
        shell_.save(std::pair{saved_w_, saved_h_}, false);
        main_.frames.reset();
        renderer_.destroy_target(main_.target);
        main_.target = nullptr;
        window_.reset();
        main_.input = {};
        main_.hash = 0;
        resize_edges_ = 0;
        display_.input->set_text_input({});
        text_->shaper.release_surface(text::Shaper::Surface::window);
        log::info("window hidden to background");
    }

    void App::show_window(std::string_view token) {
        if (!script_.empty()) {
            return log::info("raise requested ({})", token.empty() ? "no token" : token);
        }
        if (!window_) {
            create_window();
            note_input();
            request_redraw();
            log::info("window restored from background");
        }
        window_->activate(std::string(token));
    }

    void App::toggle_window() {
        if (window_) {
            hide_window();
        } else {
            show_window("");
        }
    }

    void App::apply_mini(bool on) {
        if (window_) {
            window_->set_mini(on, MiniPlayer::width, MiniPlayer::height);
            main_.hash = 0;
            resize_edges_ = 0;
            request_redraw();
        }
        update_tray();
    }

    void App::update_tray() {
        if (!tray_) {
            return;
        }
        const auto &pb = shell_.playback;
        const Track *t = pb.current();
        const size_t qn = pb.queue().size();
        tray_->update({
            .title = t ? t->title : "Lyren",
            .subtitle = t ? t->artist : "",
            .has_track = t != nullptr,
            .playing = pb.playing(),
            .can_prev = qn > 1,
            .can_next = qn > 1 || (t && pb.radio(t->source)),
            .lyrics_visible = shell_.desktop.enabled(),
            .mini_mode = shell_.mini(),
            .language = config_.config.interface.language,
        });
    }

    bool App::can_notify_track(std::string_view expected_key) const {
        if (!notifier_ || !config_.config.interface.track_notifications || shell_.desktop.visible()) {
            return false;
        }
        if (window_ && window_->activated()) {
            return false;
        }
        if (shell_.playback.player().state() != audio::Player::State::playing) {
            return false;
        }
        const Track *t = shell_.playback.current();
        return t && key(*t) == expected_key;
    }

    void App::cancel_pending_notification() {
        ++notify_gen_;
        if (notify_cover_req_) {
            images_.cancel_rgba(std::exchange(notify_cover_req_, 0));
        }
        loop_.cancel(std::exchange(notify_timer_, 0));
        if (notifier_) {
            notifier_->cancel_pending();
        }
    }

    void App::on_playback_publish() {
        update_tray();
        maybe_notify_track();
    }

    void App::maybe_notify_track() {
        const Track *t = shell_.playback.current();
        if (!t) {
            last_notified_track_.clear();
            cancel_pending_notification();
            return;
        }
        if (shell_.playback.player().state() != audio::Player::State::playing) {
            cancel_pending_notification();
            return;
        }
        const std::string tk = key(*t);
        if (tk == last_notified_track_) {
            return;
        }
        last_notified_track_ = tk;

        cancel_pending_notification();
        if (!can_notify_track(tk)) {
            return;
        }

        const std::string title = t->title;
        const std::string body = t->album.empty() ? t->artist : std::format("{} · {}", t->artist, t->album);
        if (t->cover.empty()) {
            notifier_->notify(title, body);
            return;
        }

        const uint64_t gen = ++notify_gen_;
        notify_timer_ = loop_.after(1500ms, [this, gen, tk, title, body] {
            notify_timer_ = 0;
            if (gen != notify_gen_) {
                return;
            }
            // Claim exclusive send ownership so any late cover decode callback cannot also notify.
            ++notify_gen_;
            if (notify_cover_req_) {
                images_.cancel_rgba(std::exchange(notify_cover_req_, 0));
            }
            if (can_notify_track(tk)) {
                notifier_->notify(title, body);
            }
        });
        notify_cover_req_ = images_.fetch_rgba(t->cover, 128, [this, gen, tk, title, body](gfx::Image img) {
            if (gen != notify_gen_) {
                return;
            }
            ++notify_gen_;
            notify_cover_req_ = 0;
            loop_.cancel(std::exchange(notify_timer_, 0));
            if (can_notify_track(tk)) {
                notifier_->notify(title, body, std::move(img));
            }
        });
    }

    App::~App() {
        cancel_pending_notification();
        shell_.global_shortcuts = nullptr;
        shell_.save(window_ ? std::optional{window_->normal_size()} : std::nullopt, true);
        if (lyrics_) {
            close_desktop_lyrics();
        }
        if (main_.target) {
            renderer_.destroy_target(main_.target);
        }
        loop_.cancel(idle_timer_);
    }

    void App::load_text() {
        text_.emplace(renderer_, config_.config.theme.fonts);
        shell_.stage.invalidate_text_layout();
        main_.ui.invalidate_text_layout();
        overlay_.ui.invalidate_text_layout();
    }

    bool App::reload_custom_schemes() {
        auto loaded = ui::load_custom_schemes(paths::config_dir() / "themes");
        if (loaded == shell_.theme_env.custom_schemes) {
            return false;
        }
        shell_.theme_env.custom_schemes = std::move(loaded);
        return true;
    }

    void App::apply_config() {
        set_language(config_.config.interface.language);
        std::string errors;
        theme_ = ui::Theme::from(config_.config, errors, shell_.theme_env);
        if (!errors.empty()) {
            toast(errors.substr(0, errors.find('\n')));
        }
        sync_desktop_lyrics();
        if (!config_.config.interface.track_notifications) {
            cancel_pending_notification();
        }
        request_redraw();
    }

    void App::reload_config(bool themes_changed) {
        themes_changed = themes_changed && reload_custom_schemes();
        std::ifstream in(config_.path);
        std::string text{std::istreambuf_iterator<char>(in), {}};
        if (text == config_.text) {
            if (themes_changed) {
                apply_config();
            }
            return;
        }
        config_.text = std::move(text);
        auto parsed = parse_config(config_.text);
        if (!parsed) {
            if (themes_changed) {
                apply_config();
            }
            toast(describe_config_error(parsed.error()));
            return;
        }
        Config previous = std::exchange(config_.config, std::move(*parsed));
        log::info("config reloaded");
        config_updated(std::move(previous));
    }

    void App::config_updated(Config previous) {
        if (previous.shortcuts != config_.config.shortcuts) {
            shell_.reload_shortcuts();
        }
        // Key hints update in the current frame. Theme and font resources can only change after it finishes.
        loop_.defer([this, previous = std::move(previous)] {
            shell_.playback.config_changed(&previous.playback);
            if (previous.local.folders != config_.config.local.folders) {
                local_.set_folders(config_.config.local.folders);
            }
            if (previous.theme.fonts != config_.config.theme.fonts) {
                load_text();
            }
            apply_config();
            if (previous.gpu.device != config_.config.gpu.device) {
                toast(std::string(tr("GPU changes take effect after restarting")));
            }
        });
    }

    void App::toast(std::string message) {
        log::warn("{}", message);
        main_.ui.toast(std::move(message), "triangle-alert", true);
        request_redraw();
    }

    void App::request_redraw() {
        if (window_) {
            main_.frames.request();
        }
        if (lyrics_) {
            overlay_.frames.request();
        }
    }

    template <class Prepare>
    void App::present(Surface &surf, uint32_t bw, uint32_t bh, bool force, Prepare &&prepare) {
        // Pointer motion over static areas rebuilds an identical frame; skip presenting it.
        auto prims = text_->painter.prims();
        uint64_t hash = frame_key(prims, bw, bh, renderer_.texture_version());
        if (hash != surf.hash || force) {
            renderer_.draw(*surf.target, prims, {}, std::forward<Prepare>(prepare));
            surf.hash = hash;
        }
    }

    // Once input stops for a while, give back font pages and freed heap; glyphs live in the atlas.
    void App::note_input() {
        last_input_ = Clock::now();
        if (idle_timer_) {
            return;
        }
        auto arm = [this](this auto &&self, Clock::duration delay) -> void {
            idle_timer_ = loop_.after(delay, [this, self] {
                idle_timer_ = 0;
                const auto elapsed = Clock::now() - last_input_;
                if (elapsed < 5s) {
                    self(5s - elapsed);
                    return;
                }
                text_->fonts.trim();
                malloc_trim(0);
            });
        };
        arm(5s);
    }

    void App::render() {
        if (!window_ || !main_.frames.begin()) {
            return;
        }
        auto start = Clock::now();
        double t = elapsed(start);
        const uint32_t bw = window_->buffer_width(), bh = window_->buffer_height();
        renderer_.resize(*main_.target, bw, bh);
        main_.input.mods = display_.input->mods();
        text_->shaper.begin_frame(text::Shaper::Surface::window);
        // A full atlas is cleared mid-frame, or transport input switches tracks after the stage already drew;
        // redraw once with the events already handled so no torn frame is presented.
        bool track_switched = false;
        for (int pass = 0; pass < 3; ++pass) {
            const uint64_t lyric_before = shell_.playback.lyrics_serial();
            const double track_before = shell_.playback.changed_at();
            text_->atlas.begin_frame();
            build(t);
            main_.input.consumed();
            const bool switched = shell_.playback.lyrics_serial() != lyric_before || shell_.playback.changed_at() != track_before;
            track_switched |= switched;
            if (!text_->atlas.reset() && !switched) {
                break;
            }
        }
        if (track_switched) {
            overlay_.frames.request();
        }
        present(main_, bw, bh, window_->configure_pending(), [this] {
            window_->prepare_present();
        });
        after_frame(start);
    }

    void App::build(double now) {
        float m = static_cast<float>(window_->margin()), w = static_cast<float>(window_->width()), h = static_cast<float>(window_->height());
        auto &p = text_->painter;
        auto &ui = main_.ui;
        const float scale = static_cast<float>(window_->scale());
        images_.set_scale(scale);
        p.begin(scale, m, m);
        frame_theme_ = theme_;
        bool accent_moving = false;
        if (theme_.auto_accent) {
            frame_theme_.stage_accent = shell_.accent(now, true, accent_moving, theme_.stage_accent);
            frame_theme_.accent = theme_.dark ? frame_theme_.stage_accent : shell_.accent(now, false, accent_moving, theme_.accent);
        }
        stage_theme_ = frame_theme_.stage(frame_theme_.stage_accent);

        bool floating = window_->client_side() && m > 0;
        float radius = floating ? theme_.radius_l() : 0;
        if (floating) {
            p.shadow({0, 0, w, h}, radius, 22, theme_.shadow, true);
        }
        p.rect({0, 0, w, h}, theme_.bg, radius, floating ? theme_.surface_edge(1.1f) : ui::Color{}, floating ? 1 : 0);

        ui.window_radius = radius;
        if (shell_.mini()) {
            ui.toast_bottom = 10;
            ui.begin(p, frame_theme_, w, h, now, main_.input);
            if (accent_moving) {
                ui.keep_animating();
            }
            shell_.draw_mini(ui, {0, 0, w, h});
            ui.end();
            for (auto &a : main_.input.actions) {
                if (a.press && !a.consumed) {
                    caption_press(a);
                }
            }
            return;
        }
        ui.toast_bottom = PlayerBar::height + 12;
        ui.begin(p, frame_theme_, w, h, now, main_.input);
        if (accent_moving) {
            ui.keep_animating();
        }
        ui::Rect area{0, 0, w, h};
        ui::Rect bar = ui::cut_top(area, titlebar_h);
        // The title bar takes input before the page but is drawn over it, since the stage reaches under it.
        p.defer(true);
        titlebar(bar, shell_.stage.raised(ui));
        p.defer(false);
        shell_.draw(ui, area, stage_theme_);
        p.draw_deferred();
        ui.end();
        for (auto &a : main_.input.actions) {
            if (a.press && !a.consumed) {
                caption_press(a);
            }
        }
    }

    void App::titlebar(ui::Rect bar, float stage) {
        auto &p = text_->painter;
        auto &ui = main_.ui;
        ui::Theme mixed = frame_theme_.mix(stage_theme_, stage);
        const auto &saved = ui.use_theme(mixed);
        const auto &t = mixed;
        ui::Rect r = bar;
        if (window_->client_side() && !window_->fullscreen()) {
            ui::Rect ctl = ui::cut_right(r, 3 * 36 + 2 * 4 + 16);
            float x = ctl.x + 4, y = bar.y + (bar.h - 28) / 2;
            if (window_button(ui.id("win-min"), {x, y, 36, 28}, "minus", 16, false)) {
                window_->minimize();
            }
            if (window_button(ui.id("win-max"), {x + 40, y, 36, 28}, window_->maximized() ? "copy" : "square", 14, false)) {
                window_->toggle_maximize();
            }
            if (window_button(ui.id("win-close"), {x + 80, y, 36, 28}, "x", 16, true)) {
                handle_close();
            }
            const float shown = 1 - stage;
            const auto brand_style = t.style(ui::type::lead, (window_->activated() ? t.text : t.text_dim).with_alpha(shown), text::semibold);
            float name_w = p.measure("Lyren", brand_style);
            ui::Rect mark = ui::cut_left(r, 52 + name_w);
            p.icon("lyren", {mark.x + 16, bar.y + (bar.h - 18) / 2, 18, 18}, t.accent.with_alpha(shown));
            p.text_in({mark.x + 41, bar.y, name_w + 1, bar.h}, "Lyren", brand_style);
        } else {
            ui::cut_left(r, 8);
        }
        shell_.chrome.top_bar(ui, r, bar.w / 2);
        ui.use_theme(saved);
    }

    bool App::window_button(ui::Id id, ui::Rect r, std::string_view icon, float size, bool close) {
        auto &p = text_->painter;
        auto &ui = main_.ui;
        const auto &t = ui.theme();
        auto it = ui.interact(id, r);
        if (it.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        float hot = ui.anim(id, it.hovered ? 1 : 0, ui::pace::quick);
        bool down = it.held && it.hovered;
        ui::Color fg = window_->activated() ? t.text : t.text_dim;
        if (hot > 0) {
            p.rect(r, close ? t.danger.with_alpha(hot * (down ? 0.8f : 1)) : (down ? t.press : t.hover).with_alpha(hot), t.radius_s());
        }
        if (close) {
            fg = fg.mix({1, 1, 1, 1}, hot);
        }
        p.icon(icon, ui::center(r, size, size), fg);
        return it.clicked;
    }

    // Presses no widget took: empty title bar (or anywhere on the mini player) moves, maximizes or opens the window menu.
    void App::caption_press(const ui::PointerAction &a) {
        if (shell_.mini()) {
            if (a.button == BTN_LEFT) {
                if (a.double_click) {
                    shell_.set_mini(false);
                } else {
                    window_->move();
                }
            } else if (a.button == BTN_RIGHT) {
                int m = window_->margin();
                window_->show_menu(static_cast<int>(a.x) + m, static_cast<int>(a.y) + m);
            }
            return;
        }
        if (!window_->client_side() || window_->fullscreen() || a.y >= titlebar_h) {
            return;
        }
        if (a.button == BTN_LEFT) {
            if (a.double_click) {
                window_->toggle_maximize();
            } else {
                window_->move();
            }
        } else if (a.button == BTN_RIGHT) {
            int m = window_->margin();
            window_->show_menu(static_cast<int>(a.x) + m, static_cast<int>(a.y) + m);
        }
    }

    void App::after_frame(Clock::time_point frame_start) {
        auto &ui = main_.ui;
        if (display_.input->pointer_focus() == window_.get()) {
            display_.input->set_cursor(resize_edges_ ? cursor_for(resize_edges_) : ui.cursor);
        }
        if (ui.text_input.enabled) {
            ui.text_input.x += window_->margin(), ui.text_input.y += window_->margin();
        }
        display_.input->set_text_input(ui.text_input);
        if (ui.copy) {
            display_.clipboard->set_text(std::move(*ui.copy), display_.input->serial());
            ui.copy.reset();
        }
        if (std::exchange(ui.want_paste, false)) {
            display_.clipboard->get_text([this](std::string s) {
                main_.input.paste = std::move(s);
                request_redraw();
            });
        }

        // A frame that handled input may have changed what the desktop lyrics show.
        if (ui.needs_redraw()) {
            overlay_.frames.request();
        }
        main_.frames.after(ui, frame_start, start_, config_.config.render.max_fps);
    }

    void App::sync_desktop_lyrics() {
        bool want = shell_.desktop.enabled();
        if (shell_.desktop.visible()) {
            cancel_pending_notification();
        }
        if (want && !display_.layer_shell) {
            shell_.desktop.set_enabled(false);
            update_tray();
            return toast(std::string(tr("Desktop lyrics require a compositor with layer-shell support")));
        }
        const std::string &wanted_name = config_.config.desktop_lyrics.output;
        wl_output *wanted_output = display_.find_output(wanted_name);
        if (want && lyrics_ && (wanted_output != lyrics_output_ || wanted_name != lyrics_output_name_)) {
            close_desktop_lyrics();
        }
        if (want && !lyrics_) {
            wl::LayerSurface::Callbacks cb{
                .configure =
                    [this] {
                        overlay_.frames.request();
                    },
                .closed =
                    [this] {
                        loop_.defer([this] {
                            close_desktop_lyrics();
                            shell_.desktop.set_enabled(false);
                        });
                    },
                .frame =
                    [this] {
                        overlay_.frames.frame_done();
                    },
                .pointer =
                    [this](const wl::PointerEvent &e) {
                        on_lyrics_pointer(e);
                    },
            };
            // A scripted run keeps them under the windows, out of the way of whoever uses the desktop.
            lyrics_ = std::make_unique<wl::LayerSurface>(display_, std::move(cb), script_.empty(), wanted_output);
            lyrics_output_ = wanted_output;
            lyrics_output_name_ = wanted_name;
            overlay_.target = renderer_.create_target(display_.display, lyrics_->surface());
            overlay_.hash = 0;
        } else if (!want && lyrics_) {
            close_desktop_lyrics();
        }
        update_tray();
        overlay_.frames.request();
    }

    void App::close_desktop_lyrics() {
        if (!lyrics_) {
            return;
        }
        renderer_.destroy_target(overlay_.target);
        overlay_.target = nullptr;
        lyrics_.reset();
        lyrics_output_ = nullptr;
        lyrics_output_name_.clear();
        text_->shaper.release_surface(text::Shaper::Surface::overlay);
        overlay_.input = {};
    }

    void App::render_lyrics() {
        if (!lyrics_ || !overlay_.frames.begin()) {
            return;
        }
        auto start = Clock::now();
        double t = elapsed(start);
        float w = static_cast<float>(lyrics_->width()), h = static_cast<float>(lyrics_->height());
        const uint32_t bw = lyrics_->buffer_width(), bh = lyrics_->buffer_height();
        renderer_.resize(*overlay_.target, bw, bh);
        overlay_.input.mods = display_.input->mods();
        text_->shaper.begin_frame(text::Shaper::Surface::overlay);
        ui::Rect input;
        bool track_switched = false;
        for (int pass = 0; pass < 3; ++pass) {
            const uint64_t lyric_before = shell_.playback.lyrics_serial();
            const double track_before = shell_.playback.changed_at();
            text_->atlas.begin_frame();
            text_->painter.begin(static_cast<float>(lyrics_->scale()), 0, 0);
            // Desktop lyrics sit over any wallpaper: light on dark, like the stage.
            bool accent_moving = false;
            lyrics_theme_ = theme_.stage(theme_.auto_accent ? shell_.accent(t, true, accent_moving, theme_.stage_accent) : theme_.stage_accent);
            overlay_.ui.begin(text_->painter, lyrics_theme_, w, h, t, overlay_.input);
            if (accent_moving) {
                overlay_.ui.keep_animating();
            }
            input = shell_.desktop.draw(overlay_.ui, w, h);
            overlay_.ui.end();
            overlay_.input.consumed();
            const bool switched = shell_.playback.lyrics_serial() != lyric_before || shell_.playback.changed_at() != track_before;
            track_switched |= switched;
            if (!text_->atlas.reset() && !switched) {
                break;
            }
        }
        if (track_switched) {
            main_.frames.request();
        }
        lyrics_->set_input(static_cast<int>(std::floor(input.x)), static_cast<int>(std::floor(input.y)), static_cast<int>(std::ceil(input.w)),
                           static_cast<int>(std::ceil(input.h)));
        present(overlay_, bw, bh, lyrics_->needs_commit(), [this] {
            lyrics_->prepare_present();
        });
        if (display_.input->pointer_focus() == lyrics_.get()) {
            display_.input->set_cursor(overlay_.ui.cursor);
        }
        overlay_.frames.after(overlay_.ui, start, start_, config_.config.render.max_fps);
    }

    void App::on_lyrics_pointer(const wl::PointerEvent &e) {
        auto &in = overlay_.input;
        switch (e.type) {
            case wl::PointerEvent::enter:
                in.left_down = false;
                [[fallthrough]];
            case wl::PointerEvent::motion:
                in.x = e.x, in.y = e.y, in.inside = true;
                break;
            case wl::PointerEvent::leave:
                in.inside = in.left_down = false;
                break;
            case wl::PointerEvent::press:
                in.actions.push_back({.x = e.x, .y = e.y, .button = e.button, .press = true, .mods = display_.input->mods()});
                if (e.button == BTN_LEFT) {
                    in.left_down = true;
                }
                break;
            case wl::PointerEvent::release:
                if (e.button == BTN_LEFT) {
                    in.left_down = false;
                }
                in.actions.push_back({.x = e.x, .y = e.y, .button = e.button, .press = false, .mods = display_.input->mods()});
                break;
            case wl::PointerEvent::scroll:
                in.scroll_x += e.dx, in.scroll_y += e.dy;
                in.wheel |= e.wheel, in.scroll_stop |= e.stop;
                break;
        }
        overlay_.frames.request();
    }

    void App::on_pointer(const wl::PointerEvent &e) {
        if (!window_) {
            return;
        }
        auto &in = main_.input;
        float m = static_cast<float>(window_->margin()), w = static_cast<float>(window_->width()), h = static_cast<float>(window_->height());
        float x = e.x - m, y = e.y - m;
        switch (e.type) {
            case wl::PointerEvent::enter:
                in.left_down = false;
                [[fallthrough]];
            case wl::PointerEvent::motion:
                in.x = x, in.y = y;
                in.inside = x >= 0 && y >= 0 && x < w && y < h;
                resize_edges_ = (in.inside || in.left_down || shell_.mini()) ? 0 : edges_at(x, y, w, h);
                display_.input->set_cursor(resize_edges_ ? cursor_for(resize_edges_) : main_.ui.cursor);
                break;
            case wl::PointerEvent::leave:
                in.inside = in.left_down = false;
                resize_edges_ = 0;
                break;
            case wl::PointerEvent::press: {
                if (resize_edges_) {
                    if (e.button == BTN_LEFT) {
                        window_->resize(resize_edges_);
                    }
                    return;
                }
                bool dbl = e.button == last_press_button_ && e.time - last_press_time_ < 400 && std::abs(x - last_press_x_) < 4 && std::abs(y - last_press_y_) < 4;
                last_press_time_ = dbl ? 0 : e.time, last_press_button_ = e.button;
                last_press_x_ = x, last_press_y_ = y;
                in.actions.push_back({.x = x, .y = y, .button = e.button, .press = true, .double_click = dbl, .mods = display_.input->mods()});
                if (e.button == BTN_LEFT) {
                    in.left_down = true;
                }
                break;
            }
            case wl::PointerEvent::release:
                if (e.button == BTN_LEFT) {
                    in.left_down = false;
                }
                in.actions.push_back({.x = x, .y = y, .button = e.button, .press = false, .mods = display_.input->mods()});
                break;
            case wl::PointerEvent::scroll:
                in.scroll_x += e.dx, in.scroll_y += e.dy;
                in.wheel |= e.wheel, in.scroll_stop |= e.stop;
                break;
        }
        note_input();
        main_.frames.request();
    }

    void App::on_key(const wl::KeyEvent &e) {
        if (!e.pressed) {
            return;
        }
        note_input();
        main_.input.keys.push_back(e);
        request_redraw();
    }

    void App::on_text_input(const wl::TextInputEvent &e) {
        log::debug("text input: preedit {}B cursor {}, commit {}B, delete {}/{}", e.preedit.size(), e.preedit_cursor, e.commit.size(), e.delete_before, e.delete_after);
        main_.input.preedit = e.preedit;
        main_.input.preedit_cursor = e.preedit_cursor;
        main_.input.commit += e.commit;
        main_.input.delete_before += e.delete_before;
        main_.input.delete_after += e.delete_after;
        note_input();
        main_.frames.request();
    }

} // namespace lyren
