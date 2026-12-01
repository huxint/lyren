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
#include <mutex>
#include <optional>

#include "app/images.hpp"
#include "app/view/shell.hpp"
#include "sys/bus.hpp"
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
                g.loop, http, g.renderer, [] {},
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

TEST_CASE("cover eviction discards old covers and preserves visible covers") {
    uint32_t side = 64;
    int count = 640;
    SUBCASE("small covers reach the entry limit") {}
    SUBCASE("large covers reach the byte budget") {
        side = 512;
        count = 40;
    }
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    Images images(
        g.loop, http, g.renderer, [] {},
        [] {
            return 0.;
        });
    gfx::Image image{side, side, std::vector<uint8_t>(static_cast<size_t>(side) * side * 4, 255)};
    images.put("visible", side, image);
    auto visible = images.get("visible", side).tex;
    for (int i = 0; i < count; ++i) {
        images.put("cover-" + std::to_string(i), side, image);
        images.get("visible", side);
        images.end_frame();
    }
    CHECK_FALSE(images.get("cover-0", side).ready);
    CHECK(images.get("cover-" + std::to_string(count - 1), side).ready);
    CHECK(images.get("visible", side).ready);
    CHECK(images.get("visible", side).tex == visible);
}

TEST_CASE("cover cache sweeps over-budget textures on a timer when the main window stops drawing") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    Images images(
        g.loop, http, g.renderer, [] {},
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
    int completed = 0;
    Images images(
        g.loop, http, g.renderer,
        [&] {
            if (++completed == 4) {
                g.loop.quit();
            }
        },
        [] {
            return 1.;
        });
    std::atomic<int> requests{0};
    test::Server server([&](std::string_view) {
        ++requests;
        g.loop.post([&] {
            for (int i = 0; i < 20; ++i) {
                images.end_frame();
            }
        });
        return test::ok(cover_body());
    });
    // libcurl's scheme-less loopback URLs keep this HTTP fixture out of the CDN's HTTPS normalization.
    const std::string url = server.url().substr(7);
    for (int i = 0; i < 4; ++i) {
        images.prefetch(url + '/' + std::to_string(i), 64);
        images.prefetch(url + '/' + std::to_string(i), 64);
    }
    for (int i = 0; i < 20; ++i) {
        images.end_frame();
    }
    auto timeout = g.loop.after(3s, [&] {
        g.loop.quit();
    });
    g.loop.run();
    g.loop.cancel(timeout);
    REQUIRE(completed == 4);
    CHECK(requests == 4);
    for (int i = 0; i < 4; ++i) {
        const auto &image = images.get(url + '/' + std::to_string(i), 64);
        CHECK(image.ready);
        CHECK_FALSE(image.failed);
        CHECK(image.bytes == 16);
    }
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
        [&] {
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
        [&] {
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
        [&] {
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
        g.loop, http, g.renderer, [] {},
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

TEST_CASE("destroying a cover cache with pending downloads leaves the HTTP loop usable") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    int redraws = 0;
    bool ping = false;
    auto images = std::make_unique<Images>(
        g.loop, http, g.renderer,
        [&] {
            ++redraws;
        },
        [] {
            return 0.;
        });
    test::Server server([&](std::string_view request) {
        if (request.starts_with("GET /cover ")) {
            g.loop.post([&] {
                images.reset();
            });
            return test::ok(cover_body());
        }
        return test::ok("pong");
    });
    images->get(server.url().substr(7) + "/cover", 64);
    auto timeout = g.loop.after(3s, [&] {
        g.loop.quit();
    });
    g.loop.after(50ms, [&] {
        http.request({.url = server.url() + "/ping"}, [&](net::Response response) {
            g.loop.post([&, response = std::move(response)] {
                ping = response.body == "pong";
                g.loop.quit();
            });
        });
    });
    g.loop.run();
    g.loop.cancel(timeout);
    CHECK_FALSE(images);
    CHECK(redraws == 0);
    CHECK(ping);
}

TEST_CASE("texture replacement preserves the uploaded pixels across submissions") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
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
    gfx::Prim prim{};
    prim.rect[0] = prim.rect[1] = 10;
    prim.rect[2] = prim.rect[3] = 8;
    prim.clip[2] = static_cast<float>(window.buffer_width());
    prim.clip[3] = static_cast<float>(window.buffer_height());
    prim.uv[2] = prim.uv[3] = 1;
    prim.color.fill(1);
    prim.info[0] = static_cast<uint32_t>(gfx::Kind::image);
    gfx::TextureId tex = 0;
    for (const std::array<uint8_t, 4> rgba : {std::array<uint8_t, 4>{255, 0, 0, 255}, {0, 255, 0, 255}}) {
        tex = g.renderer.create_texture(1, 1, VK_FORMAT_R8G8B8A8_UNORM, false);
        g.renderer.upload(tex, 0, 0, 1, 1, rgba.data(), 4);
        prim.info[1] = tex;
        bool captured = false;
        g.renderer.capture_next(*target, [&](const uint8_t *bgra, uint32_t width, uint32_t) {
            const auto *pixel = bgra + (14 * width + 14) * 4;
            CHECK(pixel[0] == rgba[2]);
            CHECK(pixel[1] == rgba[1]);
            CHECK(pixel[2] == rgba[0]);
            CHECK(pixel[3] == rgba[3]);
            captured = true;
        });
        g.renderer.draw(*target, {&prim, 1}, {}, [&] {
            window.prepare_present();
        });
        CHECK(captured);
        g.renderer.destroy_texture(tex);
    }
    g.renderer.destroy_target(target);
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
        .color = {1, 1, 1, 1},
        .info = {static_cast<uint32_t>(gfx::Kind::image), kept, 0, 0},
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
        g.loop, http, g.renderer, [] {},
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
        g.loop, http, g.renderer, [] {},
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
        [&] {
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
        .color = {1, 1, 1, 1},
        .info = {static_cast<uint32_t>(gfx::Kind::image), entry.tex, 0, 0},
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
        [&] {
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
        REQUIRE(image.px.size() == 128 * 40 * 4);
        CHECK(std::ranges::equal(std::span(image.px).first<4>(), color));
        CHECK(image.px.back() == 0);
        // Below the two-pixel tile only glyphs contribute to the transparent image.
        CHECK(std::ranges::max(std::span(image.px).subspan(2 * 128 * 4)) > 200);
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

TEST_CASE("wayland window enters and exits mini player mode while preserving normal window size") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    auto run_until = [&](auto &&pred, auto &&step) {
        bool expired = false;
        auto timeout = g.loop.after(2s, [&] {
            expired = true;
            g.loop.quit();
        });
        while (!expired && !pred()) {
            step();
            if (!pred()) {
                g.loop.run();
            }
        }
        g.loop.cancel(timeout);
        return pred();
    };

    int configures = 0;
    wl::Window window(g.display,
                      {.configure =
                           [&](std::optional<bool>) {
                               ++configures;
                               g.loop.quit();
                           },
                       .pointer = [](const wl::PointerEvent &) {},
                       .key = [](const wl::KeyEvent &) {},
                       .focus = [](bool) {},
                       .text_input = [](const wl::TextInputEvent &) {}},
                      900, 600);
    window.set_shadow(28, 8);
    auto *target = g.renderer.create_target(g.display.display, window.surface());
    auto present_once = [&] {
        g.renderer.resize(*target, window.buffer_width(), window.buffer_height());
        g.renderer.draw(*target, {}, {0.05f, 0.05f, 0.06f, 1.f}, [&] {
            window.prepare_present();
        });
    };
    auto settle = [&] {
        present_once();
        wl_display_roundtrip(g.display.display);
        auto t = g.loop.after(60ms, [&] {
            g.loop.quit();
        });
        g.loop.run();
        g.loop.cancel(t);
        present_once();
        wl_display_roundtrip(g.display.display);
    };

    settle();
    REQUIRE(window.width() == 900);
    REQUIRE(window.height() == 600);
    REQUIRE(window.normal_size() == std::pair{900, 600});

    // 1. Enter and exit mini mode from normal state.
    const int before_mini = configures;
    window.set_mini(true, 360, 136);
    CHECK(window.mini());
    settle();
    CHECK(configures >= before_mini);
    CHECK(window.width() == 360);
    CHECK(window.height() == 136);
    CHECK(window.normal_size() == std::pair{900, 600});

    window.set_mini(false);
    CHECK_FALSE(window.mini());
    settle();
    CHECK(window.width() == 900);
    CHECK(window.height() == 600);

    // 2. Enter mini mode from maximized state: compositor's unmaximize configure must not stretch mini back to 900x600.
    window.toggle_maximize();
    REQUIRE(run_until(
        [&] {
            return window.maximized();
        },
        present_once));
    const int before_max_mini = configures;
    window.set_mini(true, 360, 136);
    REQUIRE(run_until(
        [&] {
            return !window.maximized() && configures > before_max_mini;
        },
        present_once));
    settle();
    CHECK(window.mini());
    CHECK_FALSE(window.maximized());
    CHECK(window.width() == 360);
    CHECK(window.height() == 136);
    CHECK(window.normal_size() == std::pair{900, 600});
    window.set_mini(false);
    settle();
    CHECK(window.width() == 900);
    CHECK(window.height() == 600);

    // 3. Enter mini mode from fullscreen state: compositor's unfullscreen configure must not stretch mini back to 900x600.
    window.set_fullscreen(true);
    REQUIRE(run_until(
        [&] {
            return window.fullscreen();
        },
        present_once));
    const int before_fs_mini = configures;
    window.set_mini(true, 360, 136);
    REQUIRE(run_until(
        [&] {
            return !window.fullscreen() && configures > before_fs_mini;
        },
        present_once));
    settle();
    CHECK(window.mini());
    CHECK_FALSE(window.fullscreen());
    CHECK(window.width() == 360);
    CHECK(window.height() == 136);
    CHECK(window.normal_size() == std::pair{900, 600});
    window.set_mini(false);
    settle();
    CHECK(window.width() == 900);
    CHECK(window.height() == 600);

    g.renderer.destroy_target(target);

    // 4. Destroying a Window while an async xdg_activation_token_v1 request is in flight must not trigger a dangling callback.
    {
        wl::Window ephemeral(g.display,
                             {.configure = [](std::optional<bool>) {},
                              .pointer = [](const wl::PointerEvent &) {},
                              .key = [](const wl::KeyEvent &) {},
                              .focus = [](bool) {},
                              .text_input = [](const wl::TextInputEvent &) {}},
                             360, 136, 960, 640, true);
        CHECK(ephemeral.mini());
        CHECK(ephemeral.width() == 360);
        CHECK(ephemeral.height() == 136);
        CHECK(ephemeral.normal_size() == std::pair{960, 640});
        ephemeral.activate("");
    }
    wl_display_roundtrip(g.display.display);
}

TEST_CASE("overlay layer surface for tray popup maps and presents under kwin_wayland") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    REQUIRE(g.display.layer_shell != nullptr);

    wl::LayerSurface layer(
        g.display, {.configure = [] {}, .closed = [] {}, .frame = [] {}, .pointer = [](const wl::PointerEvent &) {}, .key = [](const wl::KeyEvent &) {}, .focus = [](bool) {}},
        {.layer = wl::Layer::overlay, .name = "lyren-tray-menu", .cover_panels = true, .keyboard = true});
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

TEST_CASE("Images::fetch_rgba delivers 200 and HTTP error completions on the loop thread and honors cancel/destroy") {
    gfx::select_driver(GpuChoice::integrated);
    Graphics g;
    net::Http http;
    const auto main_tid = std::this_thread::get_id();
    test::Server server([](std::string_view req) -> std::string {
        if (req.starts_with("GET /ok.webp")) {
            return test::ok(cover_body());
        }
        return "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    });

    auto pump_until = [&](auto &&pred) {
        bool expired = false;
        auto timeout = g.loop.after(std::chrono::seconds(3), [&] {
            expired = true;
            g.loop.quit();
        });
        while (!expired && !pred()) {
            g.loop.run();
        }
        g.loop.cancel(timeout);
        return pred();
    };

    bool destroyed_called = false;
    {
        Images images(
            g.loop, http, g.renderer, [] {},
            [] {
                return 1.;
            });

        int done_count = 0;
        bool ok_on_main = false, err_on_main = false, cancelled_called = false;
        gfx::Image ok_img, err_img;

        images.fetch_rgba(server.url() + "/ok.webp", 64, [&](gfx::Image img) {
            ok_on_main = std::this_thread::get_id() == main_tid;
            ok_img = std::move(img);
            if (++done_count == 2) {
                g.loop.quit();
            }
        });
        images.fetch_rgba(server.url() + "/missing.webp", 64, [&](gfx::Image img) {
            err_on_main = std::this_thread::get_id() == main_tid;
            err_img = std::move(img);
            if (++done_count == 2) {
                g.loop.quit();
            }
        });
        const uint64_t cancelled = images.fetch_rgba(server.url() + "/ok.webp", 64, [&](gfx::Image) {
            cancelled_called = true;
        });
        images.cancel_rgba(cancelled);

        REQUIRE(pump_until([&] {
            return done_count == 2;
        }));
        CHECK(ok_on_main);
        CHECK(ok_img.w == 2);
        CHECK(ok_img.h == 2);
        CHECK(ok_img.px.size() == 16);
        CHECK(err_on_main);
        CHECK(err_img.w == 0);
        CHECK_FALSE(cancelled_called);

        // Start one more request right before Images is destroyed to verify safe in-flight teardown.
        images.fetch_rgba(server.url() + "/missing.webp", 64, [&](gfx::Image) {
            destroyed_called = true;
        });
    }
    auto drain = g.loop.after(std::chrono::milliseconds(80), [&] {
        g.loop.quit();
    });
    g.loop.run();
    g.loop.cancel(drain);
    CHECK_FALSE(destroyed_called);
}
