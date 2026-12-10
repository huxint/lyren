#pragma once
#include <doctest/doctest.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "app/images.hpp"
#include "app/store.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"
#include "sys/bus.hpp"
#include "service.hpp"
#include "language_guard.hpp"
#include "text/atlas.hpp"
#include "ui/ui.hpp"
#include "wl/display.hpp"

// The window's content without a window: the shell over a music service that answers at once, drawn a frame at a time,
// with what each frame drew to check its layout by.
namespace lyren::test {

    struct Graphics {
        struct Validation {
            const gfx::Context &context;
            ~Validation() {
                CHECK(context.validation_errors() == 0);
            }
        };

        Loop loop;
        wl::Display display{loop};
        gfx::Context context{display.display};
        Validation validation{context};
        gfx::Renderer renderer{context};
    };

    struct SceneOptions {
        Language language = Language::en;
        bool signed_in = true;
        bool dark = true;
        double motion = 0;
        float font_size = 0;
        float radius = -1;
        std::vector<Track> queue;
        int current = -1;
    };

    class Scene {
    public:
        using Options = SceneOptions;
        static constexpr float titlebar = 48;

        explicit Scene(Options options = {})
        : images_(
              g.loop, http_, g.renderer, [] {},
              [this] {
                  return now;
              }),
          config_(configure(options)),
          shell(deps(options), saved(options)) {
            apply_theme();
            painter.record(true);
            if (options.signed_in) {
                spawn(shell.library.load(Source::netease));
            }
        }

        // A frame of a window w by h, a second after the one before; returns what it drew.
        std::span<const ui::Painter::Run> draw(float w = 1180, float h = 760) {
            return draw(w, h, pointer_, 1.0);
        }
        // A frame advanced by dt seconds, for testing in-flight transitions when motion > 0.
        std::span<const ui::Painter::Run> draw_dt(float w, float h, double dt) {
            return draw(w, h, pointer_, dt);
        }
        std::span<const ui::Painter::Run> step(float w, float h, ui::FrameInput input, double dt) {
            return draw(w, h, input, dt);
        }
        // The pointer comes to rest at (x, y).
        void point(float x, float y) {
            pointer_ = {.x = x, .y = y, .inside = true};
        }
        // A press and release at (x, y), then a frame for what it set off to show.
        std::span<const ui::Painter::Run> click(float x, float y, float w = 1180, float h = 760, uint32_t button = BTN_LEFT) {
            ui::FrameInput input{.x = x, .y = y, .inside = true};
            input.actions = {{.x = x, .y = y, .button = button, .press = true}, {.x = x, .y = y, .button = button, .press = false}};
            draw(w, h, input);
            point(x, y);
            return draw(w, h);
        }
        // Half a click at (x, y): the button goes down, or comes up, and a frame is drawn.
        std::span<const ui::Painter::Run> button(float x, float y, bool press, float w = 1180, float h = 760, double dt = 1.0) {
            pointer_ = {.x = x, .y = y, .inside = true, .left_down = press};
            pointer_.actions = {{.x = x, .y = y, .button = BTN_LEFT, .press = press}};
            return draw(w, h, pointer_, dt);
        }
        // Moves the pointer while keeping left_down state (for drag transitions).
        std::span<const ui::Painter::Run> move(float x, float y, bool left_down, float w = 1180, float h = 760, double dt = 0.016) {
            pointer_ = {.x = x, .y = y, .inside = true, .left_down = left_down};
            return draw(w, h, pointer_, dt);
        }
        // Delivers a vertical scroll wheel event at (x, y).
        std::span<const ui::Painter::Run> wheel(float x, float y, float dy, float w = 1180, float h = 760, double dt = 0.016) {
            pointer_ = {.x = x, .y = y, .inside = true, .scroll_y = dy, .wheel = true};
            return draw(w, h, pointer_, dt);
        }
        // Several clicks batched into a single frame, then a frame for what they set off to show.
        std::span<const ui::Painter::Run> clicks(std::initializer_list<std::pair<float, float>> points, float w = 1180, float h = 760) {
            ui::FrameInput input{.inside = true};
            for (const auto &[x, y] : points) {
                input.x = x;
                input.y = y;
                input.actions.push_back({.x = x, .y = y, .button = BTN_LEFT, .press = true});
                input.actions.push_back({.x = x, .y = y, .button = BTN_LEFT, .press = false});
            }
            draw(w, h, input);
            point(input.x, input.y);
            return draw(w, h);
        }
        std::span<const ui::Painter::Run> click(const ui::Painter::Run &run, float w = 1180, float h = 760) {
            return click(run.box.x + run.box.w / 2, run.box.y + run.box.h / 2, w, h);
        }
        // A key press delivered to the window, followed by a frame for the resulting state to show.
        std::span<const ui::Painter::Run> key(uint32_t keysym, uint32_t mods = 0, float w = 1180, float h = 760) {
            return keys({{.keysym = keysym, .mods = mods, .pressed = true, .repeat = false}}, w, h);
        }
        // Multiple key presses delivered within the same frame, followed by a settle frame.
        std::span<const ui::Painter::Run> keys(std::initializer_list<wl::KeyEvent> list, float w = 1180, float h = 760) {
            ui::FrameInput input = pointer_;
            for (const auto &k : list) {
                input.mods = k.mods;
                input.keys.push_back(k);
            }
            draw(w, h, input);
            return draw(w, h);
        }
        // Commits UTF-8 text into the focused input, followed by a frame for the resulting state to show.
        std::span<const ui::Painter::Run> type(std::string_view text, float w = 1180, float h = 760) {
            ui::FrameInput input = pointer_;
            input.commit = std::string(text);
            draw(w, h, input);
            return draw(w, h);
        }
        // Renders one frame of the desktop lyrics overlay and returns its input rect.
        ui::Rect draw_desktop(float w = 1280, float h = 720, ui::FrameInput input = {}, double dt = 1.0) {
            now += dt;
            painter.begin(1, 0, 0);
            desktop_ui.begin(painter, stage_, w, h, now, input);
            const ui::Rect hit = shell.desktop.draw(desktop_ui, w, h);
            desktop_ui.end();
            input.consumed();
            return hit;
        }
        // Renders one frame of the pinned mini-player overlay and returns its input rect.
        ui::Rect draw_mini_overlay(float w = 1280, float h = 720, ui::FrameInput input = {}, double dt = 1.0) {
            now += dt;
            painter.begin(1, 0, 0);
            ui.begin(painter, theme_, w, h, now, input);
            const ui::Rect hit = shell.draw_mini_overlay(ui, w, h);
            ui.end();
            input.consumed();
            return hit;
        }
        Config &config() {
            return config_;
        }
        const ui::Theme &theme() const {
            return theme_;
        }
        void apply_theme() {
            std::string errors;
            theme_ = ui::Theme::from(config_, errors, shell.theme_env);
            stage_ = theme_.stage(theme_.stage_accent);
            REQUIRE(errors.empty());
        }
        void flush_deferred() {
            g.loop.defer([this] {
                g.loop.quit();
            });
            g.loop.run();
        }
        bool wait_until(std::function_ref<bool()> done, std::chrono::milliseconds limit = std::chrono::milliseconds(3000)) {
            if (done()) {
                return true;
            }
            auto timeout = g.loop.after(limit, [this] {
                g.loop.quit();
            });
            on_redraw_ = [&] {
                if (done()) {
                    g.loop.quit();
                }
            };
            g.loop.run();
            on_redraw_ = {};
            g.loop.cancel(timeout);
            return done();
        }
        struct CopiedData {
            std::string bytes;
            uint32_t serial = 0;
        };
        bool fullscreen = false;
        bool reject_fullscreen = false;
        bool mini = false;
        bool mini_pinned = true;
        int close_calls = 0;
        int quit_calls = 0;
        std::vector<std::string> opened_urls;
        uint32_t input_serial = 42;
        std::optional<CopiedData> copied_data;
        std::vector<ui::Painter::Run> last_offscreen_runs;
        std::vector<std::tuple<std::string, std::string, std::string>> setting_changes;
        std::optional<text::FontSpec> previewed_fonts;

        // The first thing drawn last frame with this text, or this icon's name.
        const ui::Painter::Run *find(std::string_view text, bool icon = false) const {
            const auto runs = painter.runs();
            const auto at = std::ranges::find_if(runs, [&](const ui::Painter::Run &run) {
                return run.icon == icon && run.text == text;
            });
            return at == runs.end() ? nullptr : &*at;
        }

        // With LYREN_TRACE_DIR set, writes what the last frame drew to <dir>/<name>.txt, one primitive, text run or
        // icon to a line with its box: the layout to read when a picture of it cannot be looked at.
        void trace(std::string_view name) const {
            const char *dir = std::getenv("LYREN_TRACE_DIR");
            if (!dir) {
                return;
            }
            std::ofstream out(std::format("{}/{}.txt", dir, name));
            static constexpr std::array<std::string_view, 6> kinds{"rect", "shadow", "glyph", "image", "arc", "wave"};
            for (const gfx::Prim &prim : painter.prims()) {
                const auto kind = static_cast<gfx::Kind>(prim.info[0]);
                if (kind == gfx::Kind::glyph) {
                    continue;
                }
                const float x0 = std::max(prim.rect[0], prim.clip[0]), y0 = std::max(prim.rect[1], prim.clip[1]);
                const float x1 = std::min(prim.rect[0] + prim.rect[2], prim.clip[2]), y1 = std::min(prim.rect[1] + prim.rect[3], prim.clip[3]);
                if (x1 <= x0 || y1 <= y0) {
                    continue;
                }
                const auto &c = prim.color, &d = prim.color2;
                const float a = c[3] > 0 ? c[3] : 1, b = d[3] > 0 ? d[3] : 1;
                out << std::format("{} {:.1f} {:.1f} {:.1f} {:.1f} rgba({:.2f},{:.2f},{:.2f},{:.2f}) rgba2({:.2f},{:.2f},{:.2f},{:.2f}) r={:.1f} f={}\n",
                                   kinds[static_cast<size_t>(prim.info[0])], x0, y0, x1 - x0, y1 - y0, c[0] / a, c[1] / a, c[2] / a, c[3], d[0] / b, d[1] / b, d[2] / b, d[3],
                                   prim.radii[0], prim.info[2]);
            }
            for (const ui::Painter::Run &run : painter.runs()) {
                out << std::format("{} {:.1f} {:.1f} {:.1f} {:.1f} a={:.2f}{} \"{}\"\n", run.icon ? "icon" : "text", run.box.x, run.box.y, run.box.w, run.box.h, run.alpha,
                                   run.cut ? " CUT" : "", run.text);
            }
        }

        Graphics g;
        text::Fonts fonts;
        text::Shaper shaper{fonts};
        text::Atlas atlas{g.renderer, fonts};
        ui::Painter painter{atlas, shaper, fonts};
        Service service;
        double now = 1;

    private:
        static Config configure(const Options &options) {
            Config config;
            config.theme.motion = options.motion;
            config.theme.mode = options.dark ? ThemeMode::dark : ThemeMode::light;
            if (options.font_size > 0) {
                config.theme.font_size = options.font_size;
            }
            if (options.radius >= 0) {
                config.theme.radius = options.radius;
            }
            config.interface.language = options.language;
            return config;
        }
        ShellDeps deps(const Options &options) {
            service.signed_in = options.signed_in;
            return {.loop = g.loop,
                    .http = http_,
                    .player = player_,
                    .providers = {service, service, service, service, service},
                    .images = images_,
                    .store = &store_,
                    .config = config_,
                    .set_settings =
                        [this](std::span<const SettingChange> changes) {
                            for (const auto &c : changes) {
                                setting_changes.emplace_back(std::string(c.section), std::string(c.key), std::string(c.value));
                            }
                        },
                    .preview_fonts =
                        [this](std::optional<text::FontSpec> fonts) {
                            previewed_fonts = std::move(fonts);
                        },
                    .desktop_changed = [] {},
                    .open_config = [] {},
                    .open_url =
                        [this](std::string_view url) {
                            opened_urls.emplace_back(url);
                        },
                    .redraw =
                        [this] {
                            if (on_redraw_) {
                                on_redraw_();
                            }
                        },
                    .now =
                        [this] {
                            return now;
                        },
                    .silent = true,
                    .bus = bus_,
                    .raise = [](std::string_view) {},
                    .window = {.set_fullscreen =
                                   [this](bool on) {
                                       fullscreen = on && !reject_fullscreen;
                                       shell.stage.on_window_configure(fullscreen);
                                   },
                               .set_mini =
                                   [this](bool on) {
                                       mini = on;
                                   },
                               .set_mini_pinned =
                                   [this](bool on) {
                                       mini_pinned = on;
                                   },
                               .can_pin_mini = true,
                               .close =
                                   [this] {
                                       ++close_calls;
                                   },
                               .quit =
                                   [this] {
                                       ++quit_calls;
                                   },
                               .input_serial =
                                   [this] {
                                       return input_serial;
                                   },
                               .copy_png =
                                   [this](std::string bytes, uint32_t serial) {
                                       copied_data = CopiedData{std::move(bytes), serial};
                                       return true;
                                   },
                               .render_offscreen =
                                   [this](uint32_t w, uint32_t h, float scale, std::function_ref<void(ui::Painter &)> paint) {
                                       ui::Painter card(atlas, shaper, fonts);
                                       card.record(true);
                                       auto image = card.render_offscreen(g.renderer, w, h, scale, paint);
                                       last_offscreen_runs.assign(card.runs().begin(), card.runs().end());
                                       return image;
                                   }}};
        }
        static SavedState saved(const Options &options) {
            SavedState state;
            state.queue = options.queue;
            state.current = options.current;
            return state;
        }
        std::span<const ui::Painter::Run> draw(float w, float h, ui::FrameInput &input, double dt = 1.0) {
            now += dt;
            if (shell.mini() && w == 1180 && h == 760) {
                w = static_cast<float>(MiniPlayer::width);
                h = static_cast<float>(MiniPlayer::height);
            }
            painter.begin(1, 0, 0);
            ui.begin(painter, theme_, w, h, now, input);
            if (shell.mini()) {
                shell.draw_mini(ui, {0, 0, w, h});
            } else {
                ui::Rect area{0, 0, w, h};
                ui::Rect bar = ui::cut_top(area, titlebar);
                // As the app does: the title bar takes input first and is drawn over the page.
                painter.defer(true);
                ui::cut_left(bar, 8);
                shell.chrome.top_bar(ui, bar, w / 2);
                painter.defer(false);
                shell.draw(ui, area, stage_);
                painter.draw_deferred();
            }
            ui.end();
            input.consumed();
            return painter.runs();
        }

        LanguageGuard language_guard_;
        net::Http http_;
        audio::Player player_{g.loop, http_};
        Images images_;
        Store store_{":memory:"};
        Bus bus_{g.loop};
        Config config_;
        ui::Theme theme_, stage_;
        ui::FrameInput pointer_;
        std::move_only_function<void()> on_redraw_;

    public:
        Shell shell;
        ui::Ui ui;
        ui::Ui desktop_ui;
    };

} // namespace lyren::test
