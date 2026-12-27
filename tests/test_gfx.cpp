#include <doctest/doctest.h>
#include <png.h>
#include <fcntl.h>
#include <sys/epoll.h>
#include <unistd.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <fstream>
#include <latch>
#include <mutex>
#include <optional>

#include "app/images.hpp"
#include "app/view/shell.hpp"
#include "audio/player.hpp"
#include "sys/bus.hpp"
#include "sys/config.hpp"
#include "text/atlas.hpp"
#include "ui/ui.hpp"
#include "wl/clipboard.hpp"
#include "wl/display.hpp"
#include "wl/layer.hpp"
#include "wl/window.hpp"
#include "http_server.hpp"
#include "temp_dir.hpp"

using namespace lyren;

namespace {

    std::string_view cover_body() {
        static constexpr unsigned char data[]{
#embed "data/cover.webp"
        };
        return {reinterpret_cast<const char *>(data), sizeof(data)};
    }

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

} // namespace

TEST_CASE("previous and next keep their direction through unavailable songs and previews") {
    class RejectedTracks final : public Provider {
    public:
        StringMap<std::string> cookies;
        std::vector<std::string> requested;
        bool previews = false;
        StringMap<std::string> &session() override {
            return cookies;
        }
        void on_session_changed(std::move_only_function<void()>) override {}
        Task<Result<void>> initialize() override {
            co_return Result<void>{};
        }
        bool logged_in() const override {
            return false;
        }
        Task<Result<Account>> account() override {
            co_return std::unexpected("Not signed in");
        }
        Task<void> logout() override {
            co_return;
        }
        Task<Result<Batch>> search(std::string, SearchKind, int, int) override {
            co_return Batch{};
        }
        Task<Result<std::vector<Track>>> tracks(Card) override {
            co_return std::vector<Track>{};
        }
        Task<Result<std::vector<Card>>> recommended_playlists() override {
            co_return std::vector<Card>{};
        }
        Task<Result<std::vector<LyricLine>>> lyrics(Track) override {
            co_return std::vector<LyricLine>{};
        }
        Task<Result<Stream>> stream(Track track, Quality) override {
            requested.push_back(track.id);
            if (previews) {
                co_return Stream{.url = "https://example.invalid/preview.mp3", .trial = true};
            }
            co_return std::unexpected("Unavailable");
        }
    };
    struct Scenario {
        int current, direction;
        std::vector<std::string> expected;
    };
    const std::array scenarios{
        Scenario{2, -1, {"1", "0", "2"}},
        Scenario{0, -1, {"2", "1", "0"}},
        Scenario{0, 1, {"1", "2", "0"}},
    };
    for (bool previews : {false, true}) {
        for (const auto &scenario : scenarios) {
            CAPTURE(previews);
            CAPTURE(scenario.current);
            CAPTURE(scenario.direction);
            gfx::select_driver(GpuChoice::integrated);
            Graphics g;
            text::Fonts fonts;
            text::Shaper shaper(fonts);
            text::Atlas atlas(g.renderer, fonts);
            ui::Painter painter(atlas, shaper, fonts);
            net::Http http;
            audio::Player player(g.loop, http);
            Images images(
                g.loop, http, g.renderer, [](Images::Change) {},
                [] {
                    return 1.;
                });
            Bus bus(g.loop);
            RejectedTracks provider;
            provider.previews = previews;
            Config config;
            config.theme.motion = 0;
            SavedState saved;
            saved.current = scenario.current;
            saved.queue = {{.id = "0", .title = "Earlier"}, {.id = "1", .title = "Unavailable"}, {.id = "2", .title = "Current"}};
            Shell shell({.loop = g.loop,
                         .http = http,
                         .player = player,
                         .providers = {provider, provider, provider, provider, provider},
                         .images = images,
                         .config = config,
                         .set_settings = [](std::span<const SettingChange>) {},
                         .desktop_changed = [] {},
                         .open_config = [] {},
                         .redraw = [] {},
                         .now =
                             [] {
                                 return 1.;
                             },
                         .silent = true,
                         .bus = bus,
                         .raise = [](std::string_view) {}},
                        std::move(saved));
            std::string errors;
            const auto theme = ui::Theme::from(config, errors), stage = theme.stage(theme.accent);
            // Exercise the actual transport buttons, pressed where the player draws them; every result is rejected before
            // audio is opened.
            ui::Ui ui;
            ui::FrameInput idle;
            painter.record(true);
            painter.begin(1, 0, 0);
            ui.begin(painter, theme, 720, 480, 1, idle);
            shell.draw(ui, {0, 52, 720, 428}, stage);
            ui.end();
            const std::string_view icon = scenario.direction < 0 ? "skip-back-fill" : "skip-forward-fill";
            const auto button = std::ranges::find_if(painter.runs(), [&](const ui::Painter::Run &run) {
                return run.icon && run.text == icon;
            });
            REQUIRE(button != painter.runs().end());
            REQUIRE(provider.requested.empty());
            // The player names what is current, in full.
            static constexpr std::array<std::string_view, 3> titles{"Earlier", "Unavailable", "Current"};
            CHECK(std::ranges::any_of(painter.runs(), [&](const ui::Painter::Run &run) {
                return !run.icon && !run.cut && run.text == titles[static_cast<size_t>(scenario.current)];
            }));
            const float x = button->box.x + button->box.w / 2, y = button->box.y + button->box.h / 2;
            ui::FrameInput input{.x = x, .y = y, .inside = true};
            input.actions = {{.x = x, .y = y, .button = BTN_LEFT, .press = true}, {.x = x, .y = y, .button = BTN_LEFT, .press = false}};
            painter.begin(1, 0, 0);
            ui.begin(painter, theme, 720, 480, 1, input);
            shell.draw(ui, {0, 52, 720, 428}, stage);
            ui.end();
            CHECK(provider.requested == scenario.expected);
            CHECK(player.state() == audio::Player::State::idle);
        }
    }
}

TEST_CASE("pointer chords keep press modifiers after keys are released before a frame") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    text::Atlas atlas(g.renderer, fonts);
    ui::Painter painter(atlas, shaper, fonts);
    ui::Theme theme;
    for (uint32_t mods : {wl::mod_ctrl, wl::mod_shift, wl::mod_ctrl | wl::mod_shift}) {
        ui::Ui ui;
        ui::FrameInput input{.x = 20, .y = 20, .inside = true};
        input.actions.push_back({.x = 20, .y = 20, .button = BTN_LEFT, .press = true, .mods = mods});
        input.actions.push_back({.x = 20, .y = 20, .button = BTN_LEFT, .press = false});
        painter.begin(1, 0, 0);
        ui.begin(painter, theme, 100, 100, 1, input);
        auto press = ui.interact(ui.id("row"), {0, 0, 80, 40});
        CHECK(press.pressed);
        CHECK(press.clicked);
        CHECK(press.mods == mods);
        CHECK(input.mods == 0);
        ui.end();
    }
}

TEST_CASE("a font reload rewraps an editor with unchanged text and width") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    text::Fonts fonts;
    text::Atlas atlas(g.renderer, fonts);
    ui::Ui ui;
    const ui::Theme theme{.text = {1, 1, 1, 1}};
    ui::FrameInput input;
    std::string content(16, 'W');
    text::Shaper first(fonts);
    const float width = first.shape(content).width * theme.fs(ui::type::body) + 1;
    auto draw = [&](text::Shaper &shaper) {
        ui::Painter painter(atlas, shaper, fonts);
        painter.record(true);
        painter.begin(1, 0, 0);
        ui.begin(painter, theme, width, 200, 1, input);
        ui.text_area(ui.id("editor"), {0, 0, width, 200}, content, {}, false);
        ui.end();
        return painter.runs().size();
    };
    REQUIRE(draw(first) == 1);
    auto *font = fonts.face(fonts.face_for(U'W')).hb;
    int x, y;
    hb_font_get_scale(font, &x, &y);
    hb_font_set_scale(font, x * 2, y);
    text::Shaper replacement(fonts);
    ui.invalidate_text_layout();
    CHECK(draw(replacement) > 1);
}

TEST_CASE("scroll motion requests paced animation frames after consuming input") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    text::Atlas atlas(g.renderer, fonts);
    ui::Painter painter(atlas, shaper, fonts);
    ui::Theme theme;
    ui::Ui ui;
    ui::FrameInput input;
    input.inside = true;
    input.x = input.y = 50;
    auto frame = [&](double now) {
        painter.begin(1, 0, 0);
        ui.begin(painter, theme, 100, 100, now, input);
        float offset = ui.begin_scroll(ui.id("scroll"), {0, 0, 100, 100}, 2000);
        ui.end_scroll();
        ui.end();
        input.consumed();
        return offset;
    };

    SUBCASE("wheel") {
        input.scroll_y = 400;
        input.wheel = true;
        frame(1);
        frame(1.016);
        CHECK(ui.animating());
        CHECK_FALSE(ui.needs_redraw());
    }
    SUBCASE("touchpad coast") {
        input.scroll_y = 40;
        frame(1);
        input.scroll_stop = true;
        frame(1.016);
        frame(1.032);
        CHECK(ui.animating());
        CHECK_FALSE(ui.needs_redraw());
    }
    SUBCASE("wheel catches up after a long frame gap") {
        input.scroll_y = 400;
        input.wheel = true;
        frame(1);
        CHECK(frame(2) == doctest::Approx(400));
    }
    SUBCASE("layout anchoring preserves a wheel glide") {
        input.scroll_y = 400;
        input.wheel = true;
        frame(1);
        const float before = frame(1.016);
        ui.scroll_by(ui.id("scroll"), 300);
        CHECK(frame(1.032) > before + 300);
        CHECK(ui.animating());
        CHECK(frame(2) == doctest::Approx(700));
    }
    SUBCASE("coast distance is independent of frame rate") {
        std::optional<float> reference;
        for (int fps : {15, 60, 144}) {
            CAPTURE(fps);
            ui = ui::Ui{};
            input = ui::FrameInput{.x = 50, .y = 50, .inside = true, .scroll_y = 40};
            frame(1);
            input.scroll_stop = true;
            frame(1.016);
            int count = static_cast<int>(std::lround(0.4 * fps));
            float offset = 0;
            for (int i = 1; i <= count; ++i) {
                offset = frame(1.016 + 0.4 * i / count);
            }
            CHECK(offset > 40);
            if (reference) {
                CHECK(offset == doctest::Approx(*reference).epsilon(1e-5));
            } else {
                reference = offset;
            }
        }
    }
}

TEST_CASE("cover cache sweeps over-budget textures on a timer when the main window stops drawing") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    Images images(
        g.loop, http, g.renderer, [](Images::Change) {},
        [] {
            return 0.;
        });
    const gfx::Image image{512, 512, std::vector<uint8_t>(512 * 512 * 4, 255)};
    images.put("hidden-0", 512, image);
    images.end_frame();
    // Main window stops calling end_frame(); 39 more 1 MiB covers arrive (~40 MiB > 24 MiB budget).
    for (int i = 1; i < 40; ++i) {
        images.put("hidden-" + std::to_string(i), 512, image);
    }
    auto keep_active = g.loop.after(70ms, [&] {
        images.get("hidden-39", 512);
    });
    auto stop = g.loop.after(200ms, [&] {
        g.loop.quit();
    });
    g.loop.run();
    g.loop.cancel(keep_active);
    g.loop.cancel(stop);
    CHECK_FALSE(images.get("hidden-0", 512).ready);
    CHECK(images.get("hidden-39", 512).ready);
    int resident = 0;
    for (int i = 0; i < 40; ++i) {
        resident += images.get("hidden-" + std::to_string(i), 512).ready;
    }
    CHECK(resident <= 24);
}

TEST_CASE("cover preloads finish without being drawn and survive page switches") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    double now = 1.;
    int completed = 0, target = 4;
    Images images(
        g.loop, http, g.renderer,
        [&](Images::Change change) {
            if (!change.url.empty()) {
                CHECK_FALSE(change.visible);
                if (++completed == target) {
                    g.loop.quit();
                }
            }
        },
        [&] {
            return now;
        });
    std::atomic<int> requests{0}, retry_reqs{0}, gone_reqs{0};
    test::Server server([&](std::string_view req) {
        if (req.starts_with("GET /retry ")) {
            return ++retry_reqs == 1 ? std::string("HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n") : test::ok(cover_body());
        }
        if (req.starts_with("GET /gone ")) {
            ++gone_reqs;
            return std::string("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        }
        ++requests;
        g.loop.post([&] {
            for (int i = 0; i < 20; ++i) {
                images.end_frame();
            }
        });
        return test::ok(cover_body());
    });
    auto run_to = [&](int want) {
        target = want;
        auto timeout = g.loop.after(3s, [&] {
            g.loop.quit();
        });
        g.loop.run();
        g.loop.cancel(timeout);
        REQUIRE(completed == want);
    };
    // libcurl's scheme-less loopback URLs keep this HTTP fixture out of the CDN's HTTPS normalization.
    const std::string url = server.url().substr(7);
    for (int i = 0; i < 4; ++i) {
        images.prefetch(url + '/' + std::to_string(i), 64);
        images.prefetch(url + '/' + std::to_string(i), 64);
    }
    for (int i = 0; i < 20; ++i) {
        images.end_frame();
    }
    run_to(4);
    CHECK(requests == 4);
    for (int i = 0; i < 4; ++i) {
        const auto &image = images.get(url + '/' + std::to_string(i), 64);
        CHECK(image.ready);
        CHECK_FALSE(image.failed);
        CHECK(image.bytes == 16);
    }

    // Urgent preload retries transient 5xx failures once the backoff passes, without re-requesting permanent 404s.
    images.prefetch(url + "/retry", 64, false, true);
    images.prefetch(url + "/gone", 64, false, true);
    run_to(6);
    now = 40.;
    images.prefetch(url + "/retry", 64, false, true);
    images.prefetch(url + "/gone", 64, false, true);
    run_to(7);
    CHECK(retry_reqs == 2);
    CHECK(gone_reqs == 1);
    const auto &retried = images.get(url + "/retry", 64);
    CHECK(retried.ready);
    CHECK_FALSE(retried.failed);
    CHECK(retried.ready_at <= now - 1.0);
}

TEST_CASE("visible covers overtake preloads and promotion does not duplicate a download") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    std::mutex mutex;
    std::vector<std::string> requests;
    test::Server server([&](std::string_view request) {
        std::lock_guard lock(mutex);
        requests.emplace_back(request.substr(0, request.find('\r')));
        return test::ok(cover_body());
    });
    int completed = 0;
    Images images(
        g.loop, http, g.renderer,
        [&](Images::Change change) {
            CHECK(change.visible == change.url.ends_with("/visible"));
            if (++completed == 5) {
                g.loop.quit();
            }
        },
        [] {
            return 1.;
        });
    const std::string url = server.url().substr(7);
    for (int i = 0; i < 4; ++i) {
        images.prefetch(url + '/' + std::to_string(i), 64);
    }
    images.prefetch(url + "/visible", 64);
    images.get(url + "/visible", 64);
    images.get(url + "/visible", 64);
    auto timeout = g.loop.after(3s, [&] {
        g.loop.quit();
    });
    g.loop.run();
    g.loop.cancel(timeout);
    REQUIRE(completed == 5);
    std::lock_guard lock(mutex);
    REQUIRE(requests.size() == 5);
    const auto visible = [](std::string_view request) {
        return request.starts_with("GET /visible ");
    };
    CHECK(std::ranges::count_if(requests, visible) == 1);
    CHECK(std::ranges::any_of(std::span(requests).first(3), visible));
}

TEST_CASE("drawing a local cover during its preload keeps a single pixel reservation") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    test::TempDir dir;
    const std::string path = (dir.path / "cover.webp").string();
    std::ofstream(path, std::ios::binary) << cover_body();
    Images images(
        g.loop, http, g.renderer,
        [&](Images::Change) {
            g.loop.quit();
        },
        [] {
            return 1.;
        });
    images.prefetch(path, 512);
    const size_t reserved = images.bytes();
    // The pump has submitted the job, but the loop has yet to dispatch its completion.
    g.loop.defer([&] {
        images.get(path, 512);
        CHECK(images.bytes() == reserved);
    });
    auto timeout = g.loop.after(3s, [&] {
        g.loop.quit();
    });
    g.loop.run();
    g.loop.cancel(timeout);
    const auto &image = images.get(path, 512);
    REQUIRE(image.ready);
    CHECK(images.bytes() == image.bytes);
    images.erase(path);
    CHECK(images.bytes() == 0);
}

TEST_CASE("stationary cover preloads settle under cache pressure and visible requests still load") {
    uint32_t side = 512;
    int count = 40;
    SUBCASE("pixel budget") {}
    SUBCASE("entry budget") {
        side = 64;
        count = 640;
    }
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    png_image png{};
    png.version = PNG_IMAGE_VERSION;
    png.width = png.height = side;
    png.format = PNG_FORMAT_RGBA;
    std::vector<uint8_t> pixels(static_cast<size_t>(side) * side * 4, 255);
    png_alloc_size_t length = 0;
    REQUIRE(png_image_write_to_memory(&png, nullptr, &length, 0, pixels.data(), 0, nullptr));
    std::string body(length, '\0');
    REQUIRE(png_image_write_to_memory(&png, body.data(), &length, 0, pixels.data(), 0, nullptr));
    body.resize(length);
    std::atomic<int> requests{0};
    test::Server server([&](std::string_view) {
        ++requests;
        return test::ok(body);
    });
    std::vector<std::string> covers;
    for (int i = 0; i < count; ++i) {
        covers.push_back(server.url().substr(7) + '/' + std::to_string(i));
    }

    constexpr int visible = 12;
    int first = 0, completed = 0;
    bool scheduled = false, settled = false;
    Loop::TimerId idle = 0;
    std::function<void()> draw;
    Images images(
        g.loop, http, g.renderer,
        [&](Images::Change) {
            if (++completed > count) {
                g.loop.quit();
                return;
            }
            if (!scheduled) {
                scheduled = true;
                g.loop.defer([&] {
                    scheduled = false;
                    draw();
                });
            }
            g.loop.cancel(idle);
            idle = g.loop.after(100ms, [&] {
                for (int i = first; i < first + visible; ++i) {
                    if (!images.get(covers[i], side).ready) {
                        return;
                    }
                }
                settled = true;
                g.loop.quit();
            });
        },
        [] {
            return 0.;
        });
    draw = [&] {
        for (int i = first; i < first + visible; ++i) {
            images.get(covers[i], side);
        }
        for (int i = 0; i < count; ++i) {
            if (i < first || i >= first + visible) {
                images.prefetch(covers[i], side);
            }
        }
        images.end_frame();
    };
    auto settle = [&] {
        completed = 0;
        settled = false;
        const int before = requests.load();
        auto timeout = g.loop.after(3s, [&] {
            g.loop.quit();
        });
        draw();
        g.loop.run();
        g.loop.cancel(timeout);
        g.loop.cancel(idle);
        REQUIRE(settled);
        CHECK(requests.load() - before <= count);
        for (int i = first; i < first + visible; ++i) {
            CHECK(images.get(covers[i], side).ready);
        }
    };
    settle();
    CHECK(requests.load() > visible);
    CHECK(requests.load() < count);
    first = count - visible;
    settle();
}

TEST_CASE("cached covers fill other sizes while sharp and blurred versions remain separate") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    Images images(
        g.loop, http, g.renderer, [](Images::Change) {},
        [] {
            return 0.;
        });
    gfx::Image image{128, 128, std::vector<uint8_t>(128 * 128 * 4, 255)};
    images.put("cover", 128, image);
    const auto texture = images.get("cover", 128).tex;
    CHECK(images.get("cover", 64).tex == texture);
    CHECK(images.get("cover", 256).tex == texture);
    CHECK_FALSE(images.get("cover", 128, true).ready);
    images.erase("cover");
    CHECK_FALSE(images.get("cover", 128).ready);
}

TEST_CASE("a plucked progress string stays continuous when both displacements reinforce") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    text::Atlas atlas(g.renderer, fonts);
    ui::Painter painter(atlas, shaper, fonts);
    bool configured = false;
    wl::Window window(g.display,
                      {.configure =
                           [&](std::optional<bool>) {
                               configured = true;
                               g.loop.quit();
                           },
                       .pointer = [](const wl::PointerEvent &) {},
                       .key = [](const wl::KeyEvent &) {},
                       .focus = [](bool) {},
                       .text_input = [](const wl::TextInputEvent &) {}},
                      720, 480);
    auto timeout = g.loop.after(2s, [&] {
        g.loop.quit();
    });
    g.loop.run();
    g.loop.cancel(timeout);
    REQUIRE(configured);
    auto *target = g.renderer.create_target(g.display.display, window.surface());
    g.renderer.resize(*target, window.buffer_width(), window.buffer_height());
    for (float scale : {1.f, 1.5f}) {
        for (float direction : {-1.f, 1.f}) {
            CAPTURE(scale);
            CAPTURE(direction);
            painter.begin(scale, 0, 0);
            painter.wave({20, 100, 440, 2}, 420, 8, 40, direction * 1.5707963f, {1, 1, 1, 1}, {1, 1, 1, 1}, {201, direction * 12, 32});
            bool captured = false;
            g.renderer.capture_next(*target, [&](const uint8_t *pixels, uint32_t width, uint32_t) {
                int gaps = 0;
                for (int x = static_cast<int>(22 * scale); x < static_cast<int>(458 * scale); ++x) {
                    bool stroke = false;
                    for (int y = static_cast<int>(70 * scale); y < static_cast<int>(132 * scale); ++y) {
                        stroke |= pixels[(static_cast<size_t>(y) * width + static_cast<size_t>(x)) * 4 + 2] > 180;
                    }
                    gaps += !stroke;
                }
                CHECK(gaps == 0);
                captured = true;
            });
            g.renderer.draw(*target, painter.prims(), {}, [&] {
                window.prepare_present();
            });
            CHECK(captured);
        }
    }
    g.renderer.destroy_target(target);
}

TEST_CASE("wave sub-spans follow the plucked curve exactly and stay bounded when narrow") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    text::Atlas atlas(g.renderer, fonts);
    ui::Painter painter(atlas, shaper, fonts);

    const ui::Rect rail{20.f, 58.5f, 440.f, 3.f};
    const ui::Pluck pluck{160.f, 12.f, 34.f};

    auto column_centroid = [](const gfx::Readback &img, int x, int y0, int y1) -> std::pair<double, double> {
        double sum_a = 0.0, sum_ay = 0.0;
        for (int y = y0; y < y1; ++y) {
            const double a = img.pixels()[(static_cast<size_t>(y) * img.w + static_cast<size_t>(x)) * 4 + 3] / 255.0;
            sum_a += a;
            sum_ay += a * y;
        }
        return {sum_a, sum_a > 0.0 ? sum_ay / sum_a : 0.0};
    };

    painter.begin(1.f, 0.f, 0.f);
    painter.wave(rail, 140.f, 0.f, 42.f, 0.f, {1, 1, 1, 1}, {1, 1, 1, 1}, pluck);
    const auto full = g.renderer.render_offscreen(480, 120, painter.prims(), {0, 0, 0, 0});
    REQUIRE(full.data);

    // Sub-span covering the plucked region right of the playhead must coincide vertically with the full string.
    painter.begin(1.f, 0.f, 0.f);
    painter.wave(rail, 0.f, 0.f, 42.f, 0.f, {1, 1, 1, 1}, {1, 1, 1, 1}, pluck, 140.f, 280.f);
    const auto sub = g.renderer.render_offscreen(480, 120, painter.prims(), {0, 0, 0, 0});
    REQUIRE(sub.data);

    double max_lift = 0.0;
    for (int x = 165; x <= 295; ++x) {
        const auto [fa, fy] = column_centroid(full, x, 20, 100);
        const auto [sa, sy] = column_centroid(sub, x, 20, 100);
        CHECK(fa > 1.5);
        CHECK(sa > 1.5);
        CHECK(std::abs(fy - sy) < 0.25);
        max_lift = std::max(max_lift, std::abs(60.0 - sy));
    }
    CHECK(max_lift > 6.0);
    // Pixels outside [rail.x + 140, rail.x + 280] stay empty.
    CHECK(column_centroid(sub, 158, 20, 100).first == 0.0);
    CHECK(column_centroid(sub, 302, 20, 100).first == 0.0);

    // A sub-span narrower than stroke thickness must shrink cleanly without overflowing its endpoints.
    painter.begin(1.f, 0.f, 0.f);
    painter.wave(rail, 0.f, 0.f, 42.f, 0.f, {1, 1, 1, 1}, {1, 1, 1, 1}, pluck, 200.f, 201.f);
    const auto narrow = g.renderer.render_offscreen(480, 120, painter.prims(), {0, 0, 0, 0});
    REQUIRE(narrow.data);
    CHECK(column_centroid(narrow, 218, 20, 100).first == 0.0);
    CHECK(column_centroid(narrow, 220, 20, 100).first > 0.5);
    CHECK(column_centroid(narrow, 223, 20, 100).first == 0.0);
}

TEST_CASE("emoji are drawn in colour from their own sheet") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    const text::Shaped &shaped = shaper.shape("a😀");
    REQUIRE(shaped.glyphs.size() == 2);
    CHECK_FALSE(fonts.face(shaped.glyphs[0].face).color);
    if (!fonts.face(shaped.glyphs[1].face).color) {
        MESSAGE("no colour emoji font installed");
        return;
    }
    text::Atlas atlas(g.renderer, fonts);
    ui::Painter painter(atlas, shaper, fonts);
    painter.begin(1, 0, 0);
    painter.text(10, 50, "😀", {.size = 32, .color = {1, 1, 1, 1}});
    REQUIRE(painter.prims().size() == 1);
    const gfx::Prim emoji = painter.prims()[0];
    CHECK(emoji.info[0] == static_cast<uint32_t>(gfx::Kind::image));
    CHECK(emoji.info[1] == atlas.color_texture());
    CHECK(emoji.rect[2] == doctest::Approx(emoji.rect[3]).epsilon(0.2));
    CHECK(emoji.rect[3] >= 28);
    CHECK(emoji.rect[3] <= 44);

    bool configured = false;
    wl::Window window(g.display,
                      {.configure =
                           [&](std::optional<bool>) {
                               configured = true;
                               g.loop.quit();
                           },
                       .pointer = [](const wl::PointerEvent &) {},
                       .key = [](const wl::KeyEvent &) {},
                       .focus = [](bool) {},
                       .text_input = [](const wl::TextInputEvent &) {}},
                      720, 480);
    auto timeout = g.loop.after(2s, [&] {
        g.loop.quit();
    });
    g.loop.run();
    g.loop.cancel(timeout);
    REQUIRE(configured);
    auto *target = g.renderer.create_target(g.display.display, window.surface());
    g.renderer.resize(*target, window.buffer_width(), window.buffer_height());
    gfx::Prim drawn = emoji;
    drawn.clip = {0, 0, static_cast<float>(window.buffer_width()), static_cast<float>(window.buffer_height())};
    bool captured = false;
    g.renderer.capture_next(*target, [&](const uint8_t *bgra, uint32_t width, uint32_t) {
        // The face is yellow: plenty of red and green, little blue.
        const auto x = static_cast<uint32_t>(drawn.rect[0] + drawn.rect[2] / 2), y = static_cast<uint32_t>(drawn.rect[1] + drawn.rect[3] * 0.3f);
        const uint8_t *pixel = bgra + (y * width + x) * 4;
        CHECK(pixel[2] > 180);
        CHECK(pixel[1] > 120);
        CHECK(pixel[0] + 60 < pixel[2]);
        captured = true;
    });
    g.renderer.draw(*target, {&drawn, 1}, {}, [&] {
        window.prepare_present();
    });
    CHECK(captured);
    g.renderer.destroy_target(target);
}

TEST_CASE("Vulkan staging allocates from empty, compacts evicted textures while hidden, and reclaims when empty") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;

    std::vector<uint8_t> red(128 * 128 * 4, 0), green(128 * 128 * 4, 0);
    for (size_t i = 0; i < 128 * 128; ++i) {
        red[i * 4 + 0] = 255;
        red[i * 4 + 3] = 255;
        green[i * 4 + 1] = 255;
        green[i * 4 + 3] = 255;
    }

    auto make_tex = [&](const std::vector<uint8_t> &px) {
        const auto id = g.renderer.create_texture(128, 128, VK_FORMAT_R8G8B8A8_UNORM, false);
        g.renderer.upload(id, 0, 0, 128, 128, px.data(), 128 * 4);
        return id;
    };

    // 1. Initial upload from empty staging_, then destroy all staged textures before draw() (reclaims staging_).
    const auto t0 = make_tex(red);
    g.renderer.destroy_texture(t0);

    // 2. Upload many textures while hidden (no draw()), evict all but the last to trigger compaction, then upload one more.
    std::vector<gfx::TextureId> temp;
    for (int i = 0; i < 20; ++i) {
        temp.push_back(make_tex(red));
    }
    const auto kept = make_tex(green);
    for (auto id : temp) {
        g.renderer.destroy_texture(id);
    }
    const auto after_compact = make_tex(red);

    bool configured = false;
    wl::Window window(g.display,
                      {.configure =
                           [&](std::optional<bool>) {
                               configured = true;
                               g.loop.quit();
                           },
                       .pointer = [](const wl::PointerEvent &) {},
                       .key = [](const wl::KeyEvent &) {},
                       .focus = [](bool) {},
                       .text_input = [](const wl::TextInputEvent &) {}},
                      320, 240);
    auto timeout = g.loop.after(2s, [&] {
        g.loop.quit();
    });
    g.loop.run();
    g.loop.cancel(timeout);
    REQUIRE(configured);

    auto *target = g.renderer.create_target(g.display.display, window.surface());
    g.renderer.resize(*target, window.buffer_width(), window.buffer_height());
    gfx::Prim prim{
        .rect = {0, 0, 64, 64},
        .clip = {0, 0, 320, 240},
        .uv = {0, 0, 1, 1},
        .info = {static_cast<uint32_t>(gfx::Kind::image), kept, 0, 0},
        .color = {1, 1, 1, 1},
    };
    bool captured = false;
    g.renderer.capture_next(*target, [&](const uint8_t *bgra, uint32_t width, uint32_t) {
        const uint8_t *px = bgra + (16 * width + 16) * 4;
        CHECK(px[1] > 240); // green channel preserved across compaction
        CHECK(px[2] < 15);
        captured = true;
    });
    g.renderer.draw(*target, {&prim, 1}, {}, [&] {
        window.prepare_present();
    });
    CHECK(captured);

    g.renderer.destroy_texture(kept);
    g.renderer.destroy_texture(after_compact);
    g.renderer.destroy_target(target);
}

TEST_CASE("HiDPI cover cache expands VRAM budget and prefetches scale-matched tiers") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    Images images(
        g.loop, http, g.renderer, [](Images::Change) {},
        [] {
            return 0.;
        });
    images.set_scale(2.f);
    const gfx::Image image{512, 512, std::vector<uint8_t>(512 * 512 * 4, 255)};
    // 40 x 1 MiB covers fit comfortably inside the 64 MiB HiDPI budget without evicting the first cover.
    for (int i = 0; i < 40; ++i) {
        images.put("hidpi-" + std::to_string(i), 512, image);
        images.end_frame();
    }
    CHECK(images.get("hidpi-0", 512).ready);
    CHECK(images.get("hidpi-39", 512).ready);
}

TEST_CASE("cover prefetch reuses a ready larger tier without starting another download") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    Images images(
        g.loop, http, g.renderer, [](Images::Change) {},
        [] {
            return 0.;
        });
    std::atomic<int> hits = 0;
    test::Server server([&](std::string_view request) {
        if (request.starts_with("GET /cover")) {
            ++hits;
            return test::ok(cover_body());
        }
        return test::ok("pong");
    });
    const std::string url = server.url().substr(7) + "/cover";
    const gfx::Image image{512, 512, std::vector<uint8_t>(512 * 512 * 4, 255)};
    images.put(url, 512, image);
    images.prefetch(url, 128);
    images.prefetch(url, 256);
    images.prefetch(url, 512);
    auto wait_ping = [&] {
        bool ping = false;
        auto timeout = g.loop.after(2s, [&] {
            g.loop.quit();
        });
        g.loop.after(40ms, [&] {
            http.request({.url = server.url() + "/ping"}, [&](net::Response response) {
                g.loop.post([&, response = std::move(response)] {
                    ping = response.body == "pong";
                    g.loop.quit();
                });
            });
        });
        g.loop.run();
        g.loop.cancel(timeout);
        REQUIRE(ping);
    };
    wait_ping();
    CHECK(hits.load() == 0);
    // Blurred backdrops are a separate variant and still prefetch normally.
    images.prefetch(url, 128, true);
    wait_ping();
    CHECK(hits.load() == 1);
}

TEST_CASE("clearing image cache mid-frame defers Vulkan texture destruction until after present") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    bool redrawn = false;
    Images images(
        g.loop, http, g.renderer,
        [&](Images::Change) {
            redrawn = true;
        },
        [] {
            return 1.;
        });

    bool configured = false;
    wl::Window window(g.display,
                      wl::Window::Callbacks{
                          .configure =
                              [&](std::optional<bool>) {
                                  configured = true;
                                  g.loop.quit();
                              },
                      },
                      320, 240);
    auto timeout = g.loop.after(2s, [&] {
        g.loop.quit();
    });
    g.loop.run();
    g.loop.cancel(timeout);
    REQUIRE(configured);

    std::vector<uint8_t> green(64 * 64 * 4);
    for (size_t i = 0; i < green.size(); i += 4) {
        green[i] = 0, green[i + 1] = 255, green[i + 2] = 0, green[i + 3] = 255;
    }
    images.put("mid-frame-art", 64, {64, 64, std::move(green)});
    const auto &entry = images.get("mid-frame-art", 64);
    REQUIRE(entry.ready);
    REQUIRE(images.bytes() == 64 * 64 * 4);

    // Emit a primitive using the cached texture, then clear the cache mid-frame before Renderer::draw().
    auto *target = g.renderer.create_target(g.display.display, window.surface());
    g.renderer.resize(*target, window.buffer_width(), window.buffer_height());
    gfx::Prim prim{
        .rect = {0, 0, 64, 64},
        .clip = {0, 0, 320, 240},
        .uv = {0, 0, 1, 1},
        .info = {static_cast<uint32_t>(gfx::Kind::image), entry.tex, 0, 0},
        .color = {1, 1, 1, 1},
    };
    images.clear();

    bool captured = false;
    g.renderer.capture_next(*target, [&](const uint8_t *bgra, uint32_t width, uint32_t) {
        const uint8_t *px = bgra + (16 * width + 16) * 4;
        CHECK(px[1] > 240);
        CHECK(px[2] < 15);
        captured = true;
    });
    g.renderer.draw(*target, {&prim, 1}, {}, [&] {
        window.prepare_present();
    });
    CHECK(captured);

    // Running deferred loop callbacks completes the cache clear safely after submission.
    g.loop.defer([&] {
        g.loop.quit();
    });
    g.loop.run();
    CHECK(redrawn);
    CHECK(images.bytes() == 0);
    g.renderer.destroy_target(target);
}

TEST_CASE("cover eviction releases occupied download slots before old responses arrive") {
    bool trim = false;
    SUBCASE("clear during a frame") {}
    SUBCASE("trim while hidden") {
        trim = true;
    }
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    test::Server ready([](std::string_view) {
        return test::ok(cover_body());
    });
    const std::string fresh = ready.url().substr(7) + "/fresh";
    bool loaded = false;
    Images images(
        g.loop, http, g.renderer,
        [&](Images::Change change) {
            if (change.url.empty()) {
                images.get(fresh, 64);
            } else if (change.url == fresh) {
                loaded = images.get(fresh, 64).ready;
                g.loop.quit();
            }
        },
        [] {
            return 1.;
        });

    std::latch release{1};
    std::atomic<bool> started = false;
    test::Server stalled([&](std::string_view) {
        if (!started.exchange(true)) {
            g.loop.post([&] {
                if (trim) {
                    images.trim_to(1);
                    CHECK(images.bytes() == 0);
                    images.get(fresh, 64);
                } else {
                    images.clear();
                }
            });
            release.wait();
        }
        return test::ok(cover_body());
    });
    for (int i = 0; i < 16; ++i) {
        images.get(std::format("{}/{}", stalled.url().substr(7), i), 64);
    }
    const auto timeout = g.loop.after(3s, [&] {
        g.loop.quit();
    });
    g.loop.run();
    release.count_down();
    g.loop.cancel(timeout);
    CHECK(loaded);
    CHECK(images.bytes() == images.get(fresh, 64).bytes);
}

TEST_CASE("image loader falls back to original http on TLS upgrade failure but never downgrades explicit https") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    double clock = 1.0;
    std::atomic<int> tls_probes = 0;
    std::atomic<int> http_hits = 0;
    test::Server server([&](std::string_view request) {
        if (!request.empty() && static_cast<unsigned char>(request[0]) == 0x16) {
            ++tls_probes;
            return std::string("HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n");
        }
        if (request.starts_with("GET /cover")) {
            ++http_hits;
            return test::ok(cover_body());
        }
        return test::ok("pong");
    });

    std::string wait_url;
    Images images(
        g.loop, http, g.renderer,
        [&](Images::Change) {
            if (!wait_url.empty()) {
                const auto &e = images.get(wait_url, 128);
                if (e.ready || e.failed) {
                    g.loop.quit();
                }
            }
        },
        [&] {
            return clock;
        });

    auto wait_for = [&](const std::string &url) {
        wait_url = url;
        (void)images.get(url, 128);
        auto timeout = g.loop.after(3s, [&] {
            g.loop.quit();
        });
        g.loop.run();
        g.loop.cancel(timeout);
        wait_url.clear();
        return images.get(url, 128);
    };

    // 1. Originally http:// URL fails its opportunistic HTTPS upgrade, falls back to http://, and loads cleanly.
    const auto first = wait_for(server.url() + "/cover1");
    CHECK(first.ready);
    CHECK(tls_probes.load() == 1);
    CHECK(http_hits.load() == 1);

    // 2. Subsequent http:// URL on the same host skips HTTPS completely using the cached http-only host set.
    const auto second = wait_for(server.url() + "/cover2");
    CHECK(second.ready);
    CHECK(tls_probes.load() == 1);
    CHECK(http_hits.load() == 2);

    // 3. An originally https:// URL on the same host never downgrades to plain http://.
    const std::string strict_https = "https://" + server.url().substr(7) + "/cover3";
    const auto strict = wait_for(strict_https);
    CHECK_FALSE(strict.ready);
    CHECK(strict.failed);
    CHECK(http_hits.load() == 2);
}

TEST_CASE("a clipboard transfer completes after the selection is replaced under pipe backpressure") {
    Loop loop;
    wl::Display display(loop);
    std::array<int, 2> pipe;
    REQUIRE(pipe2(pipe.data(), O_NONBLOCK | O_CLOEXEC) == 0);
    const auto capacity = fcntl(pipe[1], F_GETPIPE_SZ);
    REQUIRE(capacity > 0);
    const std::string bytes = std::string(capacity, 'a') + std::string(capacity, 'b') + std::string(capacity, 'c');
    REQUIRE(display.clipboard->set_png(bytes, 1));
    display.clipboard->send(pipe[1]);
    display.clipboard->set_text("next selection", 1);

    std::string received;
    loop.watch(pipe[0], EPOLLIN, [&](uint32_t) {
        std::array<char, 4096> chunk;
        const auto n = read(pipe[0], chunk.data(), chunk.size());
        if (n > 0) {
            received.append(chunk.data(), n);
        } else if (n == 0) {
            loop.quit();
        }
    });
    auto timeout = loop.after(2s, [&] {
        loop.quit();
    });
    loop.run();
    loop.cancel(timeout);
    loop.unwatch(pipe[0]);
    close(pipe[0]);
    CHECK(received == bytes);
}

TEST_CASE("offscreen readback consumes staged uploads and preserves transparent pixels") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    text::Atlas atlas(g.renderer, fonts);
    ui::Painter painter(atlas, shaper, fonts);
    const auto tex = g.renderer.create_texture(1, 1, VK_FORMAT_R8G8B8A8_UNORM, false);
    for (const std::array<uint8_t, 4> color : {std::array<uint8_t, 4>{220, 40, 50, 255}, {30, 210, 60, 255}}) {
        g.renderer.upload(tex, 0, 0, 1, 1, color.data(), 4);
        const auto image = painter.render_offscreen(g.renderer, 128, 40, 2.f, [&](ui::Painter &p) {
            p.image({0, 0, 1, 1}, tex, 0);
            p.text(8, 15, "Lyren", {.size = 12, .color = {1, 1, 1, 1}});
        });
        REQUIRE(image.pixels().size() == 128 * 40 * 4);
        CHECK(std::ranges::equal(image.pixels().first<4>(), color));
        CHECK(image.pixels().back() == 0);
        // Below the two-pixel tile only glyphs contribute to the transparent image.
        CHECK(std::ranges::max(image.pixels().subspan(2 * 128 * 4)) > 200);
    }
    g.renderer.destroy_texture(tex);
}

TEST_CASE("wayland window toggles xdg_toplevel fullscreen state and drops CSD shadow margin") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    wl::Window window(g.display,
                      {.configure =
                           [&](std::optional<bool>) {
                               g.loop.quit();
                           },
                       .pointer = [](const wl::PointerEvent &) {},
                       .key = [](const wl::KeyEvent &) {},
                       .focus = [](bool) {},
                       .text_input = [](const wl::TextInputEvent &) {}},
                      720, 480);
    window.set_shadow(28, 8);
    auto *target = g.renderer.create_target(g.display.display, window.surface());
    auto present_once = [&] {
        g.renderer.resize(*target, window.buffer_width(), window.buffer_height());
        g.renderer.draw(*target, {}, {0.05f, 0.05f, 0.06f, 1.f}, [&] {
            window.prepare_present();
        });
    };
    auto toggle = [&](bool fullscreen) {
        window.set_fullscreen(fullscreen);
        bool expired = false;
        auto timeout = g.loop.after(2s, [&] {
            expired = true;
            g.loop.quit();
        });
        while (!expired && window.fullscreen() != fullscreen) {
            g.loop.run();
            present_once();
        }
        g.loop.cancel(timeout);
    };

    const int before_w = window.width(), before_h = window.height();
    present_once();
    CHECK_FALSE(window.fullscreen());
    CHECK(window.normal_size() == std::pair{before_w, before_h});
    if (window.client_side()) {
        CHECK(window.margin() == 28);
    }

    toggle(true);
    CHECK(window.fullscreen());
    CHECK(window.margin() == 0);
    CHECK(window.normal_size() == std::pair{before_w, before_h});

    toggle(false);
    CHECK_FALSE(window.fullscreen());
    CHECK(window.width() == before_w);
    CHECK(window.height() == before_h);
    if (window.client_side()) {
        CHECK(window.margin() == 28);
    }
    g.renderer.destroy_target(target);
}

TEST_CASE("overlay layer surface for tray popup maps and presents under kwin_wayland") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    REQUIRE(g.display.layer_shell != nullptr);

    wl::LayerSurface layer(
        g.display, {.configure = [] {}, .closed = [] {}, .frame = [] {}, .pointer = [](const wl::PointerEvent &) {}, .key = [](const wl::KeyEvent &) {}, .focus = [](bool) {}},
        {.layer = wl::Layer::overlay, .name = "lyren-tray-menu", .cover_panels = true, .keyboard = wl::LayerKeyboard::exclusive});
    CHECK(layer.width() > 0);
    CHECK(layer.height() > 0);

    gfx::Target *target = g.renderer.create_target(g.display.display, layer.surface());
    REQUIRE(target != nullptr);
    g.renderer.resize(*target, layer.buffer_width(), layer.buffer_height());
    layer.set_input(0, 0, layer.width(), layer.height());
    g.renderer.draw(*target, {}, {}, [&] {
        layer.prepare_present();
    });
    wl_display_roundtrip(g.display.display);
    g.renderer.destroy_target(target);
}

TEST_CASE("optical pipeline preserves circular SDF isotropy, dithers gradients without flat noise, balances glyph stems, and mixes OKLab cleanly") {
    for (const auto &scheme : ui::builtin_schemes()) {
        if (!scheme.dark) {
            CAPTURE(scheme.id);
            CHECK(scheme.bg.luminance() < scheme.surface.luminance());
            CHECK(scheme.surface.luminance() < scheme.elevated.luminance());
        }
    }

    const ui::Color red{0.88f, 0.22f, 0.24f, 1.f}, teal{0.12f, 0.72f, 0.70f, 1.f};
    CHECK(red.mix_oklab(teal, 0.5f).luminance() > red.mix(teal, 0.5f).luminance() + 0.05f);
    std::string errors;
    Config cfg;
    const auto dark_theme = ui::Theme::from(cfg, errors, {.system_dark = true});
    const auto stage_mid = dark_theme.mix(dark_theme.stage(teal), 0.5f);
    CHECK(stage_mid.surface.r * stage_mid.surface.a < 0.15f);

    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    text::Atlas atlas(g.renderer, fonts);
    ui::Painter painter(atlas, shaper, fonts);

    // 1. rad == min_half stays an exact Euclidean circle, while rad < min_half eases curvature ahead of the circular tangent point.
    const auto shapes = painter.render_offscreen(g.renderer, 200, 100, 1.f, [](ui::Painter &p) {
        p.rect({0, 0, 100, 100}, {1, 1, 1, 1}, 50.f);
        p.rect({100, 0, 100, 100}, {1, 1, 1, 1}, 20.f);
    });
    REQUIRE(shapes.pixels().size() == 200 * 100 * 4);
    auto alpha_at = [&](const gfx::Readback &img, uint32_t x, uint32_t y) {
        return img.pixels()[(static_cast<size_t>(y) * img.w + x) * 4 + 3];
    };
    CHECK(alpha_at(shapes, 83, 16) == 255);
    CHECK(alpha_at(shapes, 87, 12) == 0);
    CHECK(alpha_at(shapes, 150, 0) == 255);
    CHECK(alpha_at(shapes, 179, 0) < 235);
    CHECK(alpha_at(shapes, 179, 0) > 150);
    CHECK(alpha_at(shapes, 192, 7) == 255);
    CHECK(alpha_at(shapes, 196, 3) == 0);

    // 2. 1-LSB gradient and shadow dither smoothly with valid premultiplied alpha, while flat rects remain noise-free.
    const auto bands = painter.render_offscreen(g.renderer, 64, 104, 1.f, [](ui::Painter &p) {
        p.gradient({0, 0, 64, 32}, {10.f / 255.f, 10.f / 255.f, 10.f / 255.f, 1.f}, {11.f / 255.f, 11.f / 255.f, 11.f / 255.f, 1.f});
        p.rect({0, 32, 64, 32}, {10.5f / 255.f, 10.5f / 255.f, 10.5f / 255.f, 1.f});
        p.shadow({16, 72, 32, 16}, 6.f, 12.f, {0.f, 0.f, 0.f, 0.35f});
    });
    REQUIRE(bands.pixels().size() == 64 * 104 * 4);
    uint8_t grad_min = 255, grad_max = 0, flat_min = 255, flat_max = 0;
    for (uint32_t x = 0; x < 64; ++x) {
        const uint8_t gv = bands.pixels()[(16u * 64 + x) * 4];
        const uint8_t fv = bands.pixels()[(48u * 64 + x) * 4];
        grad_min = std::min(grad_min, gv), grad_max = std::max(grad_max, gv);
        flat_min = std::min(flat_min, fv), flat_max = std::max(flat_max, fv);
    }
    CHECK(grad_min == 10);
    CHECK(grad_max == 11);
    CHECK(flat_min == flat_max);
    for (size_t i = 0; i < bands.pixels().size(); i += 4) {
        CHECK(bands.pixels()[i] <= bands.pixels()[i + 3]);
        CHECK(bands.pixels()[i + 1] <= bands.pixels()[i + 3]);
        CHECK(bands.pixels()[i + 2] <= bands.pixels()[i + 3]);
        if (i >= 64u * 64u * 4u) {
            CHECK(bands.pixels()[i] == 0);
        }
    }

    // 3. White-on-dark glyphs trim mid-tone AA halation relative to dark-on-light without washing out 1px icon strokes.
    const auto glyphs = painter.render_offscreen(g.renderer, 96, 64, 1.f, [](ui::Painter &p) {
        p.icon("plus", {4, 8, 16, 16}, {1, 1, 1, 1});
        p.text(26, 22, "Lyren", {.size = 15, .color = {1, 1, 1, 1}});
        p.icon("plus", {4, 40, 16, 16}, {0.08f, 0.08f, 0.10f, 1});
        p.text(26, 54, "Lyren", {.size = 15, .color = {0.08f, 0.08f, 0.10f, 1}});
    });
    REQUIRE(glyphs.pixels().size() == 96 * 64 * 4);
    uint64_t light_fringe = 0, dark_fringe = 0;
    uint8_t light_icon_peak = 0;
    for (uint32_t y = 0; y < 32; ++y) {
        for (uint32_t x = 0; x < 96; ++x) {
            const uint8_t la = alpha_at(glyphs, x, y), da = alpha_at(glyphs, x, y + 32);
            if (la > 0 && la < 255) {
                light_fringe += la;
            }
            if (da > 0 && da < 255) {
                dark_fringe += da;
            }
            if (x < 24) {
                light_icon_peak = std::max(light_icon_peak, la);
            }
        }
    }
    CHECK(light_fringe < dark_fringe);
    CHECK(light_icon_peak > 200);

    // 4. An outline is drawn around a glyph and never under it, so translucent text over it keeps its own colour.
    const auto edges = painter.render_offscreen(g.renderer, 128, 64, 1.f, [](ui::Painter &p) {
        p.text(16, 50, "I", {.size = 48, .color = {1, 1, 1, 1}});
        p.text(80, 50, "I", {.size = 48, .color = {0, 0, 0, 1}, .outline = 2});
    });
    REQUIRE(edges.pixels().size() == 128 * 64 * 4);
    int inside = 0, under = 0, around = 0;
    for (uint32_t y = 0; y < 64; ++y) {
        for (uint32_t x = 0; x < 64; ++x) {
            const uint8_t glyph = alpha_at(edges, x, y), outline = alpha_at(edges, x + 64, y);
            inside += glyph == 255;
            under += glyph == 255 && outline > 0;
            around += glyph == 0 && outline > 100;
        }
    }
    CHECK(inside > 40);
    CHECK(under == 0);
    CHECK(around > 40);
}

TEST_CASE("cover disk cache serves evicted and restarted covers, recovers from corruption, and clears on demand") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    test::TempDir cache;
    std::atomic<int> hits{0};
    test::Server server([&](std::string_view request) {
        if (request.starts_with("GET /cover")) {
            ++hits;
            return test::ok(cover_body());
        }
        return test::ok("pong");
    });
    const std::string url = server.url().substr(7) + "/cover";
    auto wait_ready = [&](Images &images, std::string_view key, uint32_t px, bool blurred = false) {
        auto timeout = g.loop.after(3s, [&] {
            g.loop.quit();
        });
        const auto &e = images.get(key, px, blurred);
        if (!e.ready) {
            g.loop.run();
        }
        g.loop.cancel(timeout);
        REQUIRE(images.get(key, px, blurred).ready);
    };
    {
        Images images(
            g.loop, http, g.renderer,
            [&](Images::Change) {
                if (images.get(url, 128).ready) {
                    g.loop.quit();
                }
            },
            [] {
                return 1.;
            },
            cache.path);
        wait_ready(images, url, 128);
        CHECK(hits.load() == 1);
        CHECK(images.disk_bytes() > 0);
        // Evicting VRAM reloads the cover from disk without another HTTP download.
        images.end_frame();
        images.trim_to(1);
        REQUIRE_FALSE(images.get(url, 128).ready);
        wait_ready(images, url, 128);
        CHECK(hits.load() == 1);
    }
    // A fresh Images instance picks up the persisted cover and shares the 128px payload with blurred backdrops.
    {
        bool wait_blur = false;
        Images images(
            g.loop, http, g.renderer,
            [&](Images::Change) {
                if (wait_blur ? images.get(url, 128, true).ready : images.get(url, 128).ready) {
                    g.loop.quit();
                }
            },
            [] {
                return 2.;
            },
            cache.path);
        wait_ready(images, url, 128);
        wait_blur = true;
        wait_ready(images, url, 128, true);
        CHECK(hits.load() == 1);
        // Corrupting the on-disk file falls back cleanly to HTTP and heals the cache.
        int files = 0;
        for (const auto &de : std::filesystem::directory_iterator(cache.path)) {
            if (de.is_regular_file()) {
                std::ofstream(de.path(), std::ios::binary | std::ios::trunc) << "not-an-image";
                ++files;
            }
        }
        REQUIRE(files == 1);
        wait_blur = false;
        images.end_frame();
        images.trim_to(1);
        wait_ready(images, url, 128);
        CHECK(hits.load() == 2);
        // Clearing wipes both VRAM and persisted files so the next fetch downloads again.
        images.clear();
        g.loop.defer([&] {
            g.loop.quit();
        });
        g.loop.run();
        CHECK(images.disk_bytes() == 0);
        wait_ready(images, url, 128);
        CHECK(hits.load() == 3);
    }
}

TEST_CASE("stale off-screen foreground cover requests are dropped before download") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    std::mutex mutex;
    std::vector<std::string> requested;
    test::Server server([&](std::string_view request) {
        std::lock_guard lock(mutex);
        requested.emplace_back(request.substr(0, request.find('\r')));
        return test::ok(cover_body());
    });
    const std::string base = server.url().substr(7);
    Images images(
        g.loop, http, g.renderer,
        [&](Images::Change) {
            if (images.get(base + "/5", 64).ready) {
                g.loop.quit();
            }
        },
        [] {
            return 1.;
        });
    // Frame 1 requests 6 visible covers; Frame 2 scrolls away so only /5 remains visible before pump() runs.
    for (int i = 0; i < 6; ++i) {
        images.get(base + '/' + std::to_string(i), 64);
    }
    images.end_frame();
    images.get(base + "/5", 64);
    images.end_frame();
    auto timeout = g.loop.after(3s, [&] {
        g.loop.quit();
    });
    g.loop.run();
    g.loop.cancel(timeout);
    CHECK(images.get(base + "/5", 64).ready);
    std::lock_guard lock(mutex);
    REQUIRE(requested.size() == 1);
    CHECK(requested.front().starts_with("GET /5 "));
}

TEST_CASE("skeleton shimmer sweeps one shared light band across separate rects in dark and light themes") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    text::Atlas atlas(g.renderer, fonts);
    ui::Painter painter(atlas, shaper, fonts);

    auto avg_r = [](const gfx::Readback &img, int cx, int cy) {
        double sum = 0;
        const auto px = img.pixels();
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                const size_t i = (static_cast<size_t>(cy + dy) * img.w + static_cast<size_t>(cx + dx)) * 4;
                sum += px[i];
            }
        }
        return sum / 25.0;
    };

    auto band_profile = [&](const gfx::Readback &img, int x0, int x1, int y) {
        std::vector<std::pair<int, double>> samples;
        double best = -1.0, lowest = 256.0;
        for (int x = x0; x <= x1; x += 2) {
            const double v = avg_r(img, x, y);
            samples.emplace_back(x, v);
            best = std::max(best, v);
            lowest = std::min(lowest, v);
        }
        const double floor = lowest + (best - lowest) * 0.25;
        double wsum = 0.0, xsum = 0.0;
        for (const auto &[x, v] : samples) {
            const double w = std::max(0.0, v - floor);
            wsum += w;
            xsum += static_cast<double>(x) * w;
        }
        return std::tuple{wsum > 0.0 ? xsum / wsum : static_cast<double>(x0), best, lowest};
    };

    for (bool dark : {true, false}) {
        CAPTURE(dark);
        Config cfg;
        cfg.theme.mode = dark ? ThemeMode::dark : ThemeMode::light;
        std::string errors;
        const ui::Theme theme = ui::Theme::from(cfg, errors);
        const std::array<float, 4> clear{theme.surface.r, theme.surface.g, theme.surface.b, 1.f};
        ui::Ui ui;
        ui::FrameInput input;

        auto render = [&](double now, float scale, float ox, float oy) {
            painter.begin(scale, ox, oy);
            ui.begin(painter, theme, 1000.f, 500.f, now, input);
            // Two separate rects with different left edges and widths must share one continuous sweep.
            ui.skeleton({40.f, 80.f, 860.f, 80.f}, 8.f);
            ui.skeleton({140.f, 260.f, 680.f, 80.f}, 8.f);
            ui.end();
            const auto bw = static_cast<uint32_t>(std::lround((1000.f + ox * 2.f) * scale));
            const auto bh = static_cast<uint32_t>(std::lround((500.f + oy * 2.f) * scale));
            return g.renderer.render_offscreen(bw, bh, painter.prims(), clear);
        };

        const auto f0 = render(0.55, 1.f, 0.f, 0.f);
        REQUIRE(f0.data);
        const double bg = avg_r(f0, 12, 12);
        const auto [px_a0, peak_a0, base_a0] = band_profile(f0, 60, 880, 120);
        const auto [px_b0, peak_b0, base_b0] = band_profile(f0, 150, 810, 300);

        // Both dark and light themes sweep a brighter highlight across a distinct skeleton base.
        if (dark) {
            CHECK(base_a0 > bg + 4.0);
        } else {
            CHECK(base_a0 < bg - 6.0);
        }
        CHECK(peak_a0 > base_a0 + 8.0);
        CHECK(peak_b0 > base_b0 + 8.0);
        CHECK(std::abs(peak_a0 - peak_b0) <= 2.0);
        CHECK(px_a0 > 120.0);
        CHECK(px_a0 < 820.0);

        // Advancing time moves the highlight across both rects at the exact same window-space velocity,
        // regardless of each rect's different width or left offset.
        const auto f1 = render(0.70, 1.f, 0.f, 0.f);
        const auto [px_a1, peak_a1, base_a1] = band_profile(f1, 60, 880, 120);
        const auto [px_b1, peak_b1, base_b1] = band_profile(f1, 150, 810, 300);
        CHECK(peak_a1 > base_a1 + 8.0);
        CHECK(peak_b1 > base_b1 + 8.0);
        const double dx_a = px_a1 - px_a0;
        const double dx_b = px_b1 - px_b0;
        CHECK(dx_a > 60.0);
        CHECK(std::abs(dx_a - dx_b) <= 3.0);

        // Non-zero CSD origin and fractional DPI scale keep the highlight locked to the same logical x.
        const auto scaled = render(0.55, 1.5f, 20.f, 16.f);
        const auto [px_s, peak_s, base_s] = band_profile(scaled, 120, 1320, static_cast<int>(std::lround((120.f + 16.f) * 1.5f)));
        CHECK(peak_s > base_s + 8.0);
        const double logical_peak_s = px_s / 1.5 - 20.0;
        CHECK(std::abs(logical_peak_s - px_a0) <= 3.0);
    }

    // Vertical clip-edge shader feathering smoothly attenuates top/bottom edges, preserves the exact parent ramp
    // across nested clips inside a feather band, and culls feather flags from strictly interior primitives.
    auto px_rgba = [](const gfx::Readback &img, uint32_t x, uint32_t y) {
        const size_t i = (static_cast<size_t>(y) * img.w + x) * 4;
        return std::array<uint8_t, 4>{img.pixels()[i + 2], img.pixels()[i + 1], img.pixels()[i + 0], img.pixels()[i + 3]};
    };
    painter.begin(1.f, 0.f, 0.f);
    painter.push_clip({20.f, 20.f, 160.f, 160.f}, 32.f, 32.f);
    painter.rect({20.f, 20.f, 70.f, 160.f}, {1.f, 1.f, 1.f, 1.f});
    painter.rect({30.f, 70.f, 40.f, 40.f}, {1.f, 1.f, 1.f, 1.f}); // strictly interior: feather bits culled
    painter.push_clip({100.f, 28.f, 70.f, 144.f});
    painter.rect({100.f, 28.f, 70.f, 144.f}, {1.f, 1.f, 1.f, 1.f}); // nested inside top/bottom feather bands
    painter.pop_clip();
    painter.pop_clip();
    REQUIRE(painter.prims().size() == 3);
    CHECK(painter.prims()[0].info[3] != 0u);
    CHECK(painter.prims()[1].info[3] == 0u);
    CHECK(painter.prims()[2].info[3] != 0u);
    const auto feath = g.renderer.render_offscreen(200, 200, painter.prims(), {0.f, 0.f, 0.f, 0.f});
    REQUIRE(feath.data);
    CHECK(px_rgba(feath, 55, 24)[3] < px_rgba(feath, 55, 36)[3]);
    CHECK(px_rgba(feath, 55, 36)[3] < px_rgba(feath, 55, 100)[3]);
    CHECK(px_rgba(feath, 55, 100)[3] >= 250);
    CHECK(px_rgba(feath, 55, 164)[3] < px_rgba(feath, 55, 100)[3]);
    CHECK(px_rgba(feath, 55, 176)[3] < px_rgba(feath, 55, 164)[3]);
    // Nested clip inside the feather bands matches the un-nested outer ramp at identical y coordinates.
    CHECK(std::abs(int(px_rgba(feath, 135, 36)[3]) - int(px_rgba(feath, 55, 36)[3])) <= 2);
    CHECK(std::abs(int(px_rgba(feath, 135, 164)[3]) - int(px_rgba(feath, 55, 164)[3])) <= 2);

    // High-scale feather bands wider than 255 buffer pixels must not clamp at 255, and nested clips must keep matching.
    painter.begin(4.f, 0.f, 0.f);
    painter.push_clip({0.f, 0.f, 100.f, 200.f}, 76.f, 76.f); // 304 buffer px feather bands on an 800 px tall clip
    painter.rect({0.f, 0.f, 50.f, 200.f}, {1.f, 1.f, 1.f, 1.f});
    painter.push_clip({50.f, 35.f, 50.f, 130.f}); // nested 140 px inside top/bottom 304 px bands
    painter.rect({50.f, 35.f, 50.f, 130.f}, {1.f, 1.f, 1.f, 1.f});
    painter.pop_clip();
    painter.pop_clip();
    const auto hi_feath = g.renderer.render_offscreen(400, 800, painter.prims(), {0.f, 0.f, 0.f, 0.f});
    REQUIRE(hi_feath.data);
    // At y = 270 (> 255 px, < 304 px), alpha must still be below full opacity (not clamped at 255 px).
    CHECK(px_rgba(hi_feath, 100, 270)[3] < 252);
    CHECK(px_rgba(hi_feath, 100, 270)[3] > px_rgba(hi_feath, 100, 180)[3]);
    CHECK(px_rgba(hi_feath, 100, 400)[3] >= 253);
    CHECK(std::abs(int(px_rgba(hi_feath, 300, 180)[3]) - int(px_rgba(hi_feath, 100, 180)[3])) <= 2);
    CHECK(std::abs(int(px_rgba(hi_feath, 300, 620)[3]) - int(px_rgba(hi_feath, 100, 620)[3])) <= 2);
}
