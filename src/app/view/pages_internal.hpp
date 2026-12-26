#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/view/draw.hpp"
#include "app/view/pages.hpp"
#include "core/i18n.hpp"
#include "media/provider.hpp"

// Internal drawing and layout helpers shared across the Pages domain translation units.
namespace lyren::pages_detail {

    using ui::Align;
    using ui::hsl;
    using ui::Rect;
    using ui::TextStyle;
    namespace ease = ui::ease;
    namespace type = ui::type;
    namespace pace = ui::pace;
    namespace control = ui::control;

    // Architectural artwork for built-in lists (liked, recent, cloud, radar, daily): restrained tonal gradient with
    // fine concentric acoustic rings.
    inline void built_in_art(ui::Painter &p, const ui::Theme &t, Rect r, float hue, float radius, std::string_view icon) {
        const ui::Color top = hsl(hue, 0.42f, t.dark ? 0.30f : 0.56f);
        const ui::Color bottom = hsl(hue + 0.06f, 0.36f, t.dark ? 0.14f : 0.38f);
        p.gradient(r, top, bottom, radius);
        for (const float k : {0.14f, 0.27f}) {
            const Rect ring = r.inset(r.w * k);
            p.rect(ring, {}, ring.w / 2, white.with_alpha(t.dark ? 0.08f : 0.14f), 1);
        }
        if (!icon.empty()) {
            const float s = std::round(r.w * 0.34f);
            p.icon(icon, ui::center(r, s, s), white.with_alpha(0.92f));
        }
    }

    // Headed paragraphs laid out into caller buffers; there are only a few, and shaping is cached.
    inline float measure_prose(ui::Painter &p, const ui::Theme &t, float w, std::span<const std::pair<std::string, std::string>> sections, std::vector<std::string_view> &wrapped,
                               std::vector<size_t> &ends, float tail = 24) {
        const TextStyle body = t.style(type::body, t.text.mix(t.text_dim, 0.25f));
        const float lh = std::round(body.size * 1.75f), head_h = 36, gap = 24;
        wrapped.clear();
        ends.clear();
        ends.reserve(sections.size());
        float content = 0;
        for (size_t i = 0; i < sections.size(); ++i) {
            const auto &[head, text] = sections[i];
            const size_t start = wrapped.size();
            for (auto part : std::views::split(text, '\n')) {
                p.wrap_into(wrapped, std::string_view(part.begin(), part.end()), body.size, w);
            }
            ends.push_back(wrapped.size());
            content += (head.empty() ? 0 : head_h) + static_cast<float>(wrapped.size() - start) * lh;
            content += i + 1 < sections.size() ? gap : tail;
        }
        return content;
    }

    inline void draw_prose(ui::Ui &ui, float x, float y, float w, std::span<const std::pair<std::string, std::string>> sections, std::span<const std::string_view> wrapped,
                           std::span<const size_t> ends) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const TextStyle body = t.style(type::body, t.text.mix(t.text_dim, 0.25f));
        const float lh = std::round(body.size * 1.75f), head_h = 36, gap = 24;
        const Rect clip = ui.clip();
        size_t begin = 0;
        for (size_t i = 0; i < sections.size(); ++i) {
            if (!sections[i].first.empty()) {
                if (y + 28 > clip.y && y < clip.bottom()) {
                    ui.label({x, y + 4, w, 24}, sections[i].first, t.style(type::heading, t.text, text::semibold));
                }
                y += head_h;
            }
            for (size_t k = begin; k < ends[i]; ++k) {
                if (y + lh > clip.y && y < clip.bottom()) {
                    p.text(x, y + lh * 0.72f, wrapped[k], body, w);
                }
                y += lh;
            }
            begin = ends[i];
            y += gap;
        }
    }

    inline std::string trim_notes(std::string_view text) {
        constexpr std::string_view ws = " \t\r\n";
        const size_t first = text.find_first_not_of(ws);
        if (first == text.npos) {
            return {};
        }
        const size_t last = text.find_last_not_of(ws);
        std::string out;
        out.reserve(last - first + 1);
        for (const char ch : text.substr(first, last - first + 1)) {
            if (ch != '\r') {
                out.push_back(ch);
            }
        }
        return out;
    }

    inline std::string collapse_summary(std::string_view text) {
        std::string out;
        out.reserve(std::min<size_t>(text.size(), 256));
        bool space = false;
        for (const char raw : text) {
            const unsigned char ch = static_cast<unsigned char>(raw);
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
                space = !out.empty();
                continue;
            }
            if (out.size() >= 240 && (ch & 0xc0u) != 0x80u) {
                out += "…";
                break;
            }
            if (space) {
                out.push_back(' ');
                space = false;
            }
            out.push_back(raw);
        }
        return out;
    }

    inline std::pair<float, float> notes_modal_size(ui::Ui &u, std::string_view title, std::string_view about) {
        auto &p = u.painter();
        const auto &t = u.theme();
        const TextStyle title_style = t.style(type::title, t.text, text::semibold);
        const TextStyle body = t.style(type::body, t.text);
        const float lh = std::round(body.size * 1.75f);

        float max_line_w = p.measure(title, title_style) + 40.f;
        for (auto part : std::views::split(about, '\n')) {
            const std::string_view seg(part.begin(), part.end());
            if (!seg.empty()) {
                max_line_w = std::max(max_line_w, p.measure(seg, body));
            }
        }
        const float max_w = std::max(320.f, std::min(560.f, u.width - 64.f));
        const float min_w = std::min(400.f, max_w);
        const float w = std::clamp(std::ceil(max_line_w) + 56.f, min_w, max_w);

        const float text_w = std::max(120.f, w - 56.f);
        const size_t lines = std::max<size_t>(1, p.wrap_lines(about, body.size, text_w).size());
        const float max_h = std::max(168.f, std::min(560.f, u.height - 120.f));
        const float h = std::clamp(100.f + static_cast<float>(lines) * lh, 168.f, max_h);
        return {w, h};
    }

    inline void show_notes(ui::Ui &ui, std::string_view title, std::string_view raw_about) {
        std::string about = trim_notes(raw_about);
        if (about.empty()) {
            return;
        }
        const auto [init_w, init_h] = notes_modal_size(ui, title, about);
        struct NotesState {
            std::string title;
            std::array<std::pair<std::string, std::string>, 1> sections;
            std::vector<std::string_view> wrapped;
            std::vector<size_t> ends;
            float content_h = 0.f;
            float last_w = 0.f, last_h = 0.f, last_fs = 0.f, last_wrap_w = -1.f;
        };
        NotesState st{
            .title = std::string(title),
            .sections = {{{std::string{}, std::move(about)}}},
            .last_w = ui.width,
            .last_h = ui.height,
            .last_fs = ui.theme().fs(type::body),
        };
        ui.open_modal(init_w, init_h, [st = std::move(st)](ui::Ui &u, Rect mr) mutable {
            const float fs = u.theme().fs(type::body);
            if (u.width != st.last_w || u.height != st.last_h || fs != st.last_fs) {
                st.last_w = u.width, st.last_h = u.height, st.last_fs = fs;
                const auto [w, h] = notes_modal_size(u, st.title, st.sections[0].second);
                u.resize_modal(w, h);
                st.last_wrap_w = -1.f;
            }
            dialog_title(u, mr, st.title);
            const Rect area{mr.x, mr.y + 48, mr.w + 16, mr.h - 48};
            const float w = area.w - 16.f;
            if (std::abs(st.last_wrap_w - w) > 0.5f) {
                st.last_wrap_w = w;
                st.content_h = measure_prose(u.painter(), u.theme(), w, st.sections, st.wrapped, st.ends, 0);
            }
            const float off = u.begin_scroll(u.id("list-notes"), area, st.content_h);
            draw_prose(u, area.x, area.y - off, w, st.sections, st.wrapped, st.ends);
            u.end_scroll();
        });
    }

    inline std::string_view source_short_label(const Providers &providers, Source source, std::string_view instance) {
        if (const auto *entry = providers.entry(source, instance)) {
            return lyren::tr(entry->short_name);
        }
        return instance.empty() ? lyren::tr(platform(source).short_name) : instance;
    }

    inline SmallText<24> format_listen_time(int64_t seconds) {
        if (seconds <= 0) {
            return small_format<24>("0m");
        }
        const std::chrono::hh_mm_ss duration{std::chrono::seconds{seconds}};
        const auto hours = duration.hours().count(), mins = duration.minutes().count();
        if (hours > 0) {
            return mins > 0 ? small_format<24>("{}h {:02}m", hours, mins) : small_format<24>("{}h", hours);
        }
        return mins > 0 ? small_format<24>("{}m", mins) : small_format<24>("{}s", seconds);
    }

    inline SmallText<8> date_label(std::chrono::year_month_day day) {
        return small_format<8>("{}/{}", static_cast<unsigned>(day.month()), static_cast<unsigned>(day.day()));
    }

    // Smoothly morphs a button between a labelled pill (compact == 0) and an icon-only circle (compact == 1).
    inline bool morph_button(ui::Ui &ui, ui::Id id, ui::Rect r, std::string_view label, ui::ButtonKind kind, std::string_view icon, float compact, float full_w) {
        const float ck = std::clamp(compact, 0.f, 1.f);
        if (ck <= 0.01f) {
            return ui.button(id, {r.x, r.y, full_w, r.h}, label, kind, icon);
        }
        if (ck >= 0.99f) {
            return ui.button(id, {r.x, r.y, r.h, r.h}, {}, kind, icon, label);
        }
        const float w = std::round(std::lerp(full_w, r.h, ck));
        const ui::Rect box{r.x, r.y, w, r.h};
        const bool clicked = ui.button(id, box, {}, kind, {});
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const float text_a = smooth01((0.65f - ck) / 0.65f);
        const ui::Color fg = kind == ui::ButtonKind::tonal ? t.accent : t.text;
        const auto st = t.style(ui::type::label, fg.with_alpha(text_a), text::medium);
        const float tw = p.measure(label, st);
        const float icon_x = std::lerp(box.x + (full_w - tw - 22.f) * 0.5f, box.x + (box.w - 16.f) * 0.5f, ck);
        ui.push_clip(box);
        p.icon(icon, {icon_x, box.y + (box.h - 16.f) * 0.5f, 16.f, 16.f}, fg);
        if (text_a > 0.01f) {
            p.text_in({icon_x + 22.f, box.y, tw + 1.f, box.h}, label, st);
        }
        ui.pop_clip();
        return clicked;
    }

    // Latches a narrow-layout flag immediately on overflow (margin < 0) with a 24px dead band before expanding back.
    inline void latch_margin(bool &flag, bool reset, float margin) {
        if (reset) {
            flag = margin < 0.f;
        } else if (margin < 0.f) {
            flag = true;
        } else if (margin > 24.f) {
            flag = false;
        }
    }

    struct HeaderLayout {
        float ck = 0.f, sk = 0.f;
        float art_d = 148.f, btn_h = control::large;
        float tx = 0.f, tw = 0.f;
        float action_x = 0.f, action_y = 0.f;
        float wide_tw = 0.f, compact_tw = 0.f;
        bool new_visit = false;
    };

    inline HeaderLayout resolve_header(ui::Ui &ui, Rect r, Rect frame, float wide_actions_w, float compact_actions_w, uint64_t visit, uint64_t &last_visit, bool &compact_flag,
                                       bool &stacked_flag, ui::Id compact_id, ui::Id stacked_id) {
        HeaderLayout lay;
        lay.new_visit = last_visit != visit;
        if (lay.new_visit) {
            last_visit = visit;
        }
        lay.wide_tw = frame.w - 148.f - 28.f;
        lay.compact_tw = frame.w - 116.f - 20.f;
        latch_margin(compact_flag, lay.new_visit, std::min(r.w - 680.f, lay.wide_tw - wide_actions_w));
        latch_margin(stacked_flag, lay.new_visit, lay.compact_tw - compact_actions_w);
        if (stacked_flag) {
            compact_flag = true;
        }
        lay.ck = ui.spring(ui::sub_id(compact_id, visit), compact_flag ? 1.f : 0.f, 260.f);
        lay.sk = ui.spring(ui::sub_id(stacked_id, visit), stacked_flag ? 1.f : 0.f, 220.f);
        lay.art_d = std::round(std::lerp(std::lerp(148.f, 116.f, lay.ck), 84.f, lay.sk));
        lay.btn_h = std::round(std::lerp(control::large, control::medium, lay.ck));
        lay.tx = frame.x + lay.art_d + std::round(std::lerp(28.f, 20.f, lay.ck));
        lay.tw = std::max(0.f, frame.right() - lay.tx);
        const float cov_bottom = r.y + 28.f + lay.art_d;
        // Two-phase L-curve: drop below cover before sliding left (and reverse on unstack), avoiding cover overlap.
        const float y_k = smooth01(lay.sk / 0.45f);
        const float x_k = smooth01((lay.sk - 0.30f) / 0.70f);
        lay.action_x = std::round(std::lerp(lay.tx, frame.x, x_k));
        lay.action_y = std::round(std::lerp(cov_bottom - lay.btn_h, cov_bottom + 14.f, y_k));
        return lay;
    }

} // namespace lyren::pages_detail
