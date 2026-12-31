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

#include "app/model/accounts.hpp"
#include "app/model/browser.hpp"
#include "app/model/library.hpp"
#include "app/model/playback.hpp"
#include "app/view/chrome.hpp"
#include "app/view/desktop.hpp"
#include "app/view/draw.hpp"
#include "app/view/player_bar.hpp"
#include "app/view/stage.hpp"
#include "core/i18n.hpp"
#include "core/log.hpp"
#include "sys/config.hpp"
#include "sys/paths.hpp"
#include "text/icons.hpp"
#include "wl/clipboard.hpp"
#include "wl/input.hpp"

namespace lyren {

    constexpr float titlebar_h = metrics::titlebar_h;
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

    static std::string color_hex(ui::Color c) {
        auto u8 = [](float v) {
            return static_cast<unsigned>(std::lround(std::clamp(v, 0.f, 1.f) * 255.f));
        };
        return std::format("#{:02x}{:02x}{:02x}{:02x}", u8(c.r), u8(c.g), u8(c.b), u8(c.a));
    }

    Providers App::init_providers() {
        Providers p{ncm_, qq_, qishui_, kugou_, bodian_};
        StringHashSet seen;
        for (const auto &srv : config_.config.subsonic) {
            if (srv.id.empty() || !seen.insert(srv.id).second) {
                continue;
            }
            auto inst = std::make_unique<subsonic::Subsonic>(loop_, http_, srv.id);
            const std::string label = srv.name.empty() ? srv.id : srv.name;
            p.add({.source = Source::subsonic, .instance = srv.id, .name = label, .short_name = label, .provider = inst.get()});
            subsonic_providers_.push_back(std::move(inst));
        }
        return p;
    }

    Result<std::string> App::upsert_subsonic_server(Config::SubsonicServer server) {
        std::vector<Config::SubsonicServer> next = config_.config.subsonic;
        if (server.id.empty()) {
            server.id = make_subsonic_id(server.name, server.url, next);
        }
        if (server.name.empty()) {
            server.name = server.id;
        }
        auto it = std::ranges::find(next, server.id, &Config::SubsonicServer::id);
        if (it != next.end()) {
            *it = server;
        } else {
            next.push_back(server);
        }
        if (auto r = save_subsonic_servers(config_, next); !r) {
            return std::unexpected(r.error());
        }
        log::info("config: saved subsonic server {}", server.id);
        sync_subsonic_servers(false, false);
        return server.id;
    }

    void App::remove_subsonic_server(std::string_view id) {
        std::vector<Config::SubsonicServer> next = config_.config.subsonic;
        if (std::erase_if(next, [&](const Config::SubsonicServer &s) {
                return s.id == id;
            }) == 0) {
            return;
        }
        if (auto r = save_subsonic_servers(config_, next); !r) {
            return toast(r.error());
        }
        log::info("config: removed subsonic server {}", id);
        sync_subsonic_servers(true, true);
    }

    void App::sync_subsonic_servers(bool init_new, bool erase_removed_creds) {
        StringHashSet wanted;
        for (const auto &srv : config_.config.subsonic) {
            if (!srv.id.empty()) {
                wanted.insert(srv.id);
            }
        }
        for (auto it = subsonic_providers_.begin(); it != subsonic_providers_.end();) {
            const std::string id = (*it)->instance();
            if (!wanted.contains(id)) {
                const SourceKey sk{Source::subsonic, id};
                (*it)->on_session_changed(nullptr);
                (*it)->cancel_login();
                shell_.env.providers.remove(Source::subsonic, id);
                shell_.accounts.on_provider_removed(sk, erase_removed_creds);
                shell_.library.reset(sk);
                shell_.browser.on_source_removed(sk);
                retired_subsonic_.push_back(std::move(*it));
                it = subsonic_providers_.erase(it);
            } else {
                ++it;
            }
        }
        StringHashSet added;
        for (const auto &srv : config_.config.subsonic) {
            if (srv.id.empty() || !added.insert(srv.id).second) {
                continue;
            }
            const std::string label = srv.name.empty() ? srv.id : srv.name;
            auto existing = std::ranges::find_if(subsonic_providers_, [&](const auto &ptr) {
                return ptr->instance() == srv.id;
            });
            if (existing != subsonic_providers_.end()) {
                shell_.env.providers.add({.source = Source::subsonic, .instance = srv.id, .name = label, .short_name = label, .provider = existing->get()});
                shell_.accounts.on_provider_updated({Source::subsonic, srv.id}, init_new);
            } else {
                auto inst = std::make_unique<subsonic::Subsonic>(loop_, http_, srv.id);
                subsonic::Subsonic *raw = inst.get();
                subsonic_providers_.push_back(std::move(inst));
                shell_.env.providers.add({.source = Source::subsonic, .instance = srv.id, .name = label, .short_name = label, .provider = raw});
                shell_.accounts.on_provider_added({Source::subsonic, srv.id}, init_new);
            }
        }
        request_redraw();
    }

    static void feed_pointer(ui::FrameInput &in, const wl::PointerEvent &e, uint32_t mods) {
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
                in.actions.push_back({.x = e.x, .y = e.y, .button = e.button, .press = true, .mods = mods});
                if (e.button == BTN_LEFT) {
                    in.left_down = true;
                }
                break;
            case wl::PointerEvent::release:
                if (e.button == BTN_LEFT) {
                    in.left_down = false;
                }
                in.actions.push_back({.x = e.x, .y = e.y, .button = e.button, .press = false, .mods = mods});
                break;
            case wl::PointerEvent::scroll:
                in.scroll_x += e.dx, in.scroll_y += e.dy;
                in.wheel |= e.wheel, in.scroll_stop |= e.stop;
                break;
        }
    }

    App::App(Loop &loop, Bus &bus, ConfigFile config, std::vector<std::string> script, std::vector<std::string> initial_uris)
    : loop_(loop),
      bus_(bus),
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
      local_(loop, &store_, {}, config_.config.local.album_group, config_.config.local.album_sort),
      images_(
          loop, http_, renderer_,
          [this](Images::Change change) {
              if (window_ && change.visible) {
                  main_.frames.request();
              }
              const Track *cur = shell_.playback.current();
              if (change.url.empty() || (cur && cur->cover == change.url)) {
                  if (lyrics_) {
                      overlay_.frames.request();
                  }
                  if (tray_menu_) {
                      tray_surface_.frames.request();
                  }
                  if (lyrics_bus_ && lyrics_bus_->presenter_available() && shell_.desktop.enabled()) {
                      sync_lyrics_bus();
                  }
              }
          },
          [this] {
              return now();
          },
          script.empty() ? paths::cache_dir() / "covers" : std::filesystem::path{}),
      shell_(ShellDeps{.loop = loop,
                       .http = http_,
                       .player = player_,
                       .providers = init_providers(),
                       .images = images_,
                       .store = &store_,
                       .config = config_.config,
                       .set_settings =
                           [this](std::span<const SettingChange> changes) {
                               Config previous = config_.config;
                               if (auto r = save_settings(config_, changes); !r) {
                                   return toast(r.error());
                               }
                               font_preview_.reset();
                               for (const auto &c : changes) {
                                   log::info("config: {}.{} = {}", c.section, c.key, c.value);
                               }
                               config_updated(std::move(previous));
                           },
                       .preview_fonts =
                           [this](std::optional<text::FontSpec> fonts) {
                               preview_fonts(std::move(fonts));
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
                               open_external(config_.path.string());
                           },
                       .purge_data =
                           [this] {
                               if (!script_.empty()) {
                                   return log::info("purge user data requested");
                               }
                               purge_on_exit_ = true;
                               loop_.quit();
                           },
                       .open_url =
                           [this](std::string_view url) {
                               open_external(url);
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
                                  .visible =
                                      [this] {
                                          return window_ != nullptr;
                                      },
                                  .show =
                                      [this] {
                                          show_window("", lyrics_ ? lyrics_->surface() : nullptr);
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
      tray_view_(shell_),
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
          }),
      tray_surface_(
          loop,
          [this] {
              return tray_menu_ && tray_menu_->frame_pending();
          },
          [this] {
              render_tray_menu();
          }) {
        local_.refresh_labels();
        local_.on_change = [this] {
            shell_.browser.on_local_changed();
        };
        local_.set_folders(config_.config.local.folders);
        display_.on_outputs_changed = [this] {
            loop_.defer([this] {
                sync_desktop_lyrics(true);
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
                                             close_tray_menu();
                                             toggle_window();
                                         },
                                     .context_menu =
                                         [this](int x, int y) {
                                             loop_.defer([this, x, y] {
                                                 if (display_.layer_shell) {
                                                     toggle_tray_menu(x, y);
                                                 } else {
                                                     show_window("");
                                                 }
                                             });
                                         },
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
                                     .show =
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
                                 std::move(icon), !display_.layer_shell);
            lyrics_bus_ = LyricsBus::create(bus, {
                                                     .set_enabled =
                                                         [this](bool on) {
                                                             shell_.desktop.set_enabled(on);
                                                         },
                                                     .set_island =
                                                         [this](bool on) {
                                                             shell_.desktop.set_island(on);
                                                         },
                                                     .cycle_aux =
                                                         [this] {
                                                             shell_.stage.cycle_aux();
                                                         },
                                                     .toggle_like =
                                                         [this] {
                                                             if (const Track *cur = shell_.playback.current(); cur && shell_.env.provider(*cur).capabilities.likes) {
                                                                 shell_.library.toggle_like(*cur);
                                                             }
                                                         },
                                                     .adjust_offset =
                                                         [this](int32_t delta_ms) {
                                                             shell_.playback.adjust_lyric_offset(delta_ms);
                                                         },
                                                     .show_window =
                                                         [this] {
                                                             show_window("");
                                                         },
                                                     .live_clock =
                                                         [this] {
                                                             return current_lyrics_clock();
                                                         },
                                                     .on_presenter_changed =
                                                         [this](bool available) {
                                                             loop_.defer([this, available] {
                                                                 if (closing_) {
                                                                     return;
                                                                 }
                                                                 if (available) {
                                                                     seen_presenter_ = true;
                                                                     sync_desktop_lyrics(true);
                                                                 } else if (!seen_presenter_ && !display_.layer_shell && shell_.desktop.enabled()) {
                                                                     // Startup probe found no external presenter; clear a stale saved toggle quietly.
                                                                     // Keep the toggle intact on transient drops (e.g. GNOME Shell lock screen disable/enable).
                                                                     shell_.desktop.set_enabled(false);
                                                                 } else {
                                                                     sync_lyrics_clock_timer();
                                                                 }
                                                                 request_redraw();
                                                             });
                                                         },
                                                 });
            update_tray();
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
            if (!display_.layer_shell) {
                gnome_ext_ = GnomeExtension::create(bus, {
                                                             .on_change =
                                                                 [this] {
                                                                     request_redraw();
                                                                 },
                                                             .on_notice =
                                                                 [this](std::string msg, bool is_error) {
                                                                     if (is_error) {
                                                                         log::warn("{}", msg);
                                                                     }
                                                                     main_.ui.toast(std::move(msg), is_error ? "triangle-alert" : "circle-check", is_error);
                                                                     request_redraw();
                                                                 },
                                                             .on_toggled =
                                                                 [this](bool active) {
                                                                     loop_.defer([this, active] {
                                                                         if (closing_) {
                                                                             return;
                                                                         }
                                                                         if (active) {
                                                                             seen_presenter_ = true;
                                                                             if (!shell_.desktop.enabled()) {
                                                                                 shell_.desktop.set_enabled(true);
                                                                             } else {
                                                                                 sync_desktop_lyrics(true);
                                                                             }
                                                                         } else if (shell_.desktop.enabled()) {
                                                                             shell_.desktop.set_enabled(false);
                                                                         }
                                                                         request_redraw();
                                                                     });
                                                                 },
                                                         });
                shell_.gnome_extension = gnome_ext_.get();
            }
            shell_.playback.on_publish = [this] {
                update_tray();
                sync_lyrics_bus();
            };
            shell_.playback.on_lyrics = [this] {
                sync_lyrics_bus();
            };
            shell_.playback.on_seeked = [this](double song_at) {
                if (lyrics_bus_) {
                    lyrics_bus_->sync_clock({.advancing = shell_.playback.advancing(),
                                             .position_us = static_cast<int64_t>(std::llround(song_at * 1e6)),
                                             .rate = shell_.playback.speed(),
                                             .monotonic_us = monotonic_us_now()});
                }
            };
            shell_.library.subscribe([this](const Library::Event &e) {
                if (e.kind == Library::Event::Kind::liked || e.kind == Library::Event::Kind::loaded || e.kind == Library::Event::Kind::left) {
                    sync_lyrics_bus();
                }
            });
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
        images_.resolve_url = [this](std::string_view uri, int px) -> std::string {
            if (const auto parsed = subsonic::parse_cover_uri(uri)) {
                auto it = std::ranges::find_if(subsonic_providers_, [&](const auto &p) {
                    return p->instance() == parsed->first;
                });
                if (it != subsonic_providers_.end()) {
                    return (*it)->resolve_cover_url(parsed->second, px);
                }
            }
            return {};
        };
        shell_.accounts.on_probe_subsonic = [this]() -> std::unique_ptr<Provider> {
            return std::make_unique<subsonic::Subsonic>(loop_, http_, std::string{});
        };
        shell_.accounts.on_upsert_subsonic = [this](Config::SubsonicServer server) {
            return upsert_subsonic_server(std::move(server));
        };
        shell_.accounts.on_remove_subsonic = [this](std::string_view id) {
            remove_subsonic_server(id);
        };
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

    void App::open_external(std::string_view target) {
        if (target.empty()) {
            return;
        }
        if (!script_.empty()) {
            return log::info("open external requested: {}", target);
        }
        pid_t pid;
        std::string arg(target);
        std::array<const char *, 3> argv = {"xdg-open", arg.c_str(), nullptr};
        posix_spawnp(&pid, "xdg-open", nullptr, nullptr, const_cast<char *const *>(argv.data()), environ);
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
                [this](bool) {
                    request_redraw();
                },
            .text_input =
                [this](const wl::TextInputEvent &e) {
                    on_text_input(e);
                },
        };
        const int w = saved_w_ > 0 ? std::max(saved_w_, 720) : 1180, h = saved_h_ > 0 ? std::max(saved_h_, 480) : 760;
        window_ = std::make_unique<wl::Window>(display_, std::move(cb), w, h);
        window_->set_title("Lyren");
        window_->set_shadow(shadow_margin, resize_border);
        main_.target = renderer_.create_target(display_.display, window_->surface());
        main_.hash = 0;
    }

    void App::destroy_window() {
        if (window_) {
            std::tie(saved_w_, saved_h_) = window_->normal_size();
        }
        shell_.stage.on_window_configure(false);
        main_.ui.dismiss_overlays();
        main_.frames.reset();
        if (main_.target) {
            renderer_.destroy_target(main_.target);
            main_.target = nullptr;
        }
        window_.reset();
        main_.input = {};
        main_.hash = 0;
        resize_edges_ = 0;
        display_.input->set_text_input({});
        text_->shaper.release_surface(text::Shaper::Surface::window);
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
        destroy_window();
        renderer_.trim();
        malloc_trim(0);
        loop_.cancel(hide_trim_timer_);
        hide_trim_timer_ = loop_.after(30s, [this] {
            hide_trim_timer_ = 0;
            if (!window_) {
                images_.trim_to(2u << 20);
                renderer_.trim();
                malloc_trim(0);
            }
        });
        shell_.save(std::pair{saved_w_, saved_h_}, false);
        log::info("window hidden to background");
    }

    void App::show_window(std::string_view token, wl_surface *source) {
        if (!script_.empty()) {
            return log::info("raise requested ({})", token.empty() ? "no token" : token);
        }
        loop_.cancel(hide_trim_timer_);
        hide_trim_timer_ = 0;
        if (!window_) {
            create_window();
            note_input();
            request_redraw();
            log::info("window restored from background");
        }
        window_->activate(std::string(token), source);
    }

    void App::toggle_window() {
        if (window_) {
            hide_window();
        } else {
            show_window("");
        }
    }

    void App::update_tray() {
        if (!tray_) {
            return;
        }
        const Track *t = shell_.playback.current();
        tray_->set_tooltip(t ? t->title : "Lyren", t ? t->artist : "");
        const size_t qn = shell_.playback.queue().size();
        std::string label;
        if (t) {
            label = t->artist.empty() ? t->title : std::format("{} · {}", t->title, t->artist);
        }
        tray_->set_menu_state({
            .track_label = std::move(label),
            .has_track = t != nullptr,
            .playing = shell_.playback.playing(),
            .can_prev = qn > 1,
            .can_next = qn > 1 || (t && shell_.playback.radio({t->source, t->instance})),
            .lyrics_enabled = shell_.desktop.enabled(),
        });
    }

    ui::Theme App::resolve_theme(double now, bool &accent_moving) {
        ui::Theme t = theme_;
        if (theme_.auto_accent) {
            t.stage_accent = shell_.accent(now, true, accent_moving, theme_.stage_accent);
            t.accent = theme_.dark ? t.stage_accent : shell_.accent(now, false, accent_moving, theme_.accent);
        }
        const double dur = 0.28 * static_cast<double>(t.motion);
        if (dur > 0 && now >= theme_time_ && now - theme_time_ < dur) {
            const float k = ui::ease::standard(static_cast<float>((now - theme_time_) / dur));
            t = t.mix(theme_from_, 1.f - k);
            accent_moving = true;
        }
        return t;
    }

    App::~App() {
        closing_ = true;
        bus_.watch_color_scheme({});
        shell_.global_shortcuts = nullptr;
        shell_.gnome_extension = nullptr;
        shell_.playback.on_publish = nullptr;
        shell_.playback.on_lyrics = nullptr;
        shell_.playback.on_seeked = nullptr;
        gnome_ext_.reset();
        lyrics_bus_.reset();
        tray_.reset();
        if (!purge_on_exit_) {
            shell_.playback.flush_local_listen();
            shell_.save(window_ ? std::optional{window_->normal_size()} : std::optional{std::pair{saved_w_, saved_h_}}, true);
        } else {
            player_.stop();
        }
        if (lyrics_) {
            close_desktop_lyrics();
        }
        close_tray_menu();
        if (main_.target) {
            renderer_.destroy_target(main_.target);
            main_.target = nullptr;
        }
        window_.reset();
        loop_.cancel(idle_timer_);
        loop_.cancel(hide_trim_timer_);
        loop_.cancel(lyrics_clock_timer_);
        audio::Spool::shutdown_cache();
    }

    void App::load_text() {
        const text::FontSpec &want = font_preview_ ? *font_preview_ : config_.config.theme.fonts;
        if (text_ && loaded_fonts_ == want) {
            return;
        }
        loaded_fonts_ = want;
        text_.emplace(renderer_, want);
        shell_.stage.invalidate_text_layout();
        shell_.desktop.invalidate_text_layout();
        main_.ui.invalidate_text_layout();
        overlay_.ui.invalidate_text_layout();
        tray_surface_.ui.invalidate_text_layout();
    }

    void App::preview_fonts(std::optional<text::FontSpec> fonts) {
        if (closing_ || font_preview_ == fonts) {
            return;
        }
        font_preview_ = std::move(fonts);
        loop_.defer([this] {
            if (closing_) {
                return;
            }
            load_text();
            request_redraw();
        });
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
        const float scroll_speed = static_cast<float>(clamp_scroll_speed(config_.config.interface.scroll_speed));
        main_.ui.set_scroll_speed(scroll_speed);
        overlay_.ui.set_scroll_speed(scroll_speed);
        tray_surface_.ui.set_scroll_speed(scroll_speed);
        std::string errors;
        ui::Theme next = ui::Theme::from(config_.config, errors, shell_.theme_env);
        const bool startup = !theme_ready_;
        if (startup) {
            theme_ = frame_theme_ = theme_from_ = std::move(next);
            theme_ready_ = true;
        } else {
            const bool changed = theme_.dark != next.dark || theme_.bg != next.bg || theme_.surface != next.surface || theme_.elevated != next.elevated ||
                                 theme_.border != next.border || theme_.text != next.text || theme_.text_dim != next.text_dim || theme_.accent != next.accent ||
                                 theme_.stage_accent != next.stage_accent || theme_.danger != next.danger || theme_.hover != next.hover || theme_.press != next.press ||
                                 theme_.shadow != next.shadow || theme_.auto_accent != next.auto_accent || theme_.neutral_accent != next.neutral_accent;
            if (changed && next.motion > 0) {
                theme_from_ = frame_theme_;
                theme_time_ = now();
            }
            theme_ = std::move(next);
        }
        if (!errors.empty()) {
            toast(errors.substr(0, errors.find('\n')));
        }
        update_tray();
        sync_desktop_lyrics(startup);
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
            if (previous.local.album_group != config_.config.local.album_group) {
                local_.set_album_group(config_.config.local.album_group);
            }
            if (previous.local.album_sort != config_.config.local.album_sort) {
                local_.set_album_sort(config_.config.local.album_sort);
            }
            if (previous.local.folders != config_.config.local.folders) {
                local_.set_folders(config_.config.local.folders);
            }
            if (previous.subsonic != config_.config.subsonic) {
                sync_subsonic_servers(true, false);
            }
            load_text();
            apply_config();
            if (previous.interface.language != config_.config.interface.language) {
                local_.refresh_labels();
            }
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
        if (tray_menu_) {
            tray_surface_.frames.request();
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

    template <class Pass>
    bool App::run_passes(Surface &surf, Pass &&pass) {
        // A full atlas is cleared mid-frame, or transport input switches tracks after a view already drew;
        // redraw once with the events already handled so no torn frame is presented.
        bool track_switched = false;
        for (int i = 0; i < 3; ++i) {
            const uint64_t lyric_before = shell_.playback.lyrics_serial();
            const double track_before = shell_.playback.changed_at();
            text_->atlas.begin_frame();
            const bool stop = pass();
            surf.input.consumed();
            const bool switched = shell_.playback.lyrics_serial() != lyric_before || shell_.playback.changed_at() != track_before;
            track_switched |= switched;
            if (stop || (!text_->atlas.reset() && !switched)) {
                break;
            }
        }
        return track_switched;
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
                renderer_.trim();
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
        const uint32_t bw = window_->buffer_width();
        const uint32_t bh = window_->buffer_height();
        renderer_.resize(*main_.target, bw, bh);
        main_.input.mods = display_.input->mods();
        text_->shaper.begin_frame(text::Shaper::Surface::window);
        const bool track_switched = run_passes(main_, [&] {
            build(t);
            return false;
        });
        if (track_switched) {
            overlay_.frames.request();
        }
        present(main_, bw, bh, window_->configure_pending(), [this] {
            window_->prepare_present();
        });
        after_frame(start);
    }

    void App::build(double now) {
        auto &p = text_->painter;
        auto &ui = main_.ui;
        bool accent_moving = false;
        frame_theme_ = resolve_theme(now, accent_moving);
        stage_theme_ = frame_theme_.stage(frame_theme_.stage_accent);

        float m = static_cast<float>(window_->margin()), w = static_cast<float>(window_->width()), h = static_cast<float>(window_->height());
        const float scale = static_cast<float>(window_->scale());
        images_.set_scale(scale);
        p.begin(scale, m, m);

        bool floating = window_->client_side() && m > 0;
        float radius = floating ? frame_theme_.radius_window(metrics::shell_gap) : 0;
        if (floating) {
            p.shadow({0, 0, w, h}, radius, 22, frame_theme_.shadow, true);
        }
        p.rect({0, 0, w, h}, frame_theme_.bg, radius, floating ? frame_theme_.surface_edge(1.1f) : ui::Color{}, floating ? 1 : 0);

        ui.window_radius = radius;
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
        const float side_w = shell_.sidebar_width(ui, bar.w);
        const float shown = std::clamp(1.f - stage * 2.5f, 0.f, 1.f);
        if (window_->client_side() && !window_->fullscreen()) {
            const float active = ui.anim(ui.id("win-act"), window_->activated() ? 1.f : 0.f, ui::pace::steady);
            ui::Rect ctl = ui::cut_right(r, 3 * 36 + 2 * 4 + 24);
            if (shown > 0.01f) {
                p.rect({ctl.x + 6, bar.y + (bar.h - 16) / 2, 1, 16}, t.line(0.9f * shown));
            }
            float x = ctl.x + 16, y = bar.y + (bar.h - 30) / 2;
            if (window_button(ui.id("win-min"), {x, y, 36, 30}, "minus", 16, false, active)) {
                window_->minimize();
            }
            if (window_button(ui.id("win-max"), {x + 40, y, 36, 30}, window_->maximized() ? "copy" : "square", 14, false, active)) {
                window_->toggle_maximize();
            }
            if (window_button(ui.id("win-close"), {x + 80, y, 36, 30}, "x", 16, true, active)) {
                handle_close();
            }
            const ui::Rect mark = ui::cut_left(r, side_w);
            const float labels = std::clamp((side_w - metrics::rail_w) / (metrics::sidebar_w - metrics::rail_w), 0.f, 1.f);
            const float icon_cx = mark.x + std::lerp(side_w * 0.5f, metrics::sidebar_icon_cx, labels);
            p.icon("lyren", {icon_cx - 10, bar.y + (bar.h - 20) / 2, 20, 20}, t.accent.with_alpha(shown));
            if (shown * labels > 0.01f) {
                const auto brand_style = t.style(ui::type::lead, t.text_dim.mix(t.text, active).with_alpha(shown * labels), text::semibold);
                const float avail = std::max(0.f, mark.right() - (mark.x + metrics::sidebar_text_x) - 8);
                p.text_in({mark.x + metrics::sidebar_text_x, bar.y, avail, bar.h}, "Lyren", brand_style);
            }
        } else {
            ui::cut_left(r, side_w);
            ui::cut_right(r, metrics::shell_gap);
        }
        shell_.chrome.top_bar(ui, r, side_w + (bar.w - side_w - metrics::shell_gap) * 0.5f);
        ui.use_theme(saved);
    }

    bool App::window_button(ui::Id id, ui::Rect r, std::string_view icon, float size, bool close, float active) {
        auto &p = text_->painter;
        auto &ui = main_.ui;
        const auto &t = ui.theme();
        auto it = ui.interact(id, r);
        if (it.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        const auto [hot, down] = ui.feel(id, it, ui::pace::quick);
        ui::Color fg = t.text_dim.mix(t.text, active);
        if (hot > 0) {
            p.rect(r, close ? t.danger.with_alpha(hot * (1.f - 0.2f * down)) : t.hover.mix(t.press, down).with_alpha(hot), t.radius_s());
        }
        if (close) {
            fg = fg.mix({1, 1, 1, 1}, hot);
        }
        p.icon(icon, ui::center(r, size, size), fg);
        return it.clicked;
    }

    // Presses no widget took: empty title bar moves, maximizes or opens the window menu.
    void App::caption_press(const ui::PointerAction &a) {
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
        if (ui.text_input.enabled && window_) {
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

        // A frame that handled input may have changed what the desktop lyrics or tray popup show.
        if (ui.needs_redraw()) {
            if (lyrics_) {
                overlay_.frames.request();
            }
            if (tray_menu_) {
                tray_surface_.frames.request();
            }
        }
        main_.frames.after(ui, frame_start, start_, config_.config.render.max_fps);
    }

    LyricsClock App::current_lyrics_clock() {
        return {
            .advancing = shell_.playback.advancing(),
            .position_us = static_cast<int64_t>(std::llround(shell_.playback.song_time() * 1e6)),
            .rate = shell_.playback.speed(),
            .monotonic_us = monotonic_us_now(),
        };
    }

    void App::sync_lyrics_clock_timer() {
        const bool want = !closing_ && lyrics_bus_ && lyrics_bus_->presenter_available() && shell_.desktop.enabled() && shell_.playback.playing();
        if (!want) {
            loop_.cancel(std::exchange(lyrics_clock_timer_, 0));
            return;
        }
        if (lyrics_clock_timer_) {
            return;
        }
        auto tick = [this](this auto &&self) -> void {
            lyrics_clock_timer_ = loop_.after(250ms, [this, self] {
                lyrics_clock_timer_ = 0;
                if (closing_ || !lyrics_bus_ || !lyrics_bus_->presenter_available() || !shell_.desktop.enabled() || !shell_.playback.playing()) {
                    return;
                }
                lyrics_bus_->check_clock(current_lyrics_clock());
                self();
            });
        };
        tick();
    }

    void App::sync_lyrics_bus() {
        if (!lyrics_bus_ || closing_) {
            return;
        }
        const Track *cur = shell_.playback.current();
        const bool external_active = lyrics_bus_->presenter_available() && shell_.desktop.enabled();
        const ui::Color accent = theme_.auto_accent ? shell_.stage_accent(theme_.stage_accent, external_active) : theme_.stage_accent;
        const auto &opts = config_.config.desktop_lyrics;
        LyricsBusState st{
            .enabled = shell_.desktop.enabled(),
            .island = shell_.desktop.is_island(),
            .aux = shell_.stage.aux(),
            .loading = shell_.playback.lyrics_loading(),
            .offset_ms = shell_.playback.lyric_offset_ms(),
            .track_at = shell_.playback.changed_at(),
            .lyrics_serial = shell_.playback.lyrics_serial(),
            .style =
                {
                    .lines = opts.lines,
                    .align = opts.align,
                    .font_size = theme_.lyric_size,
                    .font_family = config_.config.theme.fonts.lyrics,
                    .sung_color = color_hex(theme_.lyric_sung.value_or(accent)),
                    .text_color = color_hex(theme_.lyric_text),
                    .outline_color = color_hex(theme_.lyric_outline),
                    .accent_color = color_hex(accent),
                    .opacity = theme_.lyric_opacity,
                    .auto_hide = opts.auto_hide,
                    .island_progress = opts.island.progress,
                    .island_translation = opts.island.translation,
                },
            .clock = current_lyrics_clock(),
        };
        if (cur) {
            st.title = cur->title;
            st.artist = cur->artist;
            st.duration_us = static_cast<int64_t>(std::llround(shell_.playback.timeline().duration() * 1e6));
            st.can_like = shell_.env.provider(*cur).capabilities.likes;
            st.liked = st.can_like && shell_.library.liked(*cur);
        }
        lyrics_bus_->update(st, shell_.playback.lyrics());
        sync_lyrics_clock_timer();
    }

    void App::sync_desktop_lyrics(bool quiet) {
        const bool want = shell_.desktop.enabled();
        if (want && !display_.layer_shell) {
            if (lyrics_bus_ && (lyrics_bus_->presenter_available() || lyrics_bus_->presenter_pending())) {
                update_tray();
                sync_lyrics_bus();
                return;
            }
            shell_.desktop.set_enabled(false);
            update_tray();
            sync_lyrics_bus();
            if (gnome_ext_ && gnome_ext_->available()) {
                using S = GnomeExtension::Status;
                const S st = gnome_ext_->status();
                if (!quiet && st == S::disabled) {
                    gnome_ext_->set_enabled(true);
                } else if (!quiet) {
                    if (st == S::relogin) {
                        toast(std::string(tr("GNOME Shell extension installed; log out and back in to activate")));
                    } else if (st == S::error) {
                        toast(std::string(tr("Failed to load in GNOME Shell")));
                    } else {
                        toast(std::string(tr("Install the GNOME Shell extension in Settings to use desktop lyrics")));
                    }
                }
            } else if (!quiet) {
                toast(std::string(tr("Desktop lyrics require layer-shell or the GNOME Shell extension")));
            }
            return;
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
            lyrics_ = std::make_unique<wl::LayerSurface>(display_, std::move(cb),
                                                         wl::LayerOptions{
                                                             .layer = script_.empty() ? wl::Layer::top : wl::Layer::bottom,
                                                             .name = "lyren-lyrics",
                                                             .output = wanted_output,
                                                         });
            lyrics_output_ = wanted_output;
            lyrics_output_name_ = wanted_name;
            overlay_.target = renderer_.create_target(display_.display, lyrics_->surface());
            overlay_.hash = 0;
        } else if (!want && lyrics_) {
            if (closing_ || theme_.motion == 0 || shell_.desktop.overlay_closed()) {
                close_desktop_lyrics();
            }
        }
        if (lyrics_) {
            overlay_.frames.request();
        }
        update_tray();
        sync_lyrics_bus();
    }

    void App::close_desktop_lyrics() {
        if (!lyrics_) {
            return;
        }
        overlay_.frames.reset();
        renderer_.destroy_target(overlay_.target);
        overlay_.target = nullptr;
        lyrics_.reset();
        lyrics_output_ = nullptr;
        lyrics_output_name_.clear();
        text_->shaper.release_surface(text::Shaper::Surface::overlay);
        overlay_.ui = {};
        overlay_.input = {};
        overlay_.hash = 0;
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
        const bool track_switched = run_passes(overlay_, [&] {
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
            return false;
        });
        if (track_switched) {
            main_.frames.request();
        }
        lyrics_->set_input(static_cast<int>(std::floor(input.x)), static_cast<int>(std::floor(input.y)), static_cast<int>(std::ceil(input.w)),
                           static_cast<int>(std::ceil(input.h)));
        present(overlay_, bw, bh, lyrics_->needs_commit(), [this] {
            lyrics_->prepare_present();
        });
        if (!shell_.desktop.enabled() && shell_.desktop.overlay_closed()) {
            loop_.defer([this] {
                if (!shell_.desktop.enabled() && shell_.desktop.overlay_closed()) {
                    close_desktop_lyrics();
                }
            });
            return;
        }
        if (display_.input->pointer_focus() == lyrics_.get()) {
            display_.input->set_cursor(overlay_.ui.cursor);
        }
        overlay_.frames.after(overlay_.ui, start, start_, config_.config.render.max_fps);
    }

    void App::on_lyrics_pointer(const wl::PointerEvent &e) {
        feed_pointer(overlay_.input, e, display_.input->mods());
        overlay_.frames.request();
    }

    void App::toggle_tray_menu(int x, int y) {
        if (tray_menu_) {
            if (!tray_view_.closing()) {
                if (tray_anchored_ && theme_.motion > 0) {
                    tray_view_.close(now());
                    tray_surface_.frames.request();
                } else {
                    close_tray_menu();
                }
                return;
            }
            close_tray_menu();
        }
        if (!display_.layer_shell) {
            return;
        }
        const uint64_t gen = ++tray_gen_;
        tray_view_.open(static_cast<float>(x), static_cast<float>(y), x >= 0 && y >= 0 && (x > 0 || y > 0), now());
        tray_anchored_ = false;
        tray_focused_ = false;
        tray_surface_.input = {};

        auto defer_close = [this, gen] {
            loop_.defer([this, gen] {
                if (tray_gen_ == gen) {
                    close_tray_menu();
                }
            });
        };
        auto defer_dismiss = [this, gen] {
            loop_.defer([this, gen] {
                if (tray_gen_ != gen || !tray_menu_) {
                    return;
                }
                if (tray_anchored_ && theme_.motion > 0 && !tray_view_.closing()) {
                    tray_view_.close(now());
                    tray_surface_.frames.request();
                } else if (!tray_view_.closing()) {
                    close_tray_menu();
                }
            });
        };
        wl::LayerSurface::Callbacks cb{
            .configure =
                [this] {
                    tray_surface_.frames.request();
                },
            .closed = defer_close,
            .frame =
                [this] {
                    tray_surface_.frames.frame_done();
                },
            .pointer =
                [this](const wl::PointerEvent &e) {
                    on_tray_pointer(e);
                },
            .key =
                [this](const wl::KeyEvent &e) {
                    on_tray_key(e);
                },
            .focus =
                [this, defer_dismiss](bool focused) {
                    if (focused) {
                        tray_focused_ = true;
                    } else if (tray_focused_) {
                        defer_dismiss();
                    }
                },
        };
        tray_menu_ = std::make_unique<wl::LayerSurface>(display_, std::move(cb),
                                                        wl::LayerOptions{
                                                            .layer = wl::Layer::overlay,
                                                            .name = "lyren-tray-menu",
                                                            .cover_panels = true,
                                                            .keyboard = wl::LayerKeyboard::exclusive,
                                                        });
        tray_surface_.target = renderer_.create_target(display_.display, tray_menu_->surface());
        tray_surface_.hash = 0;
        note_input();
        tray_surface_.frames.request();
    }

    void App::close_tray_menu() {
        ++tray_gen_;
        loop_.cancel(std::exchange(tray_anchor_timer_, 0));
        if (!tray_menu_) {
            return;
        }
        tray_surface_.frames.reset();
        renderer_.destroy_target(tray_surface_.target);
        tray_surface_.target = nullptr;
        tray_menu_.reset();
        tray_surface_.ui = {};
        tray_surface_.input = {};
        tray_surface_.hash = 0;
        tray_anchored_ = false;
        tray_focused_ = false;
        text_->shaper.release_surface(text::Shaper::Surface::popup);
    }

    void App::render_tray_menu() {
        if (!tray_menu_ || !tray_surface_.frames.begin()) {
            return;
        }
        const auto start = Clock::now();
        const double t = elapsed(start);
        const float w = static_cast<float>(tray_menu_->width()), h = static_cast<float>(tray_menu_->height());
        const uint32_t bw = tray_menu_->buffer_width(), bh = tray_menu_->buffer_height();
        renderer_.resize(*tray_surface_.target, bw, bh);
        tray_menu_->set_input(0, 0, tray_menu_->width(), tray_menu_->height());

        if (!tray_anchored_) {
            text_->painter.begin(static_cast<float>(tray_menu_->scale()), 0, 0);
            present(tray_surface_, bw, bh, tray_menu_->needs_commit(), [this] {
                tray_menu_->prepare_present();
            });
            // Start the 40 ms fallback after the transparent probe frame is committed so swapchain creation
            // does not eat the window for wl_pointer.enter to report the exact cursor position.
            if (!tray_anchor_timer_) {
                const uint64_t gen = tray_gen_;
                tray_anchor_timer_ = loop_.after(40ms, [this, gen] {
                    tray_anchor_timer_ = 0;
                    if (tray_gen_ == gen && tray_menu_ && !tray_anchored_) {
                        tray_anchored_ = true;
                        tray_view_.restart(now());
                        tray_surface_.frames.request();
                    }
                });
            }
            return;
        }

        const float scale = static_cast<float>(tray_menu_->scale());
        if (!window_) {
            images_.set_scale(scale);
        }
        tray_surface_.input.mods = display_.input->mods();
        text_->shaper.begin_frame(text::Shaper::Surface::popup);

        TrayMenu::Action action = TrayMenu::Action::none;
        const bool track_switched = run_passes(tray_surface_, [&] {
            text_->painter.begin(scale, 0, 0);
            bool accent_moving = false;
            tray_theme_ = resolve_theme(t, accent_moving);
            tray_surface_.ui.begin(text_->painter, tray_theme_, w, h, t, tray_surface_.input);
            if (accent_moving) {
                tray_surface_.ui.keep_animating();
            }
            action = tray_view_.draw(tray_surface_.ui, w, h);
            tray_surface_.ui.end();
            return action != TrayMenu::Action::none;
        });

        if (action != TrayMenu::Action::none) {
            wl_surface *source = tray_menu_->surface();
            switch (action) {
                case TrayMenu::Action::show_window:
                    show_window("", source);
                    close_tray_menu();
                    return;
                case TrayMenu::Action::quit:
                    close_tray_menu();
                    loop_.quit();
                    return;
                case TrayMenu::Action::dismiss:
                    if (tray_theme_.motion > 0) {
                        tray_view_.close(t);
                        tray_surface_.ui.keep_animating();
                        break;
                    }
                    close_tray_menu();
                    return;
                case TrayMenu::Action::none:
                    break;
            }
        }
        if (tray_view_.closing()) {
            tray_menu_->set_input(0, 0, 0, 0);
        }

        if (track_switched || tray_surface_.ui.needs_redraw()) {
            if (window_) {
                main_.frames.request();
            }
            if (lyrics_) {
                overlay_.frames.request();
            }
        }
        present(tray_surface_, bw, bh, tray_menu_->needs_commit(), [this] {
            tray_menu_->prepare_present();
        });
        if (tray_view_.dismissed()) {
            close_tray_menu();
            return;
        }
        if (display_.input->pointer_focus() == tray_menu_.get()) {
            display_.input->set_cursor(tray_surface_.ui.cursor);
        }
        tray_surface_.frames.after(tray_surface_.ui, start, start_, config_.config.render.max_fps);
    }

    void App::on_tray_pointer(const wl::PointerEvent &e) {
        if (!tray_menu_) {
            return;
        }
        if (e.type == wl::PointerEvent::enter && !tray_anchored_) {
            loop_.cancel(std::exchange(tray_anchor_timer_, 0));
            tray_anchored_ = true;
            tray_view_.open(e.x, e.y, true, now());
        }
        feed_pointer(tray_surface_.input, e, display_.input->mods());
        note_input();
        tray_surface_.frames.request();
    }

    void App::on_tray_key(const wl::KeyEvent &e) {
        if (!tray_menu_ || !e.pressed) {
            return;
        }
        if (e.keysym == XKB_KEY_Escape && !tray_anchored_) {
            const uint64_t gen = tray_gen_;
            loop_.defer([this, gen] {
                if (tray_gen_ == gen) {
                    close_tray_menu();
                }
            });
            return;
        }
        note_input();
        tray_surface_.input.keys.push_back(e);
        tray_surface_.frames.request();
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
                if (main_.ui.cursor == wl::Cursor::hidden) {
                    main_.ui.cursor = wl::Cursor::arrow;
                }
                resize_edges_ = (in.inside || in.left_down) ? 0 : edges_at(x, y, w, h);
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
        main_.frames.request(e.type == wl::PointerEvent::motion);
    }

    void App::on_key(const wl::KeyEvent &e) {
        if (!e.pressed) {
            return;
        }
        note_input();
        main_.input.keys.push_back(e);
        if (window_) {
            main_.frames.request();
        }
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
