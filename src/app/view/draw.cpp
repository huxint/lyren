#include "app/view/draw.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>

#include "core/i18n.hpp"
#include "core/time.hpp"
#include "core/utf8.hpp"

namespace lyren {

    SmallText<64> audio_spec_label(std::string_view codec, int bit_depth, uint32_t rate, int bitrate_kbps) {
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
            out.len = static_cast<uint32_t>(res.out - out.buf.data());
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

    SmallText<16> short_number_text(int64_t n) {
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
        out.len = static_cast<uint32_t>(res.ptr - out.buf.data());
        return out;
    }

    SmallText<128> card_subtitle_text(const Card &card) {
        static constexpr std::array formats = {"", "{} songs", "{} albums", "{} fans"};
        if (card.count_kind == Card::Count::none) {
            return small_format<128>("{}", card.subtitle);
        }
        const auto num = card.count_kind == Card::Count::fans ? short_number_text(card.count) : SmallText<16>{};
        const auto count = card.count_kind == Card::Count::fans ? small_trf<48>(formats[static_cast<size_t>(card.count_kind)], std::string_view(num))
                                                                : small_trf<48>(formats[static_cast<size_t>(card.count_kind)], card.count);
        if (card.subtitle.empty()) {
            return small_format<128>("{}", std::string_view(count));
        }
        return small_format<128>("{} · {}", std::string_view(count), card.subtitle);
    }

    SmallText<24> format_bytes(uint64_t bytes) {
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

    float lyric_sung_x(ui::Painter &p, const LyricLine &line, std::string_view text, float size, float soft, double time, uint8_t features) {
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

    std::string_view month_short(std::chrono::month month) {
        static constexpr std::array<std::string_view, 12> en{"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        static constexpr std::array<std::string_view, 12> zh{"1月", "2月", "3月", "4月", "5月", "6月", "7月", "8月", "9月", "10月", "11月", "12月"};
        const auto idx = std::clamp(unsigned(month), 1u, 12u) - 1;
        return language() == Language::zh ? zh[idx] : en[idx];
    }

    SmallText<16> post_time(int64_t ms) {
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

    HighlightList highlights(std::string_view s) {
        HighlightList out;
        for (size_t i = 0; i < s.size() && out.size() < out.capacity(); ++i) {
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

    std::string_view rich_line_hit(ui::Ui &ui, ui::Id line_id, float x, float y, float lh, std::string_view s, std::string_view line,
                                   std::span<const std::pair<size_t, size_t>> marks, ui::TextStyle style, ui::Color mark) {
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

    TrackColumns track_columns(ui::Rect r, float album_k) {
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

    CardGrid::CardGrid(ui::Ui &ui, ui::Id id, float width, float cell_min_w)
    : ui(ui),
      id(id) {
        cols = columns(width, cell_min_w);
        const float prev = ui.spring_value(ui::sub_id(id, 0xc0), static_cast<float>(cols));
        prev_cols = std::max(1, static_cast<int>(std::lround(prev)));
        const float count = ui.spring(ui::sub_id(id, 0xc0), static_cast<float>(cols), reflow_ms);
        reflowing = std::abs(count - static_cast<float>(cols)) > 0.01f;
        cw = (width + gap) / count - gap;
        ch = cw + caption;
    }

    float CardGrid::settled_height(float width, size_t n, float cell_min_w) {
        if (!n) {
            return 0;
        }
        const auto cols = static_cast<size_t>(columns(width, cell_min_w));
        const float cw = (width + gap) / static_cast<float>(cols) - gap;
        return static_cast<float>((n + cols - 1) / cols) * (cw + caption + gap) - gap;
    }

    float CardGrid::height(size_t n) const {
        if (!n) {
            return 0;
        }
        const float last = ui.spring(ui::sub_id(id, 0xc1), static_cast<float>((n - 1) / static_cast<size_t>(cols)), reflow_ms);
        return last * (ch + gap) + ch;
    }

    ui::Rect CardGrid::cell(float x, float y, size_t i, ui::Id item) const {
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

    ui::Rect page_frame(ui::Rect r, float max_w) {
        const float pad = r.w < 680 ? 20.f : 32.f;
        ui::Rect body = r.inset(pad, 0);
        if (body.w > max_w) {
            body = ui::center(body, max_w, body.h);
        }
        return body;
    }

    void page_title(ui::Ui &ui, ui::Rect body, float y, std::string_view title, std::string_view subtitle) {
        const auto &t = ui.theme();
        ui.label({body.x, y, body.w, 38}, title, t.style(ui::type::display, t.text, text::semibold));
        if (!subtitle.empty()) {
            ui.label({body.x, y + 42, body.w, 20}, subtitle, t.style(ui::type::label, t.text_dim));
        }
    }

    void section_heading(ui::Ui &ui, float x, float y, float w, std::string_view title, std::string_view note) {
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

    void dialog_title(ui::Ui &ui, ui::Rect r, std::string_view title, std::string_view subtitle, float right_reserve) {
        const auto &t = ui.theme();
        ui.label({r.x, r.y, std::max(0.f, r.w - 40 - right_reserve), 30}, title, t.style(ui::type::title, t.text, text::semibold));
        if (!subtitle.empty()) {
            ui.label({r.x, r.y + 31, r.w, 20}, subtitle, t.style(ui::type::label, t.text_dim));
        }
    }

    bool dialog_title(ui::Ui &ui, ui::Rect r, std::string_view title, std::string_view subtitle, ui::Id action_id, std::string_view action, ui::ButtonKind kind,
                      std::string_view icon) {
        const float w = action.empty() ? 0.f : ui.button_width(action, !icon.empty());
        dialog_title(ui, r, title, subtitle, w > 0 ? w + 10.f : 0.f);
        return w > 0 && ui.button(action_id, {r.right() - 38 - w, r.y + 1, w, ui::control::small}, action, kind, icon);
    }

    bool dialog_actions(ui::Ui &ui, ui::Rect r, std::string_view action, bool enabled, std::string_view icon, ui::ButtonKind kind) {
        const float h = ui::control::large;
        const float ok_w = std::max(96.f, ui.button_width(action, !icon.empty())), cancel_w = std::max(84.f, ui.button_width(tr("Cancel")));
        const ui::Rect ok{r.right() - ok_w, r.bottom() - h, ok_w, h};
        if (ui.button(ui.id("dialog-cancel"), {ok.x - cancel_w - 8, ok.y, cancel_w, h}, tr("Cancel"), ui::ButtonKind::ghost)) {
            ui.close_modal();
        }
        ui::Enabled possible(ui, enabled);
        return ui.button(ui.id("dialog-ok"), ok, action, kind, icon);
    }

    bool play_morph_button(ui::Ui &ui, ui::Id id, ui::Rect r, bool playing, float icon_size, bool accent, bool waiting) {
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

    SmallText<16> grouped(int n) {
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

    void draw_snap_guides(ui::Ui &ui, ui::Id id, ui::Rect panel, float radius, float surface_w, float surface_h, DesktopSnap snap, bool dragging) {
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

} // namespace lyren
