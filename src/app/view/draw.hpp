#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <inplace_vector>
#include <span>
#include <string>
#include <utility>

#include "app/desktop_snap.hpp"
#include "core/i18n.hpp"
#include "core/time.hpp"
#include "core/utf8.hpp"
#include "media/lyrics.hpp"
#include "media/types.hpp"
#include "ui/ui.hpp"

// Drawing helpers shared by the parts of the window.
namespace lyren {

    inline constexpr ui::Color white{1, 1, 1, 1};
    // What stays dark whatever the theme: the modules of a QR code, the body of a record.
    inline constexpr ui::Color ink{0.07f, 0.07f, 0.08f, 1};

    // Shared optical alignment rails and chrome geometry, in logical pixels.
    namespace metrics {
        inline constexpr float titlebar_h = 48;
        inline constexpr float shell_gap = 8;
        inline constexpr float sidebar_w = 220;
        inline constexpr float rail_w = 64;
        inline constexpr float sidebar_left = 18;
        inline constexpr float sidebar_icon_cx = 28;
        inline constexpr float sidebar_text_x = 46;
        inline constexpr float sidebar_right_cx = 199;
        inline constexpr float panel_header_h = 56;
        inline constexpr float panel_inset = 20;
        inline constexpr float sticky_h = 52;
        inline constexpr float page_top = 28;
    } // namespace metrics

    // Baseline of single-line text vertically centred inside r (matches Painter::text_in).
    inline float text_baseline_in(ui::Painter &p, ui::Rect r, float size) {
        const float a = p.ascent(size), d = p.descent(size);
        return r.y + (r.h - a - d) * 0.5f + a;
    }

    // Visual vertical centre of uppercase/CJK glyphs on a line with baseline y.
    inline float cap_center_y(float baseline, float size) {
        return baseline - size * 0.36f;
    }

    // Baselines for a vertically centred two-line text stack inside r, derived from actual font metrics.
    inline std::pair<float, float> two_line_baselines(ui::Painter &p, ui::Rect r, float top_size, float sub_size, float gap = 4.f) {
        const float a1 = p.ascent(top_size), d1 = p.descent(top_size);
        const float a2 = p.ascent(sub_size), d2 = p.descent(sub_size);
        const float top = r.y + (r.h - (a1 + d1 + gap + a2 + d2)) * 0.5f;
        return {top + a1, top + a1 + d1 + gap + a2};
    }

    // Shared close-button frame for SidePanel views so the close icon never shifts between Queue, Comments, and Replies.
    inline ui::Rect panel_close_rect(ui::Rect r) {
        constexpr float btn = 30, outset = 6;
        return {r.right() - metrics::panel_inset - btn + outset, r.y + (metrics::panel_header_h - btn) * 0.5f, btn, btn};
    }

    // Stack-backed formatted string for hot per-frame UI paths (zero heap allocations).
    template <size_t N = 24>
    struct SmallText {
        // One lookahead byte lets a full buffer distinguish a complete UTF-8 character from a split one.
        std::array<char, N + 1> buf{};
        uint32_t len = 0;

        operator std::string_view() const {
            const std::string_view text{buf.data(), len};
            return len <= N ? text : utf8::truncate_bytes(text, N);
        }
    };

    template <size_t N, class... Args>
    SmallText<N> small_format(std::format_string<Args...> fmt, Args &&...args) {
        SmallText<N> out;
        auto result = std::format_to_n(out.buf.data(), out.buf.size(), fmt, std::forward<Args>(args)...);
        out.len = static_cast<uint32_t>(result.out - out.buf.data());
        return out;
    }

    namespace detail {
        struct BoundedOut {
            char *p;
            char *end;
            using difference_type = std::ptrdiff_t;
            BoundedOut &operator*() noexcept {
                return *this;
            }
            BoundedOut &operator++() noexcept {
                return *this;
            }
            BoundedOut &operator++(int) noexcept {
                return *this;
            }
            BoundedOut &operator=(char c) noexcept {
                if (p < end) {
                    *p++ = c;
                }
                return *this;
            }
        };
    } // namespace detail

    template <size_t N = 64, class... Args>
    SmallText<N> small_trf(std::string_view english, Args &&...args) {
        SmallText<N> out;
        const auto done = std::vformat_to(detail::BoundedOut{out.buf.data(), out.buf.data() + out.buf.size()}, lyren::tr(english), std::make_format_args(args...));
        out.len = static_cast<uint32_t>(done.p - out.buf.data());
        return out;
    }

    inline SmallText<16> mmss(double seconds) {
        using namespace std::chrono;
        const auto whole = duration_cast<std::chrono::seconds>(duration<double>(std::max(0.0, seconds)));
        return small_format<16>("{}:{:02}", duration_cast<minutes>(whole).count(), (whole % minutes{1}).count());
    }

    SmallText<64> audio_spec_label(std::string_view codec, int bit_depth, uint32_t rate, int bitrate_kbps = 0);

    inline SmallText<24> int_text(int64_t n) {
        SmallText<24> out;
        const auto res = std::to_chars(out.buf.data(), out.buf.data() + out.buf.size(), n);
        out.len = static_cast<uint32_t>(res.ptr - out.buf.data());
        return out;
    }

    SmallText<16> short_number_text(int64_t n);
    SmallText<128> card_subtitle_text(const Card &card);
    SmallText<24> format_bytes(uint64_t bytes);

    // Multiplies the painter's alpha for one scope.
    struct Fade {
        ui::Painter &p;
        float saved;
        Fade(ui::Painter &painter, float a)
        : p(painter),
          saved(painter.alpha()) {
            p.set_alpha(saved * a);
        }
        ~Fade() {
            p.set_alpha(saved);
        }
    };

    // Widgets in the scope draw with another theme, such as the stage's.
    struct UseTheme {
        ui::Ui &ui;
        const ui::Theme &saved;
        UseTheme(ui::Ui &u, const ui::Theme &t)
        : ui(u),
          saved(u.use_theme(t)) {}
        ~UseTheme() {
            ui.use_theme(saved);
        }
    };

    // Widget ids for a track or a card, hashed from its identity without building its key string every frame.
    template <MediaItem Item>
    ui::Id item_id(ui::Ui &ui, const Item &item) {
        ui::Id id = ui.id(item.id);
        if (!item.instance.empty()) {
            id = ui::sub_id(id, StringHash{}(item.instance));
        }
        uint64_t kind = std::to_underlying(item.source) << 8;
        if constexpr (std::same_as<Item, Card>) {
            kind |= 1 + std::to_underlying(item.kind);
        }
        return ui::sub_id(id, kind);
    }

    // Quintic smoothstep of t, clamped to 0..1.
    inline float smooth01(float t) {
        t = std::clamp(t, 0.f, 1.f);
        return t * t * t * (t * (6 * t - 15) + 10);
    }

    // The part of an image of aspect `image` that fills a frame of aspect `frame`, centred.
    inline ui::Rect cover_uv(float image, float frame) {
        if (image > frame) {
            float u = frame / image;
            return {(1 - u) / 2, 0, u, 1};
        }
        float v = image / frame;
        return {0, (1 - v) / 2, 1, v};
    }

    inline ui::Rect mix(ui::Rect a, ui::Rect b, float k) {
        return {std::lerp(a.x, b.x, k), std::lerp(a.y, b.y, k), std::lerp(a.w, b.w, k), std::lerp(a.h, b.h, k)};
    }

    // Shared-element layout morph: glides a component from its previous rect to its new target whenever its layout
    // mode flips (e.g. side rail <-> inline column), while ordinary window resizing stays immediate without lag.
    struct SharedSlot {
        ui::Rect current{};
        ui::Rect from{};
        double since = -10;
        int mode = -1;

        ui::Rect resolve(ui::Ui &ui, ui::Rect target, int next_mode, float ms = 320) {
            if (mode < 0) {
                mode = next_mode;
                current = from = target;
                return target;
            }
            if (next_mode != mode) {
                mode = next_mode;
                from = current;
                since = ui.now;
            }
            const float k = ui.progress(since, ms, ui::ease::emphasized);
            current = k < 1 ? mix(from, target, k) : target;
            return current;
        }
        void reset() {
            mode = -1;
            since = -10;
        }
    };

    // Start the highlight fade 200 ms before the lyric cue so it is visible when the vocal begins.
    // The desktop island and comment quotes follow the same highlighted line.
    inline constexpr double lyric_lead = 0.2;
    inline constexpr double lyric_release = 0.32;

    // Once the last syllable has settled, a timed line no longer needs animation frames.
    inline bool lyric_moving(const LyricLine &line, double now) {
        return !line.words.empty() && now < line.words.back().time() + line.words.back().duration() + lyric_release;
    }

    // Where the wipe of a word-timed line stands at time within text, one of its wrapped lines: px from the start
    // of text, a soft edge's width before it while it is unsung and past its end once sung.
    float lyric_sung_x(ui::Painter &p, const LyricLine &line, std::string_view text, float size, float soft, double time, uint8_t features = 0);

    // Each cluster rises and settles in time, independently of the highlight stopping between words. Shape the whole
    // line so a word split across wrapped rows keeps the same timing. The returned offsets are relative to s.
    inline void fill_lyric_wave(std::vector<ui::Painter::Lift> &out, const text::Shaped &shaped, const LyricLine &line, std::string_view s, float size, double now, float amount) {
        out.clear();
        if (amount <= 0 || !lyric_moving(line, now)) {
            return;
        }
        const auto from = static_cast<uint32_t>(s.data() - line.text.data()), to = from + static_cast<uint32_t>(s.size());
        const float rise = size * 0.13f * amount, swell = 0.07f * amount;
        auto x = [&](uint32_t offset) {
            auto glyph = std::ranges::lower_bound(shaped.glyphs, offset, {}, &text::Glyph::cluster);
            return glyph == shaped.glyphs.end() ? shaped.width : glyph->x;
        };
        for (size_t i = 0; i < shaped.glyphs.size();) {
            const text::Glyph &g = shaped.glyphs[i++];
            while (i < shaped.glyphs.size() && shaped.glyphs[i].cluster == g.cluster) {
                ++i;
            }
            if (g.cluster < from || g.cluster >= to) {
                continue;
            }
            float k = 0;
            auto word = std::ranges::upper_bound(line.words, g.cluster, {}, &LyricWord::from);
            if (word != line.words.begin() && g.cluster < word[-1].to) {
                const LyricWord &w = word[-1];
                const float left = x(w.from), right = x(w.to), next = i < shaped.glyphs.size() ? shaped.glyphs[i].x : shaped.width;
                const double start = w.time() + w.duration() * (right > left ? (g.x - left) / (right - left) : 0);
                const double duration = w.duration() * (right > left ? (std::min(next, right) - g.x) / (right - left) : 1);
                constexpr double attack = 0.28;
                const double peak = start + std::min(0.12, duration * 0.35), release = std::max(lyric_release, start + duration - peak + 0.18);
                // Even a zero-duration syllable has a soft attack and release; a long note keeps settling instead of
                // holding a raised glyph still until the next word arrives.
                k = now < peak ? smooth01(static_cast<float>((now - peak + attack) / attack)) : 1 - smooth01(static_cast<float>((now - peak) / release));
            }
            out.push_back({g.cluster - from, rise * k, 1 + swell * k});
        }
    }

    // Short month label for calendar emblems and timelines (0..11), zero-allocation.
    std::string_view month_short(std::chrono::month month);

    // When a post was made, as near as matters: the time today, the day this year, the date before that.
    SmallText<16> post_time(int64_t ms);

    // Topics (#…#) and mentions (@…), as byte ranges of s (zero-allocation stack buffer).
    using HighlightList = std::inplace_vector<std::pair<size_t, size_t>, 32>;

    HighlightList highlights(std::string_view s);

    // One wrapped line of s with clickable #topic# / @mention highlights; returns the full clicked token in s.
    std::string_view rich_line_hit(ui::Ui &ui, ui::Id line_id, float x, float y, float lh, std::string_view s, std::string_view line,
                                   std::span<const std::pair<size_t, size_t>> marks, ui::TextStyle style, ui::Color mark);

    // The columns of a track row, and of the header above the rows.
    struct TrackColumns {
        ui::Rect index, title, album, like, duration;
    };

    TrackColumns track_columns(ui::Rect r, float album_k = -1.f);

    // Cards in as many columns as fit. Row and column changes are animated; ordinary resizing and scrolling stay under
    // the pointer.
    struct CardGrid {
        static constexpr float gap = 20, caption = 68, reflow_ms = 280, min_w = 156, round_min_w = 132;
        ui::Ui &ui;
        ui::Id id;
        int cols, prev_cols = 1;
        float cw, ch;
        bool reflowing = false;
        CardGrid(ui::Ui &ui, ui::Id id, float width, float cell_min_w = min_w);
        static int columns(float width, float cell_min_w = min_w) {
            return std::max(1, static_cast<int>((width + gap) / (cell_min_w + gap)));
        }
        // The height n cards take once they have settled, without animating anything.
        static float settled_height(float width, size_t n, float cell_min_w = min_w);
        float height(size_t n) const;
        ui::Rect cell(float x, float y, size_t i, ui::Id item) const;
    };

    // A page's readable content column: generous inset normally, snug on narrow windows, and centered at max_w on
    // wide monitors so grids, track lists, and headers keep balanced proportions.
    ui::Rect page_frame(ui::Rect r, float max_w = 1380);

    // A page's title and quiet subtitle, aligned with the content column.
    void page_title(ui::Ui &ui, ui::Rect body, float y, std::string_view title, std::string_view subtitle = {});

    // A section heading with an optional quiet count or note beside it, sharing the same typographic baseline.
    void section_heading(ui::Ui &ui, float x, float y, float w, std::string_view title, std::string_view note = {});

    // A dialog's heading in r's top: its title and, under it, a quieter line.
    void dialog_title(ui::Ui &ui, ui::Rect r, std::string_view title, std::string_view subtitle = {}, float right_reserve = 0.f);

    // Same heading with an optional small action button tucked beside the modal's top-right close button.
    bool dialog_title(ui::Ui &ui, ui::Rect r, std::string_view title, std::string_view subtitle, ui::Id action_id, std::string_view action,
                      ui::ButtonKind kind = ui::ButtonKind::ghost, std::string_view icon = {});

    // The buttons across a dialog's foot: Cancel, which closes it, and the one that goes ahead, which answers only
    // while enabled. True when that one is pressed.
    bool dialog_actions(ui::Ui &ui, ui::Rect r, std::string_view action, bool enabled = true, std::string_view icon = {}, ui::ButtonKind kind = ui::ButtonKind::primary);

    // Circular play/pause button whose icons morph into each other; optionally shows a loading ring while buffering.
    bool play_morph_button(ui::Ui &ui, ui::Id id, ui::Rect r, bool playing, float icon_size, bool accent = false, bool waiting = false);

    // With thousands separators: 12,345.
    SmallText<16> grouped(int n);

    // A count in r, worded by text. One that goes up or down by one rolls over: the number leaving slides out as the
    // one arriving slides in after it. Any other change shows at once.
    template <class Text>
    void rolling_count(ui::Ui &ui, ui::Id id, ui::Rect r, int count, Text &&text, const ui::TextStyle &style, ui::Align align = ui::Align::left) {
        const auto target = static_cast<double>(count);
        const bool step = std::abs(target - std::round(ui.spring_value_d(id, target))) <= 1.0;
        const double value = ui.spring_d(id, target, step ? 260 : 0);
        const double low = std::floor(value);
        const float turn = static_cast<float>(value - low);
        if (turn == 0.f) {
            return ui.label(r, text(static_cast<int>(low)), style, align);
        }
        const std::string from = text(static_cast<int>(low)), to = text(static_cast<int>(std::ceil(value)));
        if (from == to) {
            return ui.label(r, to, style, align);
        }
        ui.push_clip(r);
        {
            Fade fade(ui.painter(), 1 - turn);
            ui.label({r.x, r.y - 10 * turn, r.w, r.h}, from, style, align);
        }
        {
            Fade fade(ui.painter(), turn);
            ui.label({r.x, r.y + 10 * (1 - turn), r.w, r.h}, to, style, align);
        }
        ui.pop_clip();
    }

    // Alignment snap guides drawn while dragging a floating desktop lyrics overlay.
    void draw_snap_guides(ui::Ui &ui, ui::Id id, ui::Rect panel, float radius, float surface_w, float surface_h, DesktopSnap snap, bool dragging);

} // namespace lyren
