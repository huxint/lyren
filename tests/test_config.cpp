#include <doctest/doctest.h>
#include <cmath>
#include <fstream>
#include <limits>
#include "temp_dir.hpp"

#include "sys/config.hpp"
#include "ui/theme.hpp"

using namespace lyren;

TEST_CASE("embedded default config parses to the built-in defaults") {
    auto c = parse_config(default_config_text());
    REQUIRE(c.has_value());
    Config d;
    CHECK(c->interface.language == d.interface.language);
    CHECK(c->interface.scroll_speed == doctest::Approx(d.interface.scroll_speed));
    CHECK(c->interface.close_to_background == d.interface.close_to_background);
    CHECK(c->interface.check_updates == d.interface.check_updates);
    CHECK(c->shortcuts == d.shortcuts);
    CHECK(c->render.max_fps == d.render.max_fps);
    CHECK(c->playback.quality == d.playback.quality);
    CHECK(c->playback.trial == d.playback.trial);
    CHECK(c->playback.lyric_fallback == d.playback.lyric_fallback);
    CHECK(c->playback.output_device == d.playback.output_device);
    CHECK(c->playback.exclusive == d.playback.exclusive);
    CHECK(c->playback.rate_passthrough == d.playback.rate_passthrough);
    CHECK(c->playback.crossfade == d.playback.crossfade);
    CHECK(c->playback.eq == d.playback.eq);
    CHECK(c->theme.dark_scheme == d.theme.dark_scheme);
    CHECK(c->theme.light_scheme == d.theme.light_scheme);
    CHECK(c->theme.fonts == d.theme.fonts);
    CHECK(c->theme.colors.bg == d.theme.colors.bg);
    CHECK(c->desktop_lyrics.outline == d.desktop_lyrics.outline);
    CHECK(c->desktop_lyrics.opacity == doctest::Approx(d.desktop_lyrics.opacity));
    CHECK(c->local == d.local);
}

TEST_CASE("config errors carry the line number and reject unknown keys") {
    auto bad_enum = parse_config("[theme]\nmode = \"murk\"\n");
    REQUIRE_FALSE(bad_enum.has_value());
    CHECK(bad_enum.error().starts_with("2:"));
    auto unknown = parse_config("[theme]\nfont_size = 14\nradus = 3\n");
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().starts_with("3:"));
}

TEST_CASE("theme colours") {
    CHECK(ui::parse_color("#ff0000")->r == doctest::Approx(1));
    CHECK(ui::parse_color("#00000080")->a == doctest::Approx(128 / 255.f));
    CHECK(ui::parse_color("#fff")->g == doctest::Approx(1));
    CHECK_FALSE(ui::parse_color("ff0000"));
    CHECK_FALSE(ui::parse_color("#12345"));
    CHECK_FALSE(ui::parse_color("#zzzzzz"));

    Config c;
    c.theme.colors.bg = "#000000";
    c.theme.colors.text = "nope";
    std::string errors;
    auto theme = ui::Theme::from(c, errors);
    CHECK(theme.bg.r == 0);
    CHECK(errors.find("theme.colors.text") != std::string::npos);
}

TEST_CASE("settings are written into the config text in place") {
    const std::string text = "# top\n[playback]\n# trial\ntrial = \"skip\"\ncrossfade = 0\n\n[theme]\nfont_size = 14\n";
    CHECK(set_config_value(text, "playback", "trial", "\"play\"") == "# top\n[playback]\n# trial\ntrial = \"play\"\ncrossfade = 0\n\n[theme]\nfont_size = 14\n");
    // A missing key follows the last setting of its section, and a longer key is not mistaken for it.
    CHECK(set_config_value(text, "playback", "normalize", "true") == "# top\n[playback]\n# trial\ntrial = \"skip\"\ncrossfade = 0\nnormalize = true\n\n[theme]\nfont_size = 14\n");
    CHECK(set_config_value(text, "theme", "font", "\"x\"") == text + "font = \"x\"\n");
    CHECK(set_config_value(text, "desktop_lyrics", "font_size", "36") == text + "\n[desktop_lyrics]\nfont_size = 36\n");
    const auto repaired = parse_config(set_config_value("[theme]\nfont_size =   \n", "theme", "font_size", "16"));
    REQUIRE(repaired);
    CHECK(repaired->theme.font_size == 16);

    std::string d(default_config_text());
    d = set_config_value(d, "playback", "quality", "\"lossless\"");
    d = set_config_value(d, "playback", "trial", "\"play\"");
    d = set_config_value(d, "playback", "normalize", "true");
    d = set_config_value(d, "playback", "output_device", "\"alsa_output.usb-dac\"");
    d = set_config_value(d, "playback", "exclusive", "true");
    d = set_config_value(d, "playback", "rate_passthrough", "true");
    d = set_config_value(d, "playback", "crossfade", "4");
    d = set_config_value(d, "playback.eq", "enabled", "true");
    d = set_config_value(d, "playback.eq", "preset", "\"bass\"");
    d = set_config_value(d, "playback.eq", "preamp", "-2.5");
    d = set_config_value(d, "playback.eq", "bands", "[5.0, 4.0, 3.0, 1.5, 0.0, 0.0, 0.0, 0.0, 0.5, 1.0]");
    d = set_config_value(d, "theme", "mode", "\"system\"");
    d = set_config_value(d, "theme", "dark_scheme", "\"mocha\"");
    d = set_config_value(d, "theme", "light_scheme", "\"ivory\"");
    d = set_config_value(d, "theme", "accent", "\"neutral\"");
    d = set_config_value(d, "theme.fonts", "latin", "\"Inter\"");
    d = set_config_value(d, "theme.fonts", "cjk", "\"Noto Sans CJK SC\"");
    d = set_config_value(d, "theme.fonts", "numeric", "\"JetBrains Mono\"");
    d = set_config_value(d, "theme.fonts", "lyrics", "\"Noto Serif CJK SC\"");
    d = set_config_value(d, "desktop_lyrics", "font_size", "36");
    d = set_config_value(d, "desktop_lyrics", "lines", "1");
    d = set_config_value(d, "desktop_lyrics", "align", "\"left\"");
    d = set_config_value(d, "desktop_lyrics", "auto_hide", "true");
    d = set_config_value(d, "desktop_lyrics.island", "translation", "true");
    d = set_config_value(d, "local", "folders", "[\"/music/a\", \"/music/b\"]");
    d = set_config_value(d, "local", "album_group", "\"folder\"");
    d = set_config_value(d, "local", "album_sort", "\"date\"");
    d = set_config_value(d, "interface", "scroll_speed", "2.00");
    d = set_config_value(d, "interface", "check_updates", "false");
    d = set_config_value(d, "shortcuts", "single_key", "false");
    d = set_config_value(d, "shortcuts", "mute", "\"Ctrl+Shift+M\"");
    d = set_config_value(d, "shortcuts", "queue", "\"\"");
    auto c = parse_config(d);
    REQUIRE(c.has_value());
    CHECK(c->interface.scroll_speed == doctest::Approx(2.0));
    CHECK_FALSE(c->interface.check_updates);
    CHECK_FALSE(c->shortcuts.single_key);
    CHECK(c->shortcuts.mute == "Ctrl+Shift+M");
    CHECK(c->shortcuts.queue.empty());
    CHECK(c->playback.quality == Quality::lossless);
    CHECK(c->playback.trial == TrialMode::play);
    CHECK(c->playback.normalize);
    CHECK(c->playback.output_device == "alsa_output.usb-dac");
    CHECK(c->playback.exclusive);
    CHECK(c->playback.rate_passthrough);
    CHECK(c->playback.crossfade == 4);
    CHECK(c->playback.eq.enabled);
    CHECK(c->playback.eq.preset == "bass");
    CHECK(c->playback.eq.preamp == doctest::Approx(-2.5));
    CHECK(c->playback.eq.bands[0] == doctest::Approx(5.0));
    CHECK(c->playback.eq.bands[9] == doctest::Approx(1.0));
    CHECK(c->theme.mode == ThemeMode::system);
    CHECK(c->theme.dark_scheme == "mocha");
    CHECK(c->theme.light_scheme == "ivory");
    CHECK(c->theme.accent == "neutral");
    CHECK(c->theme.fonts.latin == "Inter");
    CHECK(c->theme.fonts.cjk == "Noto Sans CJK SC");
    CHECK(c->theme.fonts.numeric == "JetBrains Mono");
    CHECK(c->theme.fonts.lyrics == "Noto Serif CJK SC");
    CHECK(c->desktop_lyrics.font_size == 36);
    CHECK(c->desktop_lyrics.lines == 1);
    CHECK(c->desktop_lyrics.align == LyricAlign::left);
    CHECK(c->desktop_lyrics.auto_hide);
    CHECK(c->desktop_lyrics.island.translation);
    CHECK(c->local.folders == std::vector<std::string>{"/music/a", "/music/b"});
    CHECK(c->local.album_group == LocalAlbumGroup::folder);
    CHECK(c->local.album_sort == LocalAlbumSort::date);
    CHECK(d.find("# Match track loudness") != std::string::npos);

    // Inline comments, quoting and whitespace around the value survive.
    CHECK(set_config_value("[playback]\r\n  normalize\t= false  # Match track loudness\r\n", "playback", "normalize", "true") ==
          "[playback]\r\n  normalize\t= true  # Match track loudness\r\n");
    CHECK(set_config_value("[theme]\nfont = 'Font #1'  # Font\n", "theme", "font", "\"sans-serif\"") == "[theme]\nfont = \"sans-serif\"  # Font\n");
    CHECK(set_config_value(R"([theme]
font = "Font \"#1" # Font
)",
                           "theme", "font", "\"sans-serif\"") == "[theme]\nfont = \"sans-serif\" # Font\n");

    CHECK(toml_quote("My Music") == "\"My Music\"");
    CHECK(toml_quote("a\\b\"c\n\r\t") == "\"a\\\\b\\\"c\\n\\r\\t\"");
    CHECK(toml_quote(std::string_view("\x00\x1f \x7f", 4)) == "\"\\u0000\\u001f \\u007f\"");
    const auto quoted_cfg = parse_config("[playback]\noutput_device = " + toml_quote("USB DAC \"Pro\" \\ 晴天") + "\n");
    REQUIRE(quoted_cfg);
    CHECK(quoted_cfg->playback.output_device == "USB DAC \"Pro\" \\ 晴天");
}

TEST_CASE("resetting a color override restores the selected theme") {
    std::string text = "[theme]\nmode = \"light\"\n[theme.colors]\n  bg = \"#000000\" # Custom background\ntext = \"#202733\"\n";
    text = set_config_value(text, "theme.colors", "bg", "");
    CHECK(text == "[theme]\nmode = \"light\"\n[theme.colors]\ntext = \"#202733\"\n");
    auto config = parse_config(text);
    REQUIRE(config.has_value());
    CHECK_FALSE(config->theme.colors.bg.has_value());
    CHECK(config->theme.colors.text == "#202733");
    CHECK(set_config_value(text, "theme.colors", "border", "") == text);
    CHECK(set_config_value(text, "absent", "missing", "") == text);
    CHECK(set_config_value("[theme.colors]\nbg = \"#000\"", "theme.colors", "bg", "") == "[theme.colors]\n");
}

TEST_CASE("save_settings applies a batch of changes in a single write") {
    test::TempDir dir;
    const auto path = dir.path / "config.toml";
    ConfigFile file{.path = path};
    const std::array<SettingChange, 3> batch{{
        {"theme", "font_size", "16"},
        {"theme", "motion", "1.5"},
        {"playback", "normalize", "true"},
    }};
    REQUIRE(save_settings(file, batch).has_value());
    std::ifstream in(path);
    REQUIRE(in.is_open());
    const auto saved = parse_config(std::string{std::istreambuf_iterator<char>(in), {}});
    REQUIRE(saved);
    CHECK(saved->theme.font_size == 16);
    CHECK(saved->theme.motion == 1.5);
    CHECK(saved->playback.normalize);
}

TEST_CASE("color schemes, system polarity, neutral mode, and dual-mode accents maintain contrast") {
    auto contrast = [](ui::Color a, ui::Color b) {
        const float la = a.luminance(), lb = b.luminance();
        return (std::max(la, lb) + 0.05f) / (std::min(la, lb) + 0.05f);
    };

    // System mode picks dark_scheme or light_scheme according to desktop polarity and adapts named & neutral accents.
    Config cfg;
    cfg.theme.mode = ThemeMode::system;
    cfg.theme.dark_scheme = "mocha";
    cfg.theme.light_scheme = "ivory";
    cfg.theme.accent = "amber";
    std::string errors;
    const auto dark_th = ui::Theme::from(cfg, errors, {.system_dark = true});
    const auto light_th = ui::Theme::from(cfg, errors, {.system_dark = false});
    CHECK(errors.empty());
    CHECK(dark_th.dark);
    CHECK(dark_th.bg == ui::parse_color("#13111c"));
    CHECK_FALSE(light_th.dark);
    CHECK(light_th.bg == ui::parse_color("#efeae1"));
    CHECK(light_th.bg.luminance() < light_th.surface.luminance());
    CHECK(light_th.surface.luminance() <= light_th.elevated.luminance());
    CHECK(dark_th.accent != light_th.accent);
    CHECK(light_th.stage_accent == dark_th.accent);

    cfg.theme.accent = "neutral";
    for (bool dark : {true, false}) {
        const auto th = ui::Theme::from(cfg, errors, {.system_dark = dark});
        CHECK(th.neutral_accent);
        CHECK(contrast(th.surface, th.accent) >= 7.0f);
        CHECK(contrast(th.accent, th.on_accent()) >= 7.0f);
        CHECK(contrast(th.stage(th.stage_accent).bg, th.stage_accent) >= 7.0f);
    }

    // Every built-in scheme pairs cleanly with all named accent presets and sampled cover hues, including primary button ink.
    for (const auto &scheme : ui::builtin_schemes()) {
        CAPTURE(scheme.id);
        CHECK(contrast(scheme.bg, scheme.text) >= 7.0f);
        CHECK(contrast(scheme.surface, scheme.text_dim) >= 4.5f);
        Config c;
        c.theme.mode = scheme.dark ? ThemeMode::dark : ThemeMode::light;
        (scheme.dark ? c.theme.dark_scheme : c.theme.light_scheme) = scheme.id;
        for (const auto &preset : ui::accent_presets()) {
            CAPTURE(preset.id);
            c.theme.accent = std::string(preset.id);
            errors.clear();
            const auto th = ui::Theme::from(c, errors);
            CHECK(errors.empty());
            CHECK(contrast(th.surface, th.accent) >= 4.5f);
            CHECK(contrast(th.accent, th.on_accent()) >= 4.5f);
        }
        for (int i = 0; i < 36; ++i) {
            const auto accent = ui::accent_for_hue(static_cast<float>(i) / 36.f, scheme.dark);
            CHECK(contrast(scheme.surface, accent) >= 4.2f);
            CHECK(contrast(accent, ui::Theme{.accent = accent}.on_accent()) >= 4.5f);
        }
    }
}

TEST_CASE("custom theme files load from themes directory while skipping invalid, dangling, and conflicting ones") {
    test::TempDir dir;
    std::ofstream(dir.path / "nord.toml") << "name = \"Nord\"\nmode = \"dark\"\n[colors]\nbg = \"#242933\"\nsurface = \"#2e3440\"\ntext = \"#eceff4\"\n";
    std::ofstream(dir.path / "warm-sand.toml") << "mode = \"light\"\n[colors]\nbg = \"#efe8dc\"\nsurface = \"#faf5ec\"\n";
    std::ofstream(dir.path / "obsidian.toml") << "name = \"Shadow\"\nmode = \"dark\"\n[colors]\nbg = \"#000000\"\n";
    std::ofstream(dir.path / ".hidden.toml") << "name = \"Hidden\"\nmode = \"dark\"\n";
    std::ofstream(dir.path / "broken.toml") << "mode = [unterminated\n";
    std::filesystem::create_symlink(dir.path / "missing-target.toml", dir.path / "a-dangling.toml");

    const auto custom = ui::load_custom_schemes(dir.path);
    REQUIRE(custom.size() == 2);
    CHECK(custom[0].id == "nord");
    CHECK(custom[0].name == "Nord");
    CHECK(custom[0].dark);
    CHECK(custom[1].id == "warm-sand");
    CHECK(custom[1].name == "warm-sand");
    CHECK_FALSE(custom[1].dark);

    Config c;
    c.theme.mode = ThemeMode::dark;
    c.theme.dark_scheme = "nord";
    c.theme.colors.border = "#4c566a";
    std::string errors;
    const auto theme = ui::Theme::from(c, errors, {.custom_schemes = custom});
    CHECK(errors.empty());
    CHECK(theme.bg == ui::parse_color("#242933"));
    CHECK(theme.border == ui::parse_color("#4c566a"));
    CHECK(theme.danger == ui::parse_color("#ef5b60"));
}

TEST_CASE("subsonic servers round-trip in TOML while preserving comments and generating unique slugs") {
    std::string base = "# User header comment\n[interface]\nlanguage = \"en\"\n\n[shortcuts]\nplay_pause = \"Space\"\n";
    const std::vector<Config::SubsonicServer> servers{
        {.id = "home", .name = "Home NAS", .url = "https://nas.local:4533", .username = "alice"},
        {.id = "work", .name = "Work", .url = "http://127.0.0.1:4533"},
    };
    const std::string with_two = set_subsonic_servers(base, servers);
    CHECK(with_two.contains("# User header comment"));
    CHECK(with_two.contains("play_pause = \"Space\""));
    auto parsed = parse_config(with_two);
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->subsonic.size() == 2);
    CHECK(parsed->subsonic == servers);

    // Replacing servers removes old [[subsonic]] blocks without duplicating or corrupting other sections.
    const std::vector<Config::SubsonicServer> one{servers[1]};
    const std::string with_one = set_subsonic_servers(with_two, one);
    auto parsed_one = parse_config(with_one);
    REQUIRE(parsed_one.has_value());
    CHECK(parsed_one->subsonic == one);
    CHECK(parsed_one->interface.language == Language::en);

    // Removing all servers leaves clean config without [[subsonic]].
    const std::string cleared = set_subsonic_servers(with_one, {});
    CHECK_FALSE(cleared.contains("[[subsonic]]"));
    auto parsed_none = parse_config(cleared);
    REQUIRE(parsed_none.has_value());
    CHECK(parsed_none->subsonic.empty());

    // Slug generation handles collisions and non-ASCII names cleanly.
    CHECK(make_subsonic_id("Home", "https://music.example.com", servers) == "home-2");
    CHECK(make_subsonic_id("中文服务器", "https://navidrome.example.com:4533", servers) == "navidrome-example-com");
    CHECK(make_subsonic_id("", "", {}) == "server");
}

TEST_CASE("interface scroll_speed parses and clamps to [0.5, 3.0]") {
    auto valid = parse_config("[interface]\nscroll_speed = 1.75\n");
    REQUIRE(valid.has_value());
    CHECK(valid->interface.scroll_speed == doctest::Approx(1.75));

    auto low = parse_config("[interface]\nscroll_speed = 0.1\n");
    REQUIRE(low.has_value());
    CHECK(low->interface.scroll_speed == doctest::Approx(min_scroll_speed));

    auto high = parse_config("[interface]\nscroll_speed = 8.0\n");
    REQUIRE(high.has_value());
    CHECK(high->interface.scroll_speed == doctest::Approx(max_scroll_speed));

    auto neg = parse_config("[interface]\nscroll_speed = -2.0\n");
    REQUIRE(neg.has_value());
    CHECK(neg->interface.scroll_speed == doctest::Approx(min_scroll_speed));

    CHECK(clamp_scroll_speed(std::numeric_limits<double>::quiet_NaN()) == doctest::Approx(1.0));
    CHECK(clamp_scroll_speed(std::numeric_limits<double>::infinity()) == doctest::Approx(1.0));
    CHECK(clamp_scroll_speed(-std::numeric_limits<double>::infinity()) == doctest::Approx(1.0));
    auto low_cf = parse_config("[playback]\ncrossfade = -2\n");
    REQUIRE(low_cf.has_value());
    CHECK(low_cf->playback.crossfade == 0);
    auto high_cf = parse_config("[playback]\ncrossfade = 20\n");
    REQUIRE(high_cf.has_value());
    CHECK(high_cf->playback.crossfade == max_crossfade_seconds);
}
