#include <doctest/doctest.h>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <limits>
#include <utility>

#include "app/view/draw.hpp"
#include "ui/motion.hpp"
#include "ui/shortcuts.hpp"
#include "ui/text_edit.hpp"
#include "ui/ui.hpp"

using namespace lyren;
using namespace lyren::ui;

TEST_CASE("spring retargeting preserves velocity and handles long frame gaps") {
    Spring s;
    s.advance(1, 0.07, 0.28);
    double value = s.value, velocity = s.velocity;
    s.advance(0, 0, 0.28);
    CHECK(s.value == value);
    CHECK(s.velocity == velocity);
    // Changing direction decelerates the old motion instead of immediately reversing it.
    s.advance(0, 0.0001f, 0.28f);
    CHECK(s.value > value);
    CHECK(s.velocity > 0);
    s.advance(0, 0.1f, 0.28f);
    CHECK(s.velocity < 0);
    s.advance(0, 10, 0.28f);
    CHECK(s.value == doctest::Approx(0));
    CHECK(s.velocity == doctest::Approx(0));

    // Large targets (e.g. follower counts > 2^24 or listening seconds > 65536) advance cleanly by +1 and converge.
    Spring large{51'098'000.0};
    for (int i = 0; i < 120; ++i) {
        large.advance(51'098'001.0, 1.0 / 60.0, 0.26);
    }
    CHECK(std::abs(large.value - 51'098'001.0) < 1e-4);
    CHECK(std::abs(large.velocity) < 1e-3);
}

TEST_CASE("coalesced pointer events retain their endpoints and interrupted motion settles") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    Painter painter(shaper, fonts);
    Theme theme;
    Ui ui;
    FrameInput input{.x = 180, .y = 25, .inside = true};
    const Rect box{0, 0, 100, 50};
    auto begin = [&](double now) {
        painter.begin(1, 0, 0);
        ui.begin(painter, theme, 200, 100, now, input);
    };
    SUBCASE("a tap between frames still responds, and reduced motion stops a return in flight") {
        auto press = [&](double now) {
            begin(now);
            const auto it = ui.interact(1, box);
            const auto feel = ui.feel(1, it);
            ui.end();
            input.consumed();
            return feel.down;
        };
        input.actions = {{20, 25, BTN_LEFT, true}, {22, 25, BTN_LEFT, false}};
        press(1);
        REQUIRE(ui.animating());
        CHECK(press(1.025) > 0);
        theme.motion = 0;
        CHECK(press(1.04) == 0);
        CHECK_FALSE(ui.animating());
    }
    SUBCASE("a slider commits the release coordinate, even outside the widget or before later pointer motion") {
        float value = 0;
        input.actions = {{20, 25, BTN_LEFT, true}, {75, 25, BTN_LEFT, false}};
        begin(1);
        CHECK(ui.slider(1, box, value));
        ui.end();
        CHECK(value == doctest::Approx(0.75));
        input.actions = {{20, 25, BTN_LEFT, true}};
        input.left_down = true;
        begin(2);
        ui.slider(1, box, value);
        ui.end();
        input.actions = {{-15, 25, BTN_LEFT, false}};
        input.left_down = false;
        begin(2.01);
        CHECK(ui.slider(1, box, value));
        ui.end();
        CHECK(value == 0);
    }
    SUBCASE("a quick drag or Shift-click selects through the release even if the pointer and modifier have since moved on") {
        std::string text = "Mix 中文";
        for (bool multiline : {false, true}) {
            for (bool shift : {false, true}) {
                const float from = shift ? 130.f : 6.f;
                input.actions = {{.x = from, .y = 17, .button = BTN_LEFT, .press = true, .mods = shift ? wl::mod_shift : 0},
                                 {.x = 130, .y = 17, .button = BTN_LEFT, .press = false}};
                input.keys = {{.keysym = XKB_KEY_c, .mods = wl::mod_ctrl, .pressed = true}};
                begin(1 + multiline * 2 + shift);
                const Id field = 10 + multiline * 2 + shift;
                if (multiline) {
                    ui.text_area(field, {0, 0, 180, 80}, text, "");
                } else {
                    ui.text_box(field, {0, 0, 180, 36}, text, "");
                }
                ui.end();
                CHECK(ui.copy == text);
                ui.copy.reset();
                input.consumed();
            }
        }
    }
    SUBCASE("an interrupted modal never brightens during dismissal") {
        float alpha = 0;
        begin(1);
        ui.open_modal(180, 90, [&](Ui &u, Rect) {
            alpha = u.painter().alpha();
        });
        ui.end();
        begin(1.02);
        ui.end();
        const float at_close = alpha;
        REQUIRE(at_close > 0);
        ui.close_modal();
        begin(1.08);
        ui.end();
        CHECK(alpha < at_close);
        begin(1.2);
        ui.end();
        CHECK_FALSE(ui.animating());
    }
    SUBCASE("a new wheel tick after a stall does not borrow the stalled interval") {
        auto scroll = [&](double now, float dy) {
            input.x = 20;
            input.scroll_y = dy;
            input.wheel = dy != 0;
            begin(now);
            const float offset = ui.begin_scroll(1, box, 3'000'000);
            ui.end_scroll();
            ui.end();
            return offset;
        };
        scroll(1, 600);
        CHECK(scroll(2, -80) > 520);
        CHECK(scroll(3, 0) == doctest::Approx(520));
        ui.scroll_to(1, 2'000'000);
        scroll(4, 200);
        for (int i = 1; i <= 480; ++i) {
            scroll(4 + i / 240., 0);
        }
        CHECK(ui.scroll_offset(1) == 2'000'200);
        CHECK_FALSE(ui.animating());
    }
}

TEST_CASE("lyric wave preserves cluster timing across wrapped rows") {
    LyricLine line{.time = 1, .text = "春风来", .words = {{1000, 1200, 0, 9}}};
    // More than one glyph may belong to one text cluster.
    text::Shaped shaped{.glyphs = {{.x = 0, .cluster = 0}, {.x = 0.2f, .cluster = 0}, {.x = 1, .cluster = 3}, {.x = 2, .cluster = 6}}, .width = 3};
    std::vector<Painter::Lift> whole, wrapped;
    fill_lyric_wave(whole, shaped, line, line.text, 22, 1.85, 1);
    fill_lyric_wave(wrapped, shaped, line, std::string_view(line.text).substr(6), 22, 1.85, 1);
    REQUIRE(whole.size() == 3);
    REQUIRE(wrapped.size() == 1);
    CHECK(wrapped[0].from == 0);
    CHECK(wrapped[0].dy == whole[2].dy);
    CHECK(wrapped[0].scale == whole[2].scale);
    CHECK(whole[2].dy > whole[0].dy);

    fill_lyric_wave(wrapped, shaped, line, line.text, 22, 1.85, 0);
    CHECK(wrapped.empty());
}

static wl::KeyEvent key(uint32_t sym, uint32_t mods = 0, std::string text = {}) {
    return {.keysym = sym, .text = std::move(text), .mods = mods, .pressed = true};
}

TEST_CASE("word boundaries treat spaces, punctuation, latin and CJK runs separately") {
    std::string s = "hello, 周杰伦 world";
    CHECK(word_right(s, 0) == 5);         // "hello"
    CHECK(word_right(s, 5) == 7);         // ", "
    CHECK(word_right(s, 7) == 7 + 9 + 1); // "周杰伦 "
    CHECK(word_left(s, s.size()) == 17);  // "world"
    CHECK(word_left(s, 16) == 7);         // back over the space and "周杰伦"
    CHECK(char_boundary(s, 8) == 7);      // inside 周
}

TEST_CASE("text edit keys") {
    std::string text, copied;
    TextEdit e;
    e.apply(text, key(XKB_KEY_a, 0, "a"), copied);
    e.insert(text, "周杰伦");
    CHECK(text == "a周杰伦");
    CHECK(e.cursor == text.size());
    e.apply(text, key(XKB_KEY_BackSpace), copied);
    CHECK(text == "a周杰");
    e.apply(text, key(XKB_KEY_Left), copied);
    e.apply(text, key(XKB_KEY_Left, wl::mod_shift), copied);
    CHECK(e.selection(text) == "周");
    CHECK(e.apply(text, key(XKB_KEY_x, wl::mod_ctrl), copied) == TextEdit::Key::copy);
    CHECK(copied == "周");
    CHECK(text == "a杰");
    e.apply(text, key(XKB_KEY_a, wl::mod_ctrl), copied);
    e.insert(text, "line\none");
    CHECK(text == "line one");
    e.apply(text, key(XKB_KEY_BackSpace, wl::mod_ctrl), copied);
    CHECK(text == "line ");
    CHECK(e.apply(text, key(XKB_KEY_Return), copied) == TextEdit::Key::submit);
    CHECK(e.apply(text, key(XKB_KEY_v, wl::mod_ctrl), copied) == TextEdit::Key::paste);
    CHECK(e.apply(text, key(XKB_KEY_F5), copied) == TextEdit::Key::ignored);
    e.select_word("say 你好 now", 5);
    CHECK(e.anchor == 4);
    CHECK(e.cursor == 10);
}

TEST_CASE("multiline comments preserve pasted lines and Enter variants never submit") {
    std::string text, copied;
    TextEdit e;
    e.insert(text, "第一行\r\n第二行🎵\r第三行", true);
    CHECK(text == "第一行\n第二行🎵\n第三行");
    for (uint32_t mods : {0u, uint32_t(wl::mod_ctrl), uint32_t(wl::mod_shift), uint32_t(wl::mod_ctrl | wl::mod_shift)}) {
        CHECK(e.apply(text, key(XKB_KEY_Return, mods), copied, true) == TextEdit::Key::edited);
    }
    CHECK(text.ends_with("第三行\n\n\n\n"));
    CHECK(e.apply(text, key(XKB_KEY_KP_Enter, wl::mod_ctrl), copied, true) == TextEdit::Key::edited);

    std::string jar_text;
    TextEdit jar_edit;
    jar_edit.insert(jar_text, ".qishui.com\tTRUE\t/\tTRUE\t0\tsessionid\tabc123\n", true);
    CHECK(jar_text == ".qishui.com\tTRUE\t/\tTRUE\t0\tsessionid\tabc123\n");

    std::string single_line;
    TextEdit single_edit;
    single_edit.insert(single_line, "a\tb\nc", false);
    CHECK(single_line == "a b c");
}

TEST_CASE("shortcut parsing, capture, symbol shift normalization, and single-key gating") {
    const auto plus = parse_shortcut("+");
    REQUIRE(plus.has_value());
    CHECK(plus->keysym == XKB_KEY_plus);
    CHECK(plus->mods == 0);
    CHECK(format_shortcut(*plus, false) == "+");

    const auto ctrl_plus = parse_shortcut("Ctrl++");
    REQUIRE(ctrl_plus.has_value());
    CHECK(ctrl_plus->keysym == XKB_KEY_plus);
    CHECK(ctrl_plus->mods == wl::mod_ctrl);
    CHECK(format_shortcut(*ctrl_plus, false) == "Ctrl++");

    const auto prev = parse_shortcut("ctrl+left");
    REQUIRE(prev.has_value());
    CHECK(format_shortcut(*prev, false) == "Ctrl+Left");
    CHECK(format_shortcut(*prev, true) == "Ctrl+←");
    CHECK_FALSE(is_single_key(*prev));

    // Shifted punctuation like '?' normalizes away Shift during capture and matching, while Shift+M stays distinct from M.
    const auto q_cap = capture_shortcut({.keysym = XKB_KEY_question, .mods = wl::mod_shift, .pressed = true});
    REQUIRE(q_cap.has_value());
    CHECK(format_shortcut(*q_cap, false) == "?");
    CHECK(matches_shortcut(*q_cap, {.keysym = XKB_KEY_question, .mods = wl::mod_shift, .pressed = true}, true));
    CHECK_FALSE(matches_shortcut(*q_cap, {.keysym = XKB_KEY_question, .mods = wl::mod_shift, .pressed = true}, false));

    const auto mute = parse_shortcut("M");
    REQUIRE(mute.has_value());
    CHECK(is_single_key(*mute));
    // CapsLock uppercase letter without Shift still matches "M", whereas Shift+M does not.
    CHECK(matches_shortcut(*mute, {.keysym = XKB_KEY_M, .mods = 0, .pressed = true}, true));
    CHECK_FALSE(matches_shortcut(*mute, {.keysym = XKB_KEY_M, .mods = wl::mod_shift, .pressed = true}, true));
    CHECK_FALSE(matches_shortcut(*mute, {.keysym = XKB_KEY_m, .mods = 0, .pressed = true}, false));

    // Function keys stay active even when single-key shortcuts are disabled; keypad arrows normalize cleanly.
    CHECK_FALSE(parse_shortcut("F4294967297"));
    CHECK(parse_shortcut("F0011") == parse_shortcut("F11"));
    const auto f11 = parse_shortcut("F11");
    REQUIRE(f11.has_value());
    CHECK_FALSE(is_single_key(*f11));
    CHECK(matches_shortcut(*f11, {.keysym = XKB_KEY_F11, .mods = 0, .pressed = true}, false));
    CHECK(matches_shortcut(*prev, {.keysym = XKB_KEY_KP_Left, .mods = wl::mod_ctrl, .pressed = true}, false));

    // Non-ASCII uppercase letters (e.g. German Shift+Ä) normalize identically across capture, format, parse, and matching.
    const auto a_umlaut = capture_shortcut({.keysym = XKB_KEY_Adiaeresis, .mods = wl::mod_shift, .pressed = true});
    REQUIRE(a_umlaut.has_value());
    const std::string saved_umlaut = format_shortcut(*a_umlaut, false);
    const auto reparsed_umlaut = parse_shortcut(saved_umlaut);
    REQUIRE(reparsed_umlaut.has_value());
    CHECK(*reparsed_umlaut == *a_umlaut);
    CHECK(matches_shortcut(*reparsed_umlaut, {.keysym = XKB_KEY_Adiaeresis, .mods = wl::mod_shift, .pressed = true}, true));
    const auto upper_umlaut = parse_shortcut("Shift+Adiaeresis");
    REQUIRE(upper_umlaut.has_value());
    CHECK(*upper_umlaut == *a_umlaut);

    // Structural navigation/selection keys are reserved; combinations with extra modifiers remain assignable.
    CHECK(is_reserved_shortcut(*parse_shortcut("Alt+Left")));
    CHECK(is_reserved_shortcut(*parse_shortcut("Alt+Right")));
    CHECK(is_reserved_shortcut(*parse_shortcut("Ctrl+A")));
    CHECK(is_reserved_shortcut(*parse_shortcut("Enter")));
    CHECK_FALSE(is_reserved_shortcut(*parse_shortcut("Ctrl+Alt+Left")));
    CHECK_FALSE(is_reserved_shortcut(*parse_shortcut("Ctrl+Shift+A")));
    CHECK_FALSE(is_reserved_shortcut(*parse_shortcut("Ctrl+F")));

    // Bare modifiers and Escape cannot be captured as bindings.
    CHECK_FALSE(capture_shortcut({.keysym = XKB_KEY_Control_L, .mods = wl::mod_ctrl, .pressed = true}).has_value());
    CHECK_FALSE(capture_shortcut({.keysym = XKB_KEY_Escape, .mods = 0, .pressed = true}).has_value());
    CHECK_FALSE(parse_shortcut("NotAMod+A").has_value());

    Config::Shortcuts sc;
    CHECK(ShortcutMap::from(sc).search_hint == "/");
    sc.single_key = false;
    CHECK(ShortcutMap::from(sc).search_hint == "Ctrl+F");
    sc.mute = "Ctrl+F";
    CHECK(ShortcutMap::from(sc).search_hint == "Ctrl+K");
    sc.stage = "Ctrl+K";
    CHECK(ShortcutMap::from(sc).search_hint.empty());
    sc.search = "Ctrl+K";
    CHECK(ShortcutMap::from(sc).search_hint == "Ctrl+K");
    sc.search.clear();
    CHECK(ShortcutMap::from(sc).search_hint.empty());
}

TEST_CASE("context menu keyboard navigation skips separators, auto-scrolls, and yields to pointer motion") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    Painter painter(shaper, fonts);
    painter.record(true);
    std::string theme_errors;
    Theme theme = Theme::from(Config{}, theme_errors);
    theme.motion = 1.f;
    Ui ui;
    double now = 1.0;

    auto step = [&](FrameInput in, float w = 420.f, float h = 320.f, double dt = 0.016) {
        now += dt;
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, w, h, now, in);
        ui.end();
    };
    auto find_run = [&](std::string_view text) -> const Painter::Run * {
        for (const auto &r : painter.runs()) {
            if (!r.icon && r.text == text) {
                return &r;
            }
        }
        return nullptr;
    };
    auto highlighted_rows = [&] {
        std::vector<float> ys;
        for (const auto &p : painter.prims()) {
            // Menu row highlights have item_h == 34 and no border (params[0] == 0).
            if (p.info[0] == std::to_underlying(gfx::Kind::rect) && std::abs(p.rect[3] - 34.f) < 0.5f && p.params[0] == 0.f) {
                ys.push_back(p.rect[1]);
            }
        }
        return ys;
    };

    SUBCASE("Up/Down/Home/End skip leading, consecutive, and trailing separators and coexist with mouse hover") {
        std::string triggered;
        std::vector<MenuItem> items;
        items.push_back({}); // leading separator
        items.push_back({"play", "Play now", [&] {
                             triggered = "play";
                         }});
        items.push_back({}); // consecutive separators
        items.push_back({});
        items.push_back({"heart", "Save to library", [&] {
                             triggered = "save";
                         }});
        items.push_back({"trash", "Remove",
                         [&] {
                             triggered = "remove";
                         },
                         true});
        items.push_back({}); // trailing separator

        ui.open_menu(60.f, 40.f, std::move(items));
        step({}, 420.f, 320.f, 0.25);
        REQUIRE(ui.menu_open());
        CHECK(highlighted_rows().empty());

        const auto *play_run = find_run("Play now");
        const auto *save_run = find_run("Save to library");
        const auto *rem_run = find_run("Remove");
        REQUIRE(play_run != nullptr);
        REQUIRE(save_run != nullptr);
        REQUIRE(rem_run != nullptr);
        const float play_y = play_run->box.y, save_y = save_run->box.y, rem_y = rem_run->box.y;

        // First Down snaps highlight onto "Play now"; subsequent jumps spring-glide and settle onto each target.
        FrameInput in;
        in.keys = {key(XKB_KEY_Down)};
        step(in);
        REQUIRE(highlighted_rows().size() == 1);
        CHECK(std::abs(highlighted_rows()[0] - play_y) < 12.f);

        in.keys = {key(XKB_KEY_Down)};
        step(in);
        CHECK(ui.animating());
        step({}, 420.f, 320.f, 0.25);
        REQUIRE(highlighted_rows().size() == 1);
        CHECK(std::abs(highlighted_rows()[0] - save_y) < 12.f);

        // End jumps to "Remove" (skipping trailing separator); another Down wraps to "Play now"; Up wraps back to "Remove".
        in.keys = {key(XKB_KEY_End)};
        step(in);
        step({}, 420.f, 320.f, 0.25);
        REQUIRE(highlighted_rows().size() == 1);
        CHECK(std::abs(highlighted_rows()[0] - rem_y) < 12.f);

        in.keys = {key(XKB_KEY_Down)};
        step(in);
        step({}, 420.f, 320.f, 0.25);
        REQUIRE(highlighted_rows().size() == 1);
        CHECK(std::abs(highlighted_rows()[0] - play_y) < 12.f);

        in.keys = {key(XKB_KEY_Up)};
        step(in);
        step({}, 420.f, 320.f, 0.25);
        REQUIRE(highlighted_rows().size() == 1);
        CHECK(std::abs(highlighted_rows()[0] - rem_y) < 12.f);

        in.keys = {key(XKB_KEY_Home)};
        step(in);
        step({}, 420.f, 320.f, 0.25);
        REQUIRE(highlighted_rows().size() == 1);
        CHECK(std::abs(highlighted_rows()[0] - play_y) < 12.f);

        // Pointer motion inside the menu clears keyboard selection and glides the highlight smoothly onto the hovered row.
        const float hx = save_run->box.x + 20.f, hy = save_run->box.y + save_run->box.h * 0.5f;
        step({.x = hx, .y = hy, .inside = true}, 420.f, 320.f, 0.016);
        CHECK(ui.animating());
        step({.x = hx, .y = hy, .inside = true}, 420.f, 320.f, 0.25);
        REQUIRE(highlighted_rows().size() == 1);
        CHECK(std::abs(highlighted_rows()[0] - save_y) < 12.f);

        // Stationary pointer over "Save to library" does not fight with End + KP_Enter activating "Remove".
        FrameInput stationary_key{.x = hx, .y = hy, .inside = true};
        stationary_key.keys = {key(XKB_KEY_End)};
        step(stationary_key);
        step({.x = hx, .y = hy, .inside = true}, 420.f, 320.f, 0.25);
        REQUIRE(highlighted_rows().size() == 1);
        CHECK(std::abs(highlighted_rows()[0] - rem_y) < 12.f);

        stationary_key.keys = {key(XKB_KEY_KP_Enter)};
        step(stationary_key);
        CHECK(triggered == "remove");
        CHECK_FALSE(ui.menu_open());
    }

    SUBCASE("keyboard navigation auto-scrolls tall menus and activates offscreen items") {
        int picked = -1;
        std::vector<MenuItem> tall;
        for (int i = 0; i < 14; ++i) {
            if (i == 7) {
                tall.push_back({});
            }
            tall.push_back({"music", "Item " + std::to_string(i), [&, i] {
                                picked = i;
                            }});
        }
        ui.open_menu(40.f, 20.f, std::move(tall));
        step({}, 360.f, 180.f, 0.25);
        CHECK(ui.scroll_offset(ui.id("menu-scroll")) == doctest::Approx(0.f));
        CHECK(find_run("Item 13") == nullptr);

        FrameInput in;
        in.keys = {key(XKB_KEY_End)};
        step(in, 360.f, 180.f);
        CHECK(ui.scroll_offset(ui.id("menu-scroll")) > 100.f);
        REQUIRE(find_run("Item 13") != nullptr);

        in.keys = {key(XKB_KEY_Return)};
        step(in, 360.f, 180.f);
        CHECK(picked == 13);
        CHECK_FALSE(ui.menu_open());
    }

    SUBCASE("cascading submenus open beside parent on hover or keyboard Right, protect diagonal travel, and flip near right edge") {
        std::string chosen;
        auto build_menu = [&] {
            std::vector<MenuItem> speed_sub;
            speed_sub.push_back({.label = "0.75x", .action = [&] {
                                     chosen = "0.75x";
                                 }});
            speed_sub.push_back({.label = "1.5x", .action = [&] {
                                     chosen = "1.5x";
                                 }});
            std::vector<MenuItem> items;
            items.push_back({.icon = "disc-3", .label = "Speed", .children = std::move(speed_sub)});
            items.push_back({"info", "Info", [&] {
                                 chosen = "info";
                             }});
            return items;
        };

        // 1. Hover opens submenu after brief dwell to the right of the full parent box while keeping parent items visible.
        ui.open_menu(40.f, 40.f, build_menu());
        step({}, 520.f, 320.f, 0.25);
        const auto *speed_run = find_run("Speed");
        const auto *info_run = find_run("Info");
        REQUIRE(speed_run != nullptr);
        REQUIRE(info_run != nullptr);
        const Rect speed_box = speed_run->box, info_box = info_run->box;
        CHECK(find_run("1.5x") == nullptr);

        const float sx = speed_box.x + 20.f, sy = speed_box.y + speed_box.h * 0.5f;
        const float iy = info_box.y + info_box.h * 0.5f;
        // Brief sweep (<60ms) does not flash the submenu open; dwelling opens it cleanly.
        step({.x = sx, .y = sy, .inside = true}, 520.f, 320.f, 0.02);
        CHECK(find_run("1.5x") == nullptr);
        step({.x = sx, .y = sy, .inside = true}, 520.f, 320.f, 0.08);
        step({.x = sx, .y = sy, .inside = true}, 520.f, 320.f, 0.15);
        const auto *sub15 = find_run("1.5x");
        REQUIRE(sub15 != nullptr);
        CHECK(find_run("Info") != nullptr);
        CHECK(sub15->box.x > 40.f + 176.f);

        // Moving diagonally down-right across "Info" toward the submenu keeps it open while progressing,
        // refreshes the grace window on monotonic progress, and collapses once stationary past 220ms.
        step({.x = sx + 70.f, .y = iy, .inside = true}, 520.f, 320.f, 0.15);
        CHECK(find_run("1.5x") != nullptr);
        step({.x = sx + 95.f, .y = iy, .inside = true}, 520.f, 320.f, 0.15);
        CHECK(find_run("1.5x") != nullptr);
        step({.x = sx + 95.f, .y = iy, .inside = true}, 520.f, 320.f, 0.12);
        CHECK(find_run("1.5x") != nullptr);
        step({.x = sx + 95.f, .y = iy, .inside = true}, 520.f, 320.f, 0.15);
        CHECK(find_run("1.5x") == nullptr);

        // Moving straight down (no horizontal progress toward submenu) closes it immediately.
        step({.x = sx, .y = sy, .inside = true}, 520.f, 320.f, 0.02);
        step({.x = sx, .y = sy, .inside = true}, 520.f, 320.f, 0.08);
        step({.x = sx, .y = sy, .inside = true}, 520.f, 320.f, 0.15);
        REQUIRE(find_run("1.5x") != nullptr);
        step({.x = sx, .y = iy, .inside = true}, 520.f, 320.f, 0.05);
        CHECK(find_run("1.5x") == nullptr);

        // 2. Keyboard Right opens submenu, Left returns to parent, clicking a submenu item clears stale kb_sel,
        //    and Right + Down + Enter activates child item.
        FrameInput in;
        in.keys = {key(XKB_KEY_Home), key(XKB_KEY_Right)};
        step(in, 520.f, 320.f, 0.05);
        step({}, 520.f, 320.f, 0.15);
        CHECK(find_run("0.75x") != nullptr);
        in.keys = {key(XKB_KEY_Left)};
        step(in, 520.f, 320.f, 0.05);
        CHECK(find_run("0.75x") == nullptr);
        in.keys = {key(XKB_KEY_Right), key(XKB_KEY_Down), key(XKB_KEY_Return)};
        step(in, 520.f, 320.f, 0.05);
        CHECK(chosen == "1.5x");
        CHECK_FALSE(ui.menu_open());

        // 3. Clamped menu under stationary cursor does not auto-open row 0 submenu until pointer moves;
        //    near the right viewport edge, the submenu flips cleanly to the left of the parent.
        ui.open_menu(480.f, 40.f, build_menu());
        step({.x = 400.f, .y = 60.f, .inside = true}, 520.f, 320.f, 0.25);
        const auto *edge_speed = find_run("Speed");
        REQUIRE(edge_speed != nullptr);
        const Rect edge_box = edge_speed->box;
        step({.x = 400.f, .y = 60.f, .inside = true}, 520.f, 320.f, 0.15);
        CHECK(find_run("1.5x") == nullptr);

        const float ex = edge_box.x + 20.f, ey = edge_box.y + edge_box.h * 0.5f;
        step({.x = ex, .y = ey, .inside = true}, 520.f, 320.f, 0.02);
        step({.x = ex, .y = ey, .inside = true}, 520.f, 320.f, 0.08);
        step({.x = ex, .y = ey, .inside = true}, 520.f, 320.f, 0.15);
        const auto *flipped = find_run("1.5x");
        REQUIRE(flipped != nullptr);
        CHECK(flipped->box.x + flipped->box.w < edge_box.x);

        // 4. Narrow viewport overlapping submenu never lets a click in the overlap fire a hidden parent item.
        chosen.clear();
        ui.open_menu(100.f, 40.f, build_menu());
        step({}, 260.f, 320.f, 0.25);
        const auto *narrow_speed = find_run("Speed");
        REQUIRE(narrow_speed != nullptr);
        const Rect narrow_box = narrow_speed->box;
        FrameInput open_click{.x = narrow_box.x + 12.f, .y = narrow_box.y + narrow_box.h * 0.5f, .inside = true};
        open_click.actions = {{.x = open_click.x, .y = open_click.y, .button = BTN_LEFT, .press = true},
                              {.x = open_click.x, .y = open_click.y, .button = BTN_LEFT, .press = false}};
        step(open_click, 260.f, 320.f, 0.02);
        step({}, 260.f, 320.f, 0.15);
        const auto *narrow_sub = find_run("1.5x");
        REQUIRE(narrow_sub != nullptr);
        const Rect sub_box = narrow_sub->box;
        FrameInput pick_sub{.x = sub_box.x + 12.f, .y = sub_box.y + sub_box.h * 0.5f, .inside = true};
        pick_sub.actions = {{.x = pick_sub.x, .y = pick_sub.y, .button = BTN_LEFT, .press = true}, {.x = pick_sub.x, .y = pick_sub.y, .button = BTN_LEFT, .press = false}};
        step(pick_sub, 260.f, 320.f, 0.02);
        CHECK(chosen == "1.5x");
        CHECK_FALSE(ui.menu_open());
    }
}

TEST_CASE("confirm dialog keyboard focus ring gating and critically-damped wheel scroll spring") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    Painter painter(shaper, fonts);
    painter.record(true);
    std::string theme_errors;
    Theme theme = Theme::from(Config{}, theme_errors);
    theme.motion = 1.f;
    Ui ui;
    double now = 1.0;

    auto count_focus_rings = [&] {
        int rings = 0;
        for (const auto &p : painter.prims()) {
            if (p.info[0] == std::to_underlying(gfx::Kind::rect) && p.color[3] == 0.f && std::abs(p.params[0] - 1.5f) < 0.1f) {
                ++rings;
            }
        }
        return rings;
    };

    // 1. Confirm dialog draws :focus-visible ring only after Tab/Left/Right, never on open or mouse press.
    bool confirmed = false;
    auto open_confirm = [&] {
        confirmed = false;
        ui.confirm("Delete playlist?", "Are you sure you want to permanently delete this playlist?", "Delete", "trash", [&] {
            confirmed = true;
        });
    };
    open_confirm();
    {
        FrameInput in{};
        now += 0.3;
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, 640.f, 480.f, now, in);
        ui.end();
    }
    REQUIRE(ui.modal_open());
    CHECK(count_focus_rings() == 0);

    // Tab focuses Cancel (showing 1.5px ring); Return cancels without running on_confirm.
    {
        FrameInput in{};
        in.keys = {key(XKB_KEY_Tab)};
        now += 0.016;
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, 640.f, 480.f, now, in);
        ui.end();
    }
    CHECK(count_focus_rings() == 1);
    {
        FrameInput in{};
        in.keys = {key(XKB_KEY_Return)};
        now += 0.016;
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, 640.f, 480.f, now, in);
        ui.end();
    }
    CHECK_FALSE(ui.modal_open());
    CHECK_FALSE(confirmed);

    // Reopen: Tab -> Cancel, Right -> Delete, mouse press inside panel clears ring, Left + Right restores Delete, Return confirms.
    open_confirm();
    {
        FrameInput in{};
        in.keys = {key(XKB_KEY_Tab), key(XKB_KEY_Right)};
        now += 0.3;
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, 640.f, 480.f, now, in);
        ui.end();
    }
    CHECK(count_focus_rings() == 1);
    {
        FrameInput press{.x = 320.f, .y = 240.f, .inside = true, .left_down = true};
        press.actions = {{.x = 320.f, .y = 240.f, .button = BTN_LEFT, .press = true}};
        now += 0.016;
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, 640.f, 480.f, now, press);
        ui.end();
    }
    CHECK(count_focus_rings() == 0);
    {
        FrameInput confirm_keys{};
        confirm_keys.keys = {key(XKB_KEY_Right), key(XKB_KEY_Return)};
        now += 0.016;
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, 640.f, 480.f, now, confirm_keys);
        ui.end();
    }
    CHECK_FALSE(ui.modal_open());
    CHECK(confirmed);

    // 2. Wheel scroll critically-damped spring accelerates smoothly from zero velocity without overshoot.
    Ui scroll_ui;
    double t = 1.0;
    auto scroll_frame = [&](float wheel_dy, double dt) {
        t += dt;
        FrameInput in{.x = 50.f, .y = 50.f, .inside = true, .scroll_y = wheel_dy, .wheel = wheel_dy != 0.f};
        painter.begin(1.f, 0.f, 0.f);
        scroll_ui.begin(painter, theme, 200.f, 200.f, t, in);
        const float off = scroll_ui.begin_scroll(scroll_ui.id("list"), {0.f, 0.f, 200.f, 200.f}, 2000.f);
        scroll_ui.end_scroll();
        scroll_ui.end();
        return off;
    };
    const float f1 = scroll_frame(240.f, 0.016);
    const float f2 = scroll_frame(0.f, 0.016);
    CHECK(f1 > 0.f);
    CHECK(f2 - f1 > f1); // smooth C1 acceleration from rest, rather than frame-1 exponential velocity spike
    float prev_off = f2;
    for (int i = 0; i < 40; ++i) {
        const float cur = scroll_frame(0.f, 0.016);
        CHECK(cur >= prev_off - 1e-4f);
        CHECK(cur <= 240.f + 1e-4f);
        prev_off = cur;
    }
    CHECK(prev_off == doctest::Approx(240.f));
}

TEST_CASE("tooltips refresh text in place, honour immediate mode, and keyed toasts replace without stacking") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    Painter painter(shaper, fonts);
    painter.record(true);
    std::string theme_errors;
    Theme theme = Theme::from(Config{}, theme_errors);
    theme.motion = 0.f;
    Ui ui;
    double now = 1.0;

    auto drew_text = [&](std::string_view s) {
        return std::ranges::any_of(painter.runs(), [&](const Painter::Run &r) {
            return !r.icon && r.text == s && r.alpha > 0.5f;
        });
    };
    auto count_text = [&](std::string_view s) {
        return std::ranges::count_if(painter.runs(), [&](const Painter::Run &r) {
            return !r.icon && r.text == s && r.alpha > 0.5f;
        });
    };

    const Rect btn{100.f, 200.f, 32.f, 32.f};
    auto tip_frame = [&](Id id, std::string_view text, bool immediate, double dt) {
        now += dt;
        FrameInput in{.x = btn.x + 16.f, .y = btn.y + 16.f, .inside = true};
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, 640.f, 480.f, now, in);
        if (!text.empty()) {
            ui.tooltip(id, btn, text, immediate);
        }
        ui.end();
    };

    // 1. Live text update on the same hovered id (e.g. play mode, mute, sleep countdown).
    const Id mode_id = ui.id("mode");
    tip_frame(mode_id, "Repeat all", false, 0.016);
    CHECK_FALSE(drew_text("Repeat all"));
    tip_frame(mode_id, "Repeat all", false, 0.65);
    CHECK(drew_text("Repeat all"));
    tip_frame(mode_id, "Repeat one", false, 0.016);
    CHECK(drew_text("Repeat one"));
    CHECK_FALSE(drew_text("Repeat all"));

    // 2. Immediate mode bypasses the 0.6s hover delay on a fresh widget.
    tip_frame(0, {}, false, 1.0); // let previous tooltip clear and cool down past 0.4s
    const Id fresh_id = ui.id("fresh-mode");
    tip_frame(fresh_id, "Shuffle", true, 0.016);
    CHECK(drew_text("Shuffle"));

    // 3. Keyed toasts replace in place without stacking or evicting unrelated toasts, and duplicate unkeyed toasts dedupe.
    ui.toast("Network error", "circle-alert", true);
    ui.replace_toast("sleep", "Sleep timer set for 15 min", "clock");
    ui.replace_toast("sleep", "Sleep timer set for 30 min", "clock");
    ui.replace_toast("sleep", "Sleep timer cancelled", "clock");
    ui.toast("Copied to clipboard", "copy");
    ui.toast("Copied to clipboard", "copy");
    tip_frame(0, {}, false, 0.016);
    CHECK(drew_text("Network error"));
    CHECK(drew_text("Sleep timer cancelled"));
    CHECK_FALSE(drew_text("Sleep timer set for 15 min"));
    CHECK_FALSE(drew_text("Sleep timer set for 30 min"));
    CHECK(count_text("Copied to clipboard") == 1);

    // 4. An open menu hides the tip of the button it came from, which would cover its first items.
    tip_frame(fresh_id, "Shuffle", true, 1.0);
    CHECK(drew_text("Shuffle"));
    std::vector<MenuItem> items;
    items.push_back({.label = "Save queue", .action = [] {}});
    ui.open_menu(btn.x, btn.bottom(), std::move(items));
    tip_frame(fresh_id, "Shuffle", false, 0.2);
    tip_frame(fresh_id, "Shuffle", false, 0.2);
    CHECK(drew_text("Save queue"));
    CHECK_FALSE(drew_text("Shuffle"));
}

TEST_CASE("same-frame button click keeps focus granted to a newly opened modal editor while outside press still blurs") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    Painter painter(shaper, fonts);
    std::string theme_errors;
    Theme theme = Theme::from(Config{}, theme_errors);
    Ui ui;
    double now = 1.0;

    std::string name;
    bool focus_pending = false;
    Id field_id = 0, scroll_id = 0;
    const Rect trigger{40.f, 40.f, 26.f, 26.f};

    auto frame = [&](FrameInput &in) {
        now += 0.016;
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, 640.f, 480.f, now, in);
        if (ui.icon_button(ui.id("new-local-playlist"), trigger, "plus", 15, false, "New local playlist")) {
            name.clear();
            focus_pending = true;
            ui.open_modal(400.f, 220.f, [&](Ui &u, Rect r) {
                field_id = u.id("local-playlist-name");
                if (std::exchange(focus_pending, false)) {
                    u.focus = field_id;
                }
                scroll_id = u.id("playlist-editor");
                const float off = u.begin_scroll(scroll_id, r, 900);
                u.text_box(field_id, {r.x, r.y + 66.f - off, r.w, 38.f}, name, "Playlist name");
                u.end_scroll();
            });
        }
        ui.end();
    };

    // Quick click: press and release arrive in the same frame; modal editor must retain focus.
    {
        FrameInput in{.x = trigger.x + 13.f, .y = trigger.y + 13.f, .inside = true};
        in.actions.push_back({.x = in.x, .y = in.y, .button = BTN_LEFT, .press = true});
        in.actions.push_back({.x = in.x, .y = in.y, .button = BTN_LEFT, .press = false});
        frame(in);
    }
    REQUIRE(ui.modal_open());
    REQUIRE(field_id != 0);
    CHECK(ui.focus == field_id);

    // Subsequent text commit lands in the editor without requiring a second click.
    {
        FrameInput in{};
        in.commit = "Quick playlist";
        frame(in);
    }
    CHECK(name == "Quick playlist");
    CHECK(ui.focus == field_id);

    theme.motion = 0;
    auto press = [&](uint32_t sym) {
        FrameInput in{.keys = {key(sym)}};
        frame(in);
        return ui.scroll_offset(scroll_id);
    };
    // End belongs to the editor until the focus moves out.
    CHECK(press(XKB_KEY_End) == 0);

    // Clicking empty space inside the modal panel still blurs the previously focused text box.
    {
        FrameInput in{.x = 320.f, .y = 160.f, .inside = true};
        in.actions.push_back({.x = in.x, .y = in.y, .button = BTN_LEFT, .press = true});
        in.actions.push_back({.x = in.x, .y = in.y, .button = BTN_LEFT, .press = false});
        frame(in);
    }
    CHECK(ui.modal_open());
    CHECK(ui.focus == 0);
    const float page = press(XKB_KEY_Page_Down);
    CHECK(page > 0);
    CHECK(press(XKB_KEY_End) > page);
    CHECK(press(XKB_KEY_Home) == 0);
}

TEST_CASE("skeletons share one window-space shimmer band invariant to origin and scale") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    Painter painter(shaper, fonts);
    std::string theme_errors;
    Theme theme = Theme::from(Config{}, theme_errors);
    Ui ui;
    FrameInput input;

    auto draw_pair = [&](float scale, float ox, float oy, double now) {
        painter.begin(scale, ox, oy);
        ui.begin(painter, theme, 1000.f, 600.f, now, input);
        ui.skeleton({40.f, 60.f, 160.f, 160.f}, 10.f);
        ui.skeleton({420.f, 300.f, 320.f, 12.f}, 6.f);
        ui.end();
        return std::vector<gfx::Prim>(painter.prims().begin(), painter.prims().end());
    };

    const auto at_t0 = draw_pair(1.f, 0.f, 0.f, 0.4);
    REQUIRE(at_t0.size() == 2);
    CHECK(ui.animating());
    CHECK(at_t0[0].info[0] == static_cast<uint32_t>(gfx::Kind::rect));
    CHECK((at_t0[0].info[2] & gfx::flag_shimmer) != 0u);
    CHECK(at_t0[0].info[2] == at_t0[1].info[2]);
    // Both skeletons emit identical band parameters despite different positions and sizes.
    CHECK(at_t0[0].params == at_t0[1].params);

    // Advancing time moves the shared band across the window.
    const auto at_t1 = draw_pair(1.f, 0.f, 0.f, 0.7);
    REQUIRE(at_t1.size() == 2);
    CHECK(at_t1[0].params == at_t1[1].params);
    CHECK(at_t1[0].params[2] > at_t0[0].params[2]);

    // Evaluating the shader coordinate at the same logical point stays invariant under CSD origin offset and DPI scale.
    const auto scaled = draw_pair(1.5f, 24.f, 18.f, 0.4);
    REQUIRE(scaled.size() == 2);
    auto band_coord = [](const gfx::Prim &p, float lx, float ly, float scale, float ox, float oy) {
        const float vx = (lx + ox) * scale, vy = (ly + oy) * scale;
        return vx * p.params[0] + vy * p.params[1] - p.params[2];
    };
    CHECK(band_coord(scaled[0], 500.f, 310.f, 1.5f, 24.f, 18.f) == doctest::Approx(band_coord(at_t0[0], 500.f, 310.f, 1.f, 0.f, 0.f)));

    // Reduced motion draws static rects without requesting continuous frames.
    theme.motion = 0.f;
    const auto still = draw_pair(1.f, 0.f, 0.f, 0.4);
    REQUIRE(still.size() == 2);
    CHECK_FALSE(ui.animating());
    CHECK((still[0].info[2] & gfx::flag_shimmer) == 0u);
    CHECK(still[0].color == still[1].color);
}

TEST_CASE("open_menu resets scroll from nested ID scopes, shadow clamps corner radius, and text controls handle RTL, soft-wrap selection, and IME clear") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    Painter painter(shaper, fonts);
    painter.record(true);
    std::string theme_errors;
    Theme theme = Theme::from(Config{}, theme_errors);
    theme.motion = 0.f;
    Ui ui;
    double now = 1.0;

    // 1. Reopening a tall menu from a nested push_id() scope resets the root menu-scroll offset.
    {
        auto make_tall = [] {
            std::vector<MenuItem> items;
            for (int i = 0; i < 14; ++i) {
                items.push_back({"music", "Item " + std::to_string(i), [] {}});
            }
            return items;
        };
        auto step_menu = [&](FrameInput in) {
            now += 0.1;
            painter.begin(1.f, 0.f, 0.f);
            ui.begin(painter, theme, 360.f, 180.f, now, in);
            ui.end();
        };
        ui.open_menu(40.f, 20.f, make_tall());
        step_menu({});
        step_menu({.keys = {key(XKB_KEY_End)}});
        REQUIRE(ui.scroll_offset(ui.id("menu-scroll")) > 100.f);

        ui.push_id(ui.id("nested-row"));
        ui.open_menu(40.f, 20.f, make_tall());
        ui.pop_id();
        step_menu({});
        CHECK(ui.scroll_offset(ui.id("menu-scroll")) == doctest::Approx(0.f));
        CHECK(std::ranges::any_of(painter.runs(), [](const Painter::Run &r) {
            return !r.icon && r.text == "Item 0";
        }));
        step_menu({.keys = {key(XKB_KEY_Escape)}});
        CHECK_FALSE(ui.menu_open());
    }

    // 2. Painter::shadow clamps radii to min(half_size.x, half_size.y) in buffer pixels.
    {
        painter.begin(2.f, 0.f, 0.f);
        painter.shadow({10.f, 20.f, 74.f, 30.f}, 24.f, 18.f, {0.f, 0.f, 0.f, 0.6f});
        REQUIRE(painter.prims().size() == 1);
        CHECK(painter.prims()[0].radii[0] == doctest::Approx(30.f));
    }

    // 3. Clearing a text_box clears active IME preedit along with the committed text.
    {
        std::string text = "hello";
        const Rect box{0.f, 0.f, 220.f, 36.f};
        const Id field = ui.id("ime-box");
        auto run_box = [&](FrameInput in) {
            now += 0.1;
            painter.begin(1.f, 0.f, 0.f);
            ui.begin(painter, theme, 300.f, 100.f, now, in);
            ui.text_box(field, box, text, "Placeholder");
            ui.end();
        };
        ui.focus = field;
        FrameInput compose;
        compose.preedit = "nihao";
        compose.preedit_cursor = 5;
        run_box(std::move(compose));
        auto has_preedit_underline = [&] {
            return std::ranges::any_of(painter.prims(), [](const gfx::Prim &p) {
                return p.info[0] == std::to_underlying(gfx::Kind::rect) && std::abs(p.rect[3] - 1.f) < 0.01f && p.rect[2] > 5.f;
            });
        };
        REQUIRE(has_preedit_underline());

        const float cx = box.right() - box.h * 0.5f, cy = box.y + box.h * 0.5f;
        FrameInput click_clear{.x = cx, .y = cy, .inside = true};
        click_clear.actions = {{.x = cx, .y = cy, .button = BTN_LEFT, .press = true}, {.x = cx, .y = cy, .button = BTN_LEFT, .press = false}};
        run_box(std::move(click_clear));
        CHECK(text.empty());
        CHECK_FALSE(has_preedit_underline());
        CHECK(std::ranges::any_of(painter.runs(), [](const Painter::Run &r) {
            return !r.icon && r.text == "Placeholder";
        }));
    }

    // 4. text_area does not paint a phantom selection bar on the line above a soft-wrapped selection, while hard newlines still highlight.
    {
        const float body_sz = theme.fs(type::body);
        const float line_h = std::round(body_sz * 1.55f);
        const float wrap_w = std::ceil(painter.measure("alpha ", {.size = body_sz})) + 4.f;
        const Rect area{0.f, 0.f, wrap_w, line_h * 3.f};

        auto selection_ys = [&](std::string &text, Id field, float click_x0, float click_y0, float click_x1, float click_y1) {
            ui.copy.reset();
            FrameInput in{.x = click_x1, .y = click_y1, .inside = true};
            in.actions = {{.x = click_x0, .y = click_y0, .button = BTN_LEFT, .press = true}, {.x = click_x1, .y = click_y1, .button = BTN_LEFT, .press = false}};
            in.keys = {key(XKB_KEY_c, wl::mod_ctrl)};
            now += 0.1;
            painter.begin(1.f, 0.f, 0.f);
            ui.begin(painter, theme, 300.f, 200.f, now, in);
            ui.text_area(field, area, text, "", false);
            ui.end();
            std::vector<float> ys;
            for (const auto &p : painter.prims()) {
                if (p.info[0] == std::to_underlying(gfx::Kind::rect) && std::abs(p.rect[3] - line_h) < 0.5f && p.rect[2] > 2.f) {
                    ys.push_back(p.rect[1]);
                }
            }
            return ys;
        };

        std::string wrapped = "alpha beta";
        const auto soft_ys = selection_ys(wrapped, ui.id("soft-area"), 1.f, line_h + 4.f, wrap_w - 2.f, line_h + 4.f);
        CHECK(ui.copy == "beta");
        REQUIRE(soft_ys.size() == 1);
        CHECK(soft_ys[0] == doctest::Approx(line_h));

        std::string hard = "alpha\nbeta";
        const auto hard_ys = selection_ys(hard, ui.id("hard-area"), wrap_w - 2.f, 4.f, wrap_w - 2.f, line_h + 4.f);
        CHECK(ui.copy == "\nbeta");
        REQUIRE(hard_ys.size() == 2);
        CHECK(hard_ys[0] == doctest::Approx(0.f));
        CHECK(hard_ys[1] == doctest::Approx(line_h));
    }

    // 5. RTL pointer hit-testing and multiline Up/Down respect visual right-to-left cluster order.
    {
        const std::string rtl = "שלום";
        const auto &sh = shaper.shape(rtl);
        if (sh.glyphs.size() >= 2 && sh.glyphs.front().cluster > sh.glyphs.back().cluster) {
            const float label_sz = theme.fs(type::label);
            const Rect box{0.f, 0.f, 240.f, 36.f};
            const float inner_x = 14.f;
            const float right_edge = inner_x + sh.width * label_sz + 4.f;
            auto click_and_commit = [&](std::string &text, Id field, float px, std::string_view add) {
                FrameInput in{.x = px, .y = 18.f, .inside = true};
                in.actions = {{.x = px, .y = 18.f, .button = BTN_LEFT, .press = true}, {.x = px, .y = 18.f, .button = BTN_LEFT, .press = false}};
                in.commit = std::string(add);
                now += 0.1;
                painter.begin(1.f, 0.f, 0.f);
                ui.begin(painter, theme, 300.f, 100.f, now, in);
                ui.text_box(field, box, text, "");
                ui.end();
            };

            std::string left_click = rtl;
            click_and_commit(left_click, ui.id("rtl-left"), inner_x, "!");
            CHECK(left_click == rtl + "!");

            std::string right_click = rtl;
            click_and_commit(right_click, ui.id("rtl-right"), right_edge, "!");
            CHECK(right_click == "!" + rtl);

            // Multiline Down from visual left edge of line 0 lands at logical end of line 1.
            std::string multi = rtl + "\n" + rtl;
            const Id area_id = ui.id("rtl-area");
            const Rect area{0.f, 0.f, 240.f, 100.f};
            FrameInput in{.x = 0.5f, .y = 6.f, .inside = true};
            in.actions = {{.x = 0.5f, .y = 6.f, .button = BTN_LEFT, .press = true}, {.x = 0.5f, .y = 6.f, .button = BTN_LEFT, .press = false}};
            in.keys = {key(XKB_KEY_Down)};
            now += 0.1;
            painter.begin(1.f, 0.f, 0.f);
            ui.begin(painter, theme, 300.f, 120.f, now, in);
            ui.text_area(area_id, area, multi, "", false);
            ui.end();

            FrameInput commit;
            commit.commit = "!";
            now += 0.1;
            painter.begin(1.f, 0.f, 0.f);
            ui.begin(painter, theme, 300.f, 120.f, now, commit);
            ui.text_area(area_id, area, multi, "", false);
            ui.end();
            CHECK(multi == rtl + "\n" + rtl + "!");
        }
    }
}

TEST_CASE("Ui scroll speed scales wheel, continuous, and text_area scrolling while leaving raw input intact") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    Painter painter(shaper, fonts);
    painter.record(true);
    std::string theme_errors;
    Theme theme = Theme::from(Config{}, theme_errors);
    theme.motion = 0.f;
    Ui ui;
    double now = 1.0;

    // Clamping rejects out-of-range and non-finite multipliers.
    ui.set_scroll_speed(0.1f);
    CHECK(ui.scroll_speed() == doctest::Approx(0.5f));
    ui.set_scroll_speed(9.0f);
    CHECK(ui.scroll_speed() == doctest::Approx(3.0f));
    ui.set_scroll_speed(std::numeric_limits<float>::quiet_NaN());
    CHECK(ui.scroll_speed() == doctest::Approx(1.0f));

    auto scroll_step = [&](Id id, float dy, bool wheel) {
        now += 0.05;
        FrameInput in{.x = 50.f, .y = 50.f, .inside = true, .scroll_y = dy, .wheel = wheel};
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, 200.f, 200.f, now, in);
        CHECK(ui.input().scroll_y == doctest::Approx(dy));
        const float off = ui.begin_scroll(id, {0.f, 0.f, 200.f, 200.f}, 4000.f);
        ui.end_scroll();
        ui.end();
        return off;
    };

    const Id wheel_list = ui.id("wheel-list");
    ui.set_scroll_speed(1.0f);
    CHECK(scroll_step(wheel_list, 100.f, true) == doctest::Approx(100.f));
    ui.set_scroll_speed(2.0f);
    CHECK(scroll_step(wheel_list, 100.f, true) == doctest::Approx(300.f));
    ui.set_scroll_speed(0.5f);
    CHECK(scroll_step(wheel_list, 100.f, true) == doctest::Approx(350.f));

    const Id touch_list = ui.id("touch-list");
    ui.set_scroll_speed(2.5f);
    CHECK(scroll_step(touch_list, 40.f, false) == doctest::Approx(100.f));

    // Multiline text_area scrolling respects scroll_speed proportionally.
    std::string lines;
    for (int i = 0; i < 20; ++i) {
        if (i > 0) {
            lines += '\n';
        }
        lines += "Line" + std::to_string(i);
    }
    const Rect area{0.f, 0.f, 180.f, 80.f};
    auto scroll_area = [&](Id field, float speed, float dy) {
        ui.set_scroll_speed(speed);
        now += 0.05;
        FrameInput in{.x = 20.f, .y = 20.f, .inside = true, .scroll_y = dy, .wheel = true};
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, 240.f, 120.f, now, in);
        ui.text_area(field, area, lines, "", false);
        ui.end();
        for (const auto &r : painter.runs()) {
            if (!r.icon && r.text == "Line4") {
                return r.box.y;
            }
        }
        return -999.f;
    };
    const float y_1x = scroll_area(ui.id("area-1x"), 1.0f, 44.f);
    const float y_2x = scroll_area(ui.id("area-2x"), 2.0f, 44.f);
    REQUIRE(y_1x > -900.f);
    REQUIRE(y_2x > -900.f);
    CHECK(y_1x - y_2x == doctest::Approx(44.f));
}

TEST_CASE("select owner_id toggles menu cleanly, menu detail aligns right, fader snaps zero, and take_wheel isolates scroll") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    Painter painter(shaper, fonts);
    painter.record(true);
    std::string theme_errors;
    Theme theme = Theme::from(Config{}, theme_errors);
    theme.motion = 0.f;
    Ui ui;
    double now = 1.0;

    auto frame = [&](float w, float h, FrameInput in, auto &&body) {
        now += 0.05;
        painter.begin(1.f, 0.f, 0.f);
        ui.begin(painter, theme, w, h, now, in);
        body();
        ui.end();
    };

    // 1. Ui::select with owner_id shows accent border while open, renders detail right-aligned, and re-clicking closes without reopening.
    const Rect pill{20.f, 20.f, 140.f, 34.f};
    auto draw_select = [&](FrameInput in) {
        frame(420.f, 320.f, in, [&] {
            const Id pid = ui.id("quality-select");
            if (ui.select(pid, pill, "Master")) {
                std::vector<MenuItem> items;
                items.push_back({.label = "Lossless", .action = [] {}, .checked = false, .detail = "FLAC 16-bit"});
                items.push_back({.label = "Master", .action = [] {}, .checked = true, .detail = "24-bit / 192 kHz"});
                ui.open_menu(pill.right(), pill.bottom() + 6.f, std::move(items), true, pid);
            }
        });
    };
    auto has_pill_border = [&] {
        return std::ranges::any_of(painter.prims(), [&](const gfx::Prim &pr) {
            return pr.info[0] == std::to_underlying(gfx::Kind::rect) && std::abs(pr.rect[0] - pill.x) < 2.f && std::abs(pr.rect[1] - pill.y) < 2.f && pr.params[0] > 0.f;
        });
    };
    draw_select({});
    CHECK_FALSE(ui.menu_open());
    CHECK_FALSE(has_pill_border());

    FrameInput click_pill{.x = pill.x + 20.f, .y = pill.y + 17.f, .inside = true};
    click_pill.actions = {{.x = click_pill.x, .y = click_pill.y, .button = BTN_LEFT, .press = true}, {.x = click_pill.x, .y = click_pill.y, .button = BTN_LEFT, .press = false}};
    draw_select(click_pill);
    draw_select({});
    CHECK(ui.menu_open_for(ui.id("quality-select")));
    CHECK(has_pill_border());
    const auto find_run = [&](std::string_view s, float min_y = 0.f) -> const Painter::Run * {
        for (const auto &r : painter.runs()) {
            if (!r.icon && r.text == s && r.box.y >= min_y) {
                return &r;
            }
        }
        return nullptr;
    };
    const auto *master_lbl = find_run("Master", pill.bottom()), *master_spec = find_run("24-bit / 192 kHz");
    REQUIRE(master_lbl != nullptr);
    REQUIRE(master_spec != nullptr);
    CHECK(master_spec->box.x > master_lbl->box.right());

    draw_select(click_pill);
    draw_select({});
    CHECK_FALSE(ui.menu_open());
    CHECK_FALSE(has_pill_border());

    // 2. Tactile fader: zero magnetic snap holds center cleanly, and double-click reset ignores subsequent hold/release coordinates.
    const Rect track{40.f, 100.f, 210.f, 24.f}; // cap_half = 5 -> travel [45, 245], center = 145
    float fval = 0.8f;
    bool was_reset = false;
    auto step_fader = [&](FrameInput in) {
        frame(320.f, 200.f, in, [&] {
            ui.fader(ui.id("preamp"), track, fval, 0.5f, 0.03f, 0.5f, &was_reset);
        });
    };
    step_fader({.x = 149.f, .y = 112.f, .inside = true, .left_down = true, .actions = {{.x = 149.f, .y = 112.f, .button = BTN_LEFT, .press = true}}});
    CHECK(fval == doctest::Approx(0.5f));
    step_fader({.x = 225.f, .y = 112.f, .inside = true, .left_down = true});
    CHECK(fval > 0.85f);
    FrameInput rel_in{.x = 225.f, .y = 112.f, .inside = true, .actions = {{.x = 225.f, .y = 112.f, .button = BTN_LEFT, .press = false}}};
    step_fader(rel_in);

    step_fader({.x = 225.f, .y = 112.f, .inside = true, .left_down = true, .actions = {{.x = 225.f, .y = 112.f, .button = BTN_LEFT, .press = true, .double_click = true}}});
    CHECK(was_reset);
    CHECK(fval == doctest::Approx(0.5f));
    step_fader({.x = 225.f, .y = 112.f, .inside = true, .left_down = true});
    step_fader(rel_in);
    CHECK(fval == doctest::Approx(0.5f));

    // 3. Ui::take_wheel isolates a hovered child control from an enclosing scroll viewport.
    const Rect vp{0.f, 0.f, 300.f, 200.f}, child{180.f, 40.f, 100.f, 34.f};
    const Id scroll_id = ui.id("wheel-parent");
    float last_child_dy = 0.f, last_off = 0.f;
    auto step_scroll_child = [&](FrameInput in) {
        frame(300.f, 200.f, in, [&] {
            last_off = ui.begin_scroll(scroll_id, vp, 1200.f);
            last_child_dy = ui.take_wheel(child);
            ui.end_scroll();
        });
    };
    step_scroll_child({});
    step_scroll_child({.x = 220.f, .y = 55.f, .inside = true, .scroll_y = 48.f, .wheel = true});
    CHECK(last_child_dy == doctest::Approx(48.f));
    CHECK(last_off == doctest::Approx(0.f));
    step_scroll_child({.x = 40.f, .y = 55.f, .inside = true, .scroll_y = 96.f, .wheel = true});
    CHECK(last_child_dy == doctest::Approx(0.f));
    CHECK(last_off == doctest::Approx(96.f));
}
