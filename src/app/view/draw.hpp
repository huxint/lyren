#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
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
        std::array<char, N> buf{};
        size_t len = 0;

        operator std::string_view() const {
            return {buf.data(), len};
        }
    };

    template <size_t N, class... Args>
    SmallText<N> small_format(std::format_string<Args...> fmt, Args &&...args) {
        SmallText<N> out;
        auto result = std::format_to_n(out.buf.data(), N, fmt, std::forward<Args>(args)...);
        out.len = static_cast<size_t>(result.out - out.buf.data());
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
        const auto done = std::vformat_to(detail::BoundedOut{out.buf.data(), out.buf.data() + N}, lyren::tr(english), std::make_format_args(args...));
        out.len = static_cast<size_t>(done.p - out.buf.data());
        return out;
    }

    inline SmallText<16> mmss(double seconds) {
        using namespace std::chrono;
        const auto whole = duration_cast<std::chrono::seconds>(duration<double>(std::max(0.0, seconds)));
        return small_format<16>("{}:{:02}", duration_cast<minutes>(whole).count(), (whole % minutes{1}).count());
    }

    inline SmallText<32> codec_label(std::string_view codec, uint32_t rate) {
        std::array<char, 16> upper{};
        const size_t n = std::min(codec.size(), upper.size());
        for (size_t i = 0; i < n; ++i) {
            const unsigned char c = static_cast<unsigned char>(codec[i]);
            upper[i] = static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
        }
        const std::string_view name(upper.data(), n);
        return rate ? small_format<32>("{} {:.1f} kHz", name, rate / 1000.0) : small_format<32>("{}", name);
    }

    inline SmallText<64> audio_spec_label(std::string_view codec, int bit_depth, uint32_t rate, int bitrate_kbps = 0) {
        std::array<char, 16> upper{};
        const size_t n = std::min(codec.size(), upper.size());
        for (size_t i = 0; i < n; ++i) {
            const unsigned char c = static_cast<unsigned char>(codec[i]);
            upper[i] = static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
        }
        const std::string_view name(upper.data(), n);
        SmallText<64> out;
        auto append = [&]<typename... Args>(std::string_view sep, std::format_string<Args...> fmt, Args &&...args) {
            if (out.len > 0 && !sep.empty()) {
                const size_t sn = std::min(sep.size(), out.buf.size() - out.len);
                std::memcpy(out.buf.data() + out.len, sep.data(), sn);
                out.len += sn;
            }
            const auto res = std::format_to_n(out.buf.data() + out.len, out.buf.size() - out.len, fmt, std::forward<Args>(args)...);
            out.len = static_cast<size_t>(res.out - out.buf.data());
        };
        if (!name.empty()) {
            append("", "{}", name);
        }
        if (bit_depth > 0) {
            append(" ", "{}-bit", bit_depth);
        }
        if (rate > 0) {
            if (rate % 1000 == 0) {
                append(" ", "{} kHz", rate / 1000);
            } else {
                append(" ", "{:.1f} kHz", rate / 1000.0);
            }
        }
        if (bitrate_kbps > 0) {
            append(", ", "{} kbps", bitrate_kbps);
        }
        return out;
    }

    inline SmallText<24> int_text(int64_t n) {
        SmallText<24> out;
        const auto res = std::to_chars(out.buf.data(), out.buf.data() + out.buf.size(), n);
        out.len = static_cast<size_t>(res.ptr - out.buf.data());
        return out;
    }

    inline SmallText<16> short_number_text(int64_t n) {
        if (n >= 1'000'000'000) {
            return small_format<16>("{:.1f}B", static_cast<double>(n) / 1e9);
        }
        if (n >= 1'000'000) {
            return small_format<16>("{:.1f}M", static_cast<double>(n) / 1e6);
        }
        if (n >= 1'000) {
            return small_format<16>("{:.1f}K", static_cast<double>(n) / 1e3);
        }
        SmallText<16> out;
        const auto res = std::to_chars(out.buf.data(), out.buf.data() + out.buf.size(), n);
        out.len = static_cast<size_t>(res.ptr - out.buf.data());
        return out;
    }

    inline SmallText<128> card_subtitle_text(const Card &card) {
        static constexpr std::array formats = {"", "{} songs", "{} albums", "{} fans"};
        if (card.count_kind == Card::Count::none) {
            SmallText<128> out;
            const size_t n = std::min(card.subtitle.size(), out.buf.size());
            std::memcpy(out.buf.data(), card.subtitle.data(), n);
            out.len = n;
            return out;
        }
        const auto num = card.count_kind == Card::Count::fans ? short_number_text(card.count) : SmallText<16>{};
        const auto count = card.count_kind == Card::Count::fans ? small_trf<48>(formats[static_cast<size_t>(card.count_kind)], std::string_view(num))
                                                                : small_trf<48>(formats[static_cast<size_t>(card.count_kind)], card.count);
        if (card.subtitle.empty()) {
            return small_format<128>("{}", std::string_view(count));
        }
        return small_format<128>("{} · {}", std::string_view(count), card.subtitle);
    }

    inline SmallText<24> format_bytes(uint64_t bytes) {
        if (bytes < 1024) {
            return small_format<24>("{} B", bytes);
        }
        const double kb = static_cast<double>(bytes) / 1024.0;
        if (kb < 1024.0) {
            return small_format<24>("{:.1f} KB", kb);
        }
        const double mb = kb / 1024.0;
        if (mb < 1024.0) {
            return small_format<24>("{:.1f} MB", mb);
        }
        return small_format<24>("{:.2f} GB", mb / 1024.0);
    }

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
    inline ui::Id item_id(ui::Ui &ui, const Track &t) {
        return ui::sub_id(ui.id(t.id), std::to_underlying(t.source));
    }
    inline ui::Id item_id(ui::Ui &ui, const Card &c) {
        return ui::sub_id(ui.id(c.id), std::to_underlying(c.source) << 8 | std::to_underlying(c.kind));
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

    // The original stage view (95b21a6) starts the highlight fade 200 ms before the lyric cue so it is visible when the vocal begins.
    // The desktop island and comment quotes follow the same highlighted line.
    inline constexpr double lyric_lead = 0.2;
    inline constexpr double lyric_release = 0.32;

    // Once the last syllable has settled, a timed line no longer needs animation frames.
    inline bool lyric_moving(const LyricLine &line, double now) {
        return !line.words.empty() && now < line.words.back().time() + line.words.back().duration() + lyric_release;
    }

    // Where the wipe of a word-timed line stands at time within text, one of its wrapped lines: px from the start
    // of text, a soft edge's width before it while it is unsung and past its end once sung.
    inline float lyric_sung_x(ui::Painter &p, const LyricLine &line, std::string_view text, float size, float soft, double time, uint8_t features = 0) {
        const int k = word_at(line, time);
        if (k < 0) {
            return -soft;
        }
        const LyricWord &word = line.words[static_cast<size_t>(k)];
        const auto from = static_cast<uint32_t>(text.data() - line.text.data()), to = from + static_cast<uint32_t>(text.size());
        const text::Shaped &shaped = p.shape(text, {.size = size, .features = features});
        auto x = [&](uint32_t byte) {
            if (byte <= from) {
                return -soft;
            }
            if (byte >= to) {
                return shaped.width * size + soft;
            }
            auto glyph = std::ranges::lower_bound(shaped.glyphs, byte - from, {}, &text::Glyph::cluster);
            return (glyph == shaped.glyphs.end() ? shaped.width : glyph->x) * size;
        };
        const float sung = word.duration() > 0 ? static_cast<float>(std::clamp((time - word.time()) / word.duration(), 0.0, 1.0)) : 1;
        return x(word.from) + (x(word.to) - x(word.from)) * sung;
    }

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
    inline std::string_view month_short(std::chrono::month month) {
        static constexpr std::array<std::string_view, 12> en{"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        static constexpr std::array<std::string_view, 12> zh{"1月", "2月", "3月", "4月", "5月", "6月", "7月", "8月", "9月", "10月", "11月", "12月"};
        const auto idx = std::clamp(unsigned(month), 1u, 12u) - 1;
        return language() == Language::zh ? zh[idx] : en[idx];
    }

    // When a post was made, as near as matters: the time today, the day this year, the date before that.
    inline SmallText<16> post_time(int64_t ms) {
        if (ms <= 0) {
            return {};
        }
        const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
        static thread_local std::chrono::sys_seconds cached_sec = std::chrono::sys_seconds::min();
        static thread_local std::chrono::year_month_day today;
        if (now != cached_sec) {
            today = local_calendar(now.time_since_epoch()).date;
            cached_sec = now;
        }
        const auto a = local_calendar(std::chrono::milliseconds(ms));
        if (a.date == today) {
            return small_format<16>("{:%R}", a.time);
        }
        if (a.date.year() == today.year()) {
            return small_format<16>("{}/{} {:%R}", unsigned(a.date.month()), unsigned(a.date.day()), a.time);
        }
        return small_format<16>("{}/{}/{}", int(a.date.year()), unsigned(a.date.month()), unsigned(a.date.day()));
    }

    // Topics (#…#) and mentions (@…), as byte ranges of s.
    inline std::vector<std::pair<size_t, size_t>> highlights(std::string_view s) {
        std::vector<std::pair<size_t, size_t>> out;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '#') {
                const size_t end = s.find('#', i + 1);
                if (end != s.npos && end - i > 1 && end - i <= 96 && s.substr(i, end - i).find('\n') == s.npos) {
                    out.emplace_back(i, end + 1);
                    i = end;
                }
            } else if (s[i] == '@') {
                // A name runs to a space or a punctuation mark, ASCII or full-width.
                size_t end = i + 1;
                while (end < s.size() && !std::string_view(" \t\n:,.!?@").contains(s[end]) && !s.substr(end).starts_with("\xef\xbc") && !s.substr(end).starts_with("\xe3\x80")) {
                    end = utf8::next(s, end);
                }
                if (end > i + 1) {
                    out.emplace_back(i, end);
                    i = end - 1;
                }
            }
        }
        return out;
    }

    // One wrapped line of s with clickable #topic# / @mention highlights; returns the full clicked token in s.
    inline std::string_view rich_line_hit(ui::Ui &ui, ui::Id line_id, float x, float y, float lh, std::string_view s, std::string_view line,
                                          const std::vector<std::pair<size_t, size_t>> &marks, ui::TextStyle style, ui::Color mark) {
        auto &p = ui.painter();
        const float baseline = y + lh * 0.72f;
        const auto from = static_cast<size_t>(line.data() - s.data()), to = from + line.size();
        size_t at = from;
        std::string_view clicked;
        for (size_t mi = 0; mi < marks.size(); ++mi) {
            const auto [ma, mb] = marks[mi];
            if (mb <= at || ma >= to) {
                continue;
            }
            const size_t a = std::max(ma, at), b = std::min(mb, to);
            if (a > at) {
                x += p.text(x, baseline, s.substr(at, a - at), style);
            }
            ui::TextStyle lit = style;
            lit.color = mark;
            const float w = p.text(x, baseline, s.substr(a, b - a), lit);
            if (w > 0) {
                const ui::Id mid = ui::sub_id(line_id, mi + 1);
                const auto it = ui.interact(mid, {x, y, w, lh});
                if (it.hovered) {
                    ui.cursor = wl::Cursor::pointer;
                }
                if (const float hot = ui.anim_zero(mid, it.hovered ? 1.f : 0.f, ui::pace::quick); hot > 0.01f) {
                    p.rect({x, baseline + 2, w, 1}, mark.with_alpha(0.65f * hot));
                }
                if (it.clicked) {
                    clicked = s.substr(ma, mb - ma);
                }
            }
            x += w;
            at = b;
        }
        if (at < to) {
            p.text(x, baseline, s.substr(at, to - at), style);
        }
        return clicked;
    }

    // The columns of a track row, and of the header above the rows.
    struct TrackColumns {
        ui::Rect index, title, album, like, duration;
    };

    inline TrackColumns track_columns(ui::Rect r, float album_k = -1.f) {
        TrackColumns c;
        r = r.inset(12, 0);
        const bool narrow = r.w < 460.f;
        c.index = ui::cut_left(r, narrow ? 34.f : 40.f);
        ui::cut_left(r, 4);
        c.duration = ui::cut_right(r, 48);
        c.like = ui::cut_right(r, narrow ? 36.f : 44.f);
        const float k = album_k < 0.f ? (r.w > 460 ? 1.f : 0.f) : std::clamp(album_k, 0.f, 1.f);
        if (k > 0.01f) {
            c.album = ui::cut_right(r, std::round(r.w * 0.36f * k));
            ui::cut_right(r, std::round(16.f * k));
        }
        c.title = r;
        return c;
    }

    // Cards in as many columns as fit. Row and column changes are animated; ordinary resizing and scrolling stay under
    // the pointer.
    struct CardGrid {
        static constexpr float gap = 20, caption = 54, reflow_ms = 280;
        ui::Ui &ui;
        ui::Id id;
        int cols, prev_cols = 1;
        float cw, ch;
        bool reflowing = false;
        CardGrid(ui::Ui &ui, ui::Id id, float width, float min_w = 150)
        : ui(ui),
          id(id) {
            cols = columns(width, min_w);
            const float prev = ui.spring_value(ui::sub_id(id, 0xc0), static_cast<float>(cols));
            prev_cols = std::max(1, static_cast<int>(std::lround(prev)));
            const float count = ui.spring(ui::sub_id(id, 0xc0), static_cast<float>(cols), reflow_ms);
            reflowing = std::abs(count - static_cast<float>(cols)) > 0.01f;
            cw = (width + gap) / count - gap;
            ch = cw + caption;
        }
        static int columns(float width, float min_w = 150) {
            return std::max(1, static_cast<int>((width + gap) / (min_w + gap)));
        }
        // The height n cards take once they have settled, without animating anything.
        static float settled_height(float width, size_t n, float min_w = 150) {
            if (!n) {
                return 0;
            }
            const auto cols = static_cast<size_t>(columns(width, min_w));
            const float cw = (width + gap) / static_cast<float>(cols) - gap;
            return static_cast<float>((n + cols - 1) / cols) * (cw + caption + gap) - gap;
        }
        float height(size_t n) const {
            if (!n) {
                return 0;
            }
            const float last = ui.spring(ui::sub_id(id, 0xc1), static_cast<float>((n - 1) / static_cast<size_t>(cols)), reflow_ms);
            return last * (ch + gap) + ch;
        }
        ui::Rect cell(float x, float y, size_t i, ui::Id item) const {
            const float target_col = static_cast<float>(i % static_cast<size_t>(cols));
            const float target_row = static_cast<float>(i / static_cast<size_t>(cols));
            if (!reflowing) {
                return {x + target_col * (cw + gap), y + target_row * (ch + gap), cw, ch};
            }
            const float init_col = static_cast<float>(i % static_cast<size_t>(prev_cols));
            const float init_row = static_cast<float>(i / static_cast<size_t>(prev_cols));
            const float col = ui.spring_from(ui::sub_id(item, 0xc0), init_col, target_col, reflow_ms);
            const float row = ui.spring_from(ui::sub_id(item, 0xc1), init_row, target_row, reflow_ms);
            return {x + col * (cw + gap), y + row * (ch + gap), cw, ch};
        }
    };

    // A page's readable content column: generous inset normally, snug on narrow windows, and centered at max_w on
    // wide monitors so grids, track lists, and headers keep balanced proportions.
    inline ui::Rect page_frame(ui::Rect r, float max_w = 1380) {
        const float pad = r.w < 680 ? 20.f : 32.f;
        ui::Rect body = r.inset(pad, 0);
        if (body.w > max_w) {
            body = ui::center(body, max_w, body.h);
        }
        return body;
    }

    // A page's title and quiet subtitle, aligned with the content column.
    inline void page_title(ui::Ui &ui, ui::Rect body, float y, std::string_view title, std::string_view subtitle = {}) {
        const auto &t = ui.theme();
        ui.label({body.x, y, body.w, 38}, title, t.style(ui::type::display, t.text, text::semibold));
        if (!subtitle.empty()) {
            ui.label({body.x, y + 42, body.w, 20}, subtitle, t.style(ui::type::label, t.text_dim));
        }
    }

    // A section heading with an optional quiet count or note beside it, sharing the same typographic baseline.
    inline void section_heading(ui::Ui &ui, float x, float y, float w, std::string_view title, std::string_view note = {}) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto style = t.style(ui::type::heading, t.text, text::semibold);
        const ui::Rect box{x, y, w, 26};
        const float tw = std::min(std::ceil(p.measure(title, style)) + 1, w);
        ui.label({x, y, tw, 26}, title, style);
        if (!note.empty() && tw + 12 < w) {
            p.text(x + tw + 8, text_baseline_in(p, box, style.size), note, t.style(ui::type::label, t.faint(), text::tabular_nums), w - tw - 8);
        }
    }

    // A dialog's heading in r's top: its title and, under it, a quieter line.
    inline void dialog_title(ui::Ui &ui, ui::Rect r, std::string_view title, std::string_view subtitle = {}, float right_reserve = 0.f) {
        const auto &t = ui.theme();
        ui.label({r.x, r.y, std::max(0.f, r.w - 40 - right_reserve), 30}, title, t.style(ui::type::title, t.text, text::semibold));
        if (!subtitle.empty()) {
            ui.label({r.x, r.y + 31, r.w, 20}, subtitle, t.style(ui::type::label, t.text_dim));
        }
    }

    // Same heading with an optional small action button tucked beside the modal's top-right close button.
    inline bool dialog_title(ui::Ui &ui, ui::Rect r, std::string_view title, std::string_view subtitle, ui::Id action_id, std::string_view action,
                             ui::ButtonKind kind = ui::ButtonKind::ghost, std::string_view icon = {}) {
        const float w = action.empty() ? 0.f : ui.button_width(action, !icon.empty());
        dialog_title(ui, r, title, subtitle, w > 0 ? w + 10.f : 0.f);
        return w > 0 && ui.button(action_id, {r.right() - 38 - w, r.y + 1, w, ui::control::small}, action, kind, icon);
    }

    // The buttons across a dialog's foot: Cancel, which closes it, and the one that goes ahead, which answers only
    // while enabled. True when that one is pressed.
    inline bool dialog_actions(ui::Ui &ui, ui::Rect r, std::string_view action, bool enabled = true, std::string_view icon = {}, ui::ButtonKind kind = ui::ButtonKind::primary) {
        const float h = ui::control::large;
        const float ok_w = std::max(96.f, ui.button_width(action, !icon.empty())), cancel_w = std::max(84.f, ui.button_width(tr("Cancel")));
        const ui::Rect ok{r.right() - ok_w, r.bottom() - h, ok_w, h};
        if (ui.button(ui.id("dialog-cancel"), {ok.x - cancel_w - 8, ok.y, cancel_w, h}, tr("Cancel"), ui::ButtonKind::ghost)) {
            ui.close_modal();
        }
        ui::Enabled possible(ui, enabled);
        return ui.button(ui.id("dialog-ok"), ok, action, kind, icon);
    }

    // Circular play/pause button whose icons morph into each other; optionally shows a loading ring while buffering.
    inline bool play_morph_button(ui::Ui &ui, ui::Id id, ui::Rect r, bool playing, float icon_size, bool accent = false, bool waiting = false) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto it = ui.interact(id, r);
        if (it.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        const auto [hot, down] = ui.feel(id, it);
        const ui::Rect disc = r.inset(-1.5f * hot + 2.f * down);
        const ui::Color bg = accent ? t.accent.mix(white, 0.08f * hot) : t.text;
        const ui::Color fg = accent ? t.on_accent() : t.bg;
        p.rect(disc, bg, disc.w / 2);
        const float morph = ui.anim(ui::sub_id(id, 1), playing ? 1.f : 0.f, 240, ui::ease::emphasized);
        {
            Fade fade(p, 1 - morph);
            p.set_zoom((icon_size - 5 * morph) / icon_size, disc.x + disc.w / 2, disc.y + disc.h / 2);
            p.icon("play-fill", ui::center(disc, icon_size, icon_size), fg);
            p.set_zoom(1);
        }
        {
            Fade fade(p, morph);
            p.set_zoom((icon_size - 5 + 5 * morph) / icon_size, disc.x + disc.w / 2, disc.y + disc.h / 2);
            p.icon("pause-fill", ui::center(disc, icon_size, icon_size), fg);
            p.set_zoom(1);
        }
        if (const float ring = ui.anim(ui::sub_id(id, 2), waiting ? 1.f : 0.f, 200); ring > 0.01f) {
            Fade fade(p, ring);
            ui.spinner(disc.inset(-4), t.accent, 2);
        }
        return it.clicked;
    }

    // With thousands separators: 12,345.
    inline SmallText<16> grouped(int n) {
        const auto digits = int_text(n);
        SmallText<16> out;
        for (size_t i = 0; i < digits.len; ++i) {
            if (i > static_cast<size_t>(n < 0) && (digits.len - i) % 3 == 0) {
                out.buf[out.len++] = ',';
            }
            out.buf[out.len++] = digits.buf[i];
        }
        return out;
    }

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
    inline void draw_snap_guides(ui::Ui &ui, ui::Id id, ui::Rect panel, float radius, float surface_w, float surface_h, DesktopSnap snap, bool dragging) {
        const float visible = ui.anim(id, dragging && (snap.x != DesktopAnchor::none || snap.y != DesktopAnchor::none) ? 1.f : 0.f, 140);
        if (visible <= 0.f) {
            return;
        }
        auto &p = ui.painter();
        const auto color = ui.theme().accent.with_alpha(visible * 0.45f);
        auto coord = [](DesktopAnchor anchor, float extent) {
            return anchor == DesktopAnchor::start ? desktop_edge : anchor == DesktopAnchor::center ? extent / 2 : extent - desktop_edge;
        };
        if (snap.x != DesktopAnchor::none) {
            p.rect({coord(snap.x, surface_w) - 0.5f, desktop_edge, 1, surface_h - 2 * desktop_edge}, color);
        }
        if (snap.y != DesktopAnchor::none) {
            p.rect({desktop_edge, coord(snap.y, surface_h) - 0.5f, surface_w - 2 * desktop_edge, 1}, color);
        }
        p.rect(panel.inset(-3), {}, radius, color.with_alpha(visible * 0.3f), 1);
    }

    // Subtle scroll-edge fade gradient when a scroll container has content scrolled past its edge.
    inline void scroll_fade(ui::Painter &p, ui::Rect r, ui::Color bg, float off, float h = 12.f, float max_a = 0.9f, bool bottom = false) {
        if (off <= 0.5f || bg.a <= 0.9f) {
            return;
        }
        const float a = std::clamp(off / 16.f, 0.f, 1.f) * max_a;
        const ui::Color solid = bg.with_alpha(a), clear = bg.with_alpha(0);
        if (bottom) {
            p.gradient({r.x, r.bottom() - h, r.w, h}, clear, solid);
        } else {
            p.gradient({r.x, r.y, r.w, h}, solid, clear);
        }
    }

} // namespace lyren
