#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "core/string_map.hpp"
#include "core/utf8.hpp"
#include "text/icons.hpp"
#include "text/shaper.hpp"
#include "ui/painter.hpp"

using namespace lyren;

TEST_CASE("cache keys own borrowed text and distinguish every variant") {
    std::string backing = "_a long cover URL or title with a suffix_";
    const std::string expected = backing.substr(1, backing.size() - 2);
    CacheMap<int> cache;
    CacheKey::View view{std::string_view(backing).substr(1, backing.size() - 2), 128};
    auto [first, inserted] = cache.emplace(CacheKey(view), 7);
    REQUIRE(inserted);
    CHECK(first->first.text == expected);
    CHECK(cache.find(view)->second == 7);
    cache.emplace(CacheKey({expected, 256}), 8);
    cache.emplace(CacheKey({expected, 0}), 9);
    backing.assign(backing.size(), 'x');
    CHECK(cache.at(CacheKey::View{expected, 128}) == 7);
    CHECK(cache.at(CacheKey::View{expected, 256}) == 8);
    CHECK(cache.at(CacheKey::View{expected, 0}) == 9);
    CHECK(cache.erase(CacheKey::View{expected, 128}) == 1);
    CHECK(cache.size() == 2);

    const std::string embedded_null{"a\0b", 3};
    cache.emplace(CacheKey({embedded_null, 1}), 10);
    cache.emplace(CacheKey({"a", 1}), 11);
    CHECK(cache.at(CacheKey::View{embedded_null, 1}) == 10);
    CHECK(cache.at(CacheKey::View{"a", 1}) == 11);
}

TEST_CASE("overlay frames preserve the window's last shaped text under cache pressure") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    using Surface = text::Shaper::Surface;
    shaper.begin_frame(Surface::window);
    const float old_width = shaper.shape("Old").width;
    shaper.begin_frame(Surface::window);
    const float width = shaper.shape("W").width;
    REQUIRE(old_width > 0);
    REQUIRE(width > 0);

    // Changed advances make a cache miss observable without relying on allocator addresses.
    auto *font = fonts.face(fonts.face_for(U'W')).hb;
    int x, y;
    hb_font_get_scale(font, &x, &y);
    hb_font_set_scale(font, x * 2, y);
    const std::string lyrics(60'000, 'a');
    for (int i = 0; i < 5; ++i) {
        shaper.begin_frame(Surface::overlay);
        shaper.shape(lyrics);
    }
    // Window's most recent frame survives overlay churn, while strings from older window frames are evicted.
    for (char next : {'b', 'c', 'd'}) {
        shaper.begin_frame(Surface::overlay);
        shaper.shape(std::string(30'000, next));
    }
    shaper.begin_frame(Surface::window);
    CHECK(shaper.shape("W").width == width);
    CHECK(shaper.shape("Old").width == doctest::Approx(2 * old_width));

    shaper.begin_frame(Surface::overlay);
    shaper.shape("W"); // Shared with the window.
    const float overlay_only = shaper.shape("M").width;
    hb_font_set_scale(font, x, y);
    shaper.release_surface(Surface::overlay);
    shaper.begin_frame(Surface::window);
    CHECK(shaper.shape("W").width == width);
    CHECK(shaper.shape("M").width < overlay_only);
}

TEST_CASE("weights shape as their own runs and never lose a glyph") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    const std::string_view text = "Lyren 弦间 0123";
    const auto &regular = shaper.shape(text);
    const auto &medium = shaper.shape(text, text::medium);
    const auto &semibold = shaper.shape(text, text::semibold);
    CHECK(&regular != &medium);
    CHECK(&medium != &semibold);
    // A family without the weight falls back to what it has: the same glyph count, and a width that never shrinks.
    CHECK(medium.glyphs.size() == regular.glyphs.size());
    CHECK(semibold.glyphs.size() == regular.glyphs.size());
    CHECK(medium.width >= regular.width - 1e-3f);
    CHECK(semibold.width >= medium.width - 1e-3f);
    CHECK(&shaper.shape(text, text::semibold | text::tabular_nums) != &semibold);

    // Dedicated numeric/monospace feature shapes separately, gives uniform digit advances, and keeps CJK fallback intact.
    const auto &sans_clock = shaper.shape("14:32", text::medium | text::tabular_nums);
    const auto &mono_clock = shaper.shape("14:32", text::medium | text::tabular_nums | text::mono);
    CHECK(&mono_clock != &sans_clock);
    CHECK(mono_clock.glyphs.size() == 5);
    const float w0 = shaper.shape("0", text::medium | text::mono).width;
    REQUIRE(w0 > 0);
    CHECK(shaper.shape("1", text::medium | text::mono).width == doctest::Approx(w0));
    CHECK(shaper.shape("8", text::medium | text::mono).width == doctest::Approx(w0));
    CHECK(shaper.shape("14:32 弦间", text::medium | text::mono).glyphs.size() == shaper.shape("14:32 弦间", text::medium).glyphs.size());
}

TEST_CASE("system font enumeration, per-role routing, and bounded preview faces") {
    const auto installed = text::list_system_fonts();
    REQUIRE_FALSE(installed.empty());
    for (size_t i = 1; i < installed.size(); ++i) {
        CHECK(installed[i - 1].family != installed[i].family);
    }

    auto pick = [&](auto pred) -> const text::FontInfo * {
        const auto it = std::ranges::find_if(installed, pred);
        return it == installed.end() ? nullptr : &*it;
    };
    const auto *latin = pick([](const auto &f) {
        return !f.cjk && !f.mono;
    });
    const auto *cjk = pick([](const auto &f) {
        return f.cjk && !f.mono;
    });
    const auto *mono = pick([&](const auto &f) {
        return f.mono && (!latin || f.family != latin->family) && (!cjk || f.family != cjk->family);
    });
    const auto *lyrics = pick([&](const auto &f) {
        return f.cjk && f.serif && (!cjk || f.family != cjk->family);
    });

    text::Fonts fonts({latin ? latin->family : "", cjk ? cjk->family : "", mono ? mono->family : "", lyrics ? lyrics->family : ""});
    text::Shaper shaper(fonts);

    if (latin && cjk) {
        const uint16_t la = fonts.face_for(U'A'), zh = fonts.face_for(U'弦');
        CHECK(la != zh);
        CHECK(fonts.face(la).path == latin->path);
        CHECK(fonts.face(la).index == latin->index);
        const auto &mixed = shaper.shape("Lyren 弦间");
        REQUIRE(mixed.glyphs.size() >= 8);
        CHECK(mixed.glyphs.front().face == la);
        CHECK(mixed.glyphs.back().face == zh);
    }
    if (const auto open_sans = std::ranges::find(installed, std::string_view("Open Sans"), &text::FontInfo::family); open_sans != installed.end()) {
        text::Fonts os_fonts({.latin = "Open Sans"});
        const auto &applied = os_fonts.face(os_fonts.face_for(U'A'));
        CHECK(applied.path == open_sans->path);
        CHECK(applied.index == open_sans->index);
    }
    if (mono && latin) {
        const uint16_t digit = fonts.face_for(U'0', text::tabular_nums);
        CHECK(digit != fonts.face_for(U'0'));
        CHECK(fonts.face_for(U':', text::tabular_nums) == digit);
        CHECK(fonts.face_for(U'k', text::tabular_nums) == fonts.face_for(U'k'));
        // The space after a number is the text's own rather than a digit wide; monospace text keeps its grid.
        const auto &spaced = shaper.shape("3 k", text::tabular_nums);
        REQUIRE(spaced.glyphs.size() == 3);
        CHECK(spaced.glyphs[0].face == digit);
        CHECK(spaced.glyphs[1].face == spaced.glyphs[2].face);
        const auto &grid = shaper.shape("3 k", text::tabular_nums | text::mono);
        CHECK(grid.width == doctest::Approx(3 * grid.glyphs[1].x));
    }
    if (lyrics && cjk) {
        CHECK(fonts.face_for(U'弦', text::lyrics) != fonts.face_for(U'弦'));
        CHECK(&shaper.shape("风吹过窗台", text::lyrics) != &shaper.shape("风吹过窗台"));
    }
    if (mono) {
        const uint16_t pf = fonts.preview_face(mono->path, mono->index);
        REQUIRE(pf != text::no_face);
        CHECK(fonts.preview_face(mono->path, mono->index) == pf);
        const auto &previewed = shaper.shape("Aa 123", 0, pf);
        REQUIRE_FALSE(previewed.glyphs.empty());
        CHECK(previewed.glyphs.front().face == pf);
        const float expected_w = previewed.width;
        for (size_t i = 0; i < std::min<size_t>(installed.size(), text::Fonts::max_open_previews + 8); ++i) {
            if (const uint16_t id = fonts.preview_face(installed[i].path, installed[i].index); id != text::no_face) {
                (void)fonts.face(id);
            }
        }
        CHECK(fonts.open_preview_count() <= text::Fonts::max_open_previews);
        fonts.trim();
        CHECK(fonts.open_preview_count() == 0);
        CHECK(fonts.face(pf).hb != nullptr);
        CHECK(shaper.shape("Aa 123", 0, pf).width == doctest::Approx(expected_w));
    }
}

TEST_CASE("every embedded icon rasterizes cleanly with supersampled antialiasing and dedicated fill variants") {
    std::vector<uint8_t> cov;
    CHECK_FALSE(text::rasterize_icon("lyren", 0, cov));
    CHECK_FALSE(text::rasterize_icon("does-not-exist", 24, cov));

    for (std::size_t i = 0; i < text::icon_source_count; ++i) {
        const std::string_view name = text::icon_sources[i].name;
        CAPTURE(name);
        for (int sz : {16, 24}) {
            REQUIRE(text::rasterize_icon(name, sz, cov));
            REQUIRE(cov.size() == static_cast<size_t>(sz * sz));
            const auto lit = std::ranges::count_if(cov, [](uint8_t a) {
                return a > 0;
            });
            const auto peak = std::ranges::max(cov);
            CHECK(lit > 0);
            CHECK(peak >= 170);
        }
    }

    // Dedicated "-fill" icons have heavier solid coverage than their outline counterparts, and fallback "-fill" works too.
    for (std::string_view base : {"play", "pause", "skip-back", "skip-forward", "heart", "star", "thumbs-up", "cloud"}) {
        CAPTURE(base);
        std::vector<uint8_t> outline, filled;
        REQUIRE(text::rasterize_icon(base, 24, outline));
        REQUIRE(text::rasterize_icon(std::string(base) + "-fill", 24, filled));
        long sum_out = 0, sum_fill = 0;
        for (uint8_t a : outline) {
            sum_out += a;
        }
        for (uint8_t a : filled) {
            sum_fill += a;
        }
        CHECK(sum_fill > sum_out);
    }
}

TEST_CASE("horological timestamp colons center on digit cap-height without shifting prose colons") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);

    for (uint8_t feat : {uint8_t(text::tabular_nums), uint8_t(text::medium | text::tabular_nums | text::mono)}) {
        const auto &clock = shaper.shape("4:28", feat);
        REQUIRE(clock.glyphs.size() == 4);
        const auto &colon = clock.glyphs[1];
        REQUIRE(colon.cluster == 1);
        const auto &fc = fonts.face(colon.face);
        hb_codepoint_t zero_gid = 0;
        hb_glyph_extents_t d_ext{}, c_ext{};
        REQUIRE(hb_font_get_nominal_glyph(fc.hb, '0', &zero_gid));
        REQUIRE(hb_font_get_glyph_extents(fc.hb, zero_gid, &d_ext));
        REQUIRE(hb_font_get_glyph_extents(fc.hb, colon.gid, &c_ext));
        const float digit_mid = (static_cast<float>(d_ext.y_bearing) + 0.5f * static_cast<float>(d_ext.height)) / fc.upem;
        const float colon_mid = colon.y + (static_cast<float>(c_ext.y_bearing) + 0.5f * static_cast<float>(c_ext.height)) / fc.upem;
        CHECK(std::abs(colon_mid - digit_mid) <= 0.02f);
    }

    // Prose colons (letters or space-followed labels) keep their normal baseline alignment even under tabular_nums.
    const auto &plain_prose = shaper.shape("Step 1: play");
    const auto &tnum_prose = shaper.shape("Step 1: play", text::tabular_nums);
    const auto plain_it = std::ranges::find(plain_prose.glyphs, 6u, &text::Glyph::cluster);
    const auto tnum_it = std::ranges::find(tnum_prose.glyphs, 6u, &text::Glyph::cluster);
    REQUIRE(plain_it != plain_prose.glyphs.end());
    REQUIRE(tnum_it != tnum_prose.glyphs.end());
    CHECK(tnum_it->y == doctest::Approx(plain_it->y));
}

TEST_CASE("opening-punctuation kinsoku and single-pass balanced line wrapping") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    ui::Painter painter(shaper, fonts);
    constexpr float sz = 14.f;

    // 1. Opening punctuation never strands at the end of a line, and byte-0 opening punctuation never underflows UTF-8.
    for (std::string_view open : {"（", "(", "《", "\u300c", "【", "“"}) {
        CAPTURE(open);
        const std::string close = open == "(" ? ")" : open == "（" ? "）" : open == "《" ? "》" : open == "\u300c" ? "\u300d" : open == "【" ? "】" : "”";
        const std::string sample = "正在播放" + std::string(open) + "七里香" + close;
        const std::string prefix_plus_open = "正在播放" + std::string(open);
        const float tight_w = painter.measure(prefix_plus_open, {.size = sz}) + 1.f;
        const auto lines = painter.wrap_lines(sample, sz, tight_w);
        REQUIRE(lines.size() >= 2);
        CHECK_FALSE(lines[0].ends_with(open));
        CHECK(lines[1].starts_with(open));

        // Byte-0 opening punctuation under narrow width stays attached to its following character.
        const std::string leading = std::string(open) + "晴天" + close;
        const float two_char_w = painter.measure(std::string(open) + "晴", {.size = sz}) + 1.f;
        const auto leading_lines = painter.wrap_lines(leading, sz, two_char_w);
        REQUIRE_FALSE(leading_lines.empty());
        CHECK(leading_lines[0] != open);
    }

    // 2. Balanced 2-line CJK wrap splits 14 chars 7 + 7 instead of greedy 13 + 1 orphan tail.
    const std::string_view cjk14 = "确定要永久删除这张精选歌单吗";
    const float w13 = painter.measure(cjk14.substr(0, 13 * 3), {.size = sz}) + 1.f;
    const auto greedy_cjk = painter.wrap_lines(cjk14, sz, w13, 0, false);
    const auto balanced_cjk = painter.wrap_lines(cjk14, sz, w13, 0, true);
    REQUIRE(greedy_cjk.size() == 2);
    CHECK(utf8::count(greedy_cjk[0]) == 13);
    CHECK(utf8::count(greedy_cjk[1]) == 1);
    REQUIRE(balanced_cjk.size() == 2);
    CHECK(utf8::count(balanced_cjk[0]) == 7);
    CHECK(utf8::count(balanced_cjk[1]) == 7);

    // 3. Balanced 3-line Latin wrap reduces raggedness and eliminates 1-word orphan tails without increasing line count.
    const std::string_view en = "Are you sure you want to permanently remove this playlist from your library?";
    const float en_w = painter.measure("Are you sure you want to permanently", {.size = sz}) + 2.f;
    const auto greedy_en = painter.wrap_lines(en, sz, en_w, 0, false);
    const auto balanced_en = painter.wrap_lines(en, sz, en_w, 0, true);
    REQUIRE(greedy_en.size() >= 2);
    REQUIRE(greedy_en.size() <= 4);
    CHECK(balanced_en.size() == greedy_en.size());
    auto spread = [&](const std::vector<std::string_view> &ls) {
        float lo = 1e9f, hi = 0.f;
        for (auto l : ls) {
            const float lw = painter.measure(l, {.size = sz});
            lo = std::min(lo, lw), hi = std::max(hi, lw);
        }
        return hi - lo;
    };
    CHECK(spread(balanced_en) < spread(greedy_en));
    for (auto l : balanced_en) {
        CHECK(painter.measure(l, {.size = sz}) <= en_w + 1e-2f);
    }

    // 4. Paragraphs wrapping into 5+ lines keep greedy layout unchanged even when balanced = true.
    const std::string_view long_cjk = "春风吹过窗台的时候整座城市都安静下来只剩下耳机里缓缓流淌的旋律陪伴着深夜未眠的人继续向前走去";
    const float narrow_w = painter.measure("春风吹过窗台", {.size = sz}) + 1.f;
    const auto greedy_long = painter.wrap_lines(long_cjk, sz, narrow_w, 0, false);
    const auto balanced_long = painter.wrap_lines(long_cjk, sz, narrow_w, 0, true);
    REQUIRE(greedy_long.size() >= 5);
    CHECK(balanced_long == greedy_long);
}

TEST_CASE("color emoji runs break around ASCII spaces and tabs so spaces keep normal text advance") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    const uint16_t emoji_face = fonts.face_for(U'\U0001F3B5', 0, true);
    if (!fonts.is_color(emoji_face)) {
        return;
    }
    const uint16_t text_face = fonts.face_for(U'h');
    const float normal_space = shaper.shape(" ").width;

    for (std::string_view sample : {"🎵 hello", "🎵 🎶", " 🎵", "🎵\thello", "❤️ hello"}) {
        CAPTURE(sample);
        const auto &shaped = shaper.shape(sample);
        for (const auto &g : shaped.glyphs) {
            if (g.cluster < sample.size() && (sample[g.cluster] == ' ' || sample[g.cluster] == '\t')) {
                CHECK_FALSE(fonts.is_color(g.face));
            }
        }
    }

    const auto &after_emoji = shaper.shape("🎵 hello");
    const auto space_it = std::ranges::find_if(after_emoji.glyphs, [](const text::Glyph &g) {
        return g.cluster == 4;
    });
    REQUIRE(space_it != after_emoji.glyphs.end());
    CHECK(space_it->face == text_face);
    const size_t idx = static_cast<size_t>(space_it - after_emoji.glyphs.begin());
    const float space_adv = (idx + 1 < after_emoji.glyphs.size() ? after_emoji.glyphs[idx + 1].x : after_emoji.width) - space_it->x;
    CHECK(space_adv == doctest::Approx(normal_space).epsilon(0.05));
}
