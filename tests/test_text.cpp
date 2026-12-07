#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "core/string_map.hpp"
#include "text/icons.hpp"
#include "text/shaper.hpp"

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

TEST_CASE("shaping reuses borrowed text while keeping font features separate") {
    text::Fonts fonts;
    text::Shaper shaper(fonts);
    std::string input = "[0123456789]";
    const auto &normal = shaper.shape(std::string_view(input).substr(1, 10));
    const auto &tabular = shaper.shape("0123456789", text::tabular_nums);
    CHECK(&normal != &tabular);
    input.assign(input.size(), 'x');
    CHECK(&shaper.shape("0123456789") == &normal);
    CHECK(&shaper.shape("0123456789", text::tabular_nums) == &tabular);
    CHECK_FALSE(normal.glyphs.empty());
    CHECK(tabular.glyphs.size() == normal.glyphs.size());
    CHECK(&shaper.shape("") != &shaper.shape("", text::tabular_nums));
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
