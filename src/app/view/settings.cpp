#include "app/view/settings.hpp"

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <inplace_vector>
#include <numbers>

#include "app/images.hpp"
#include "app/model/accounts.hpp"
#include "app/model/browser.hpp"
#include "app/model/library.hpp"
#include "app/model/playback.hpp"
#include "app/model/updates.hpp"
#include "app/view/account_dialog.hpp"
#include "app/view/desktop.hpp"
#include "app/view/dialogs.hpp"
#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"
#include "local/local.hpp"
#include "sys/gnome_extension.hpp"

namespace lyren {

    using ui::Align;
    using ui::Rect;
    namespace type = ui::type;
    namespace pace = ui::pace;
    namespace control = ui::control;

    namespace {
        // Lyric colours that read over a wallpaper.
        constexpr std::array<std::string_view, 5> sung_colors{"#ffffff", "#ffd166", "#ff8fab", "#7ee0e6", "#9be9a8"};
        constexpr std::array<std::string_view, 4> rest_colors{"#ffffff", "#c9c9d2", "#ffe7ad", "#cdeaff"};
        constexpr std::string_view outline_on = "\"#000000a0\"", outline_off = "\"#00000000\"";
        constexpr std::array<int, 4> text_sizes{13, 14, 15, 16};
        constexpr std::array<double, 2> motions{1, 1.5};
        constexpr std::array<int, 6> frame_rates{0, 30, 60, 90, 120, 144};
        constexpr std::array<int, 5> crossfade_seconds{0, 1, 2, 3, 6};
        constexpr std::array<double, 6> scroll_speeds{0.5, 0.75, 1.0, 1.5, 2.0, 3.0};

        template <class R, class T>
        int find_index(const R &range, const T &value) {
            const auto it = std::ranges::find(range, value);
            return it == std::ranges::end(range) ? -1 : static_cast<int>(it - std::ranges::begin(range));
        }

        struct Category {
            std::string_view icon, title;
        };
        constexpr std::array<Category, 5> categories{{
            {"layout-grid", "Appearance"},
            {"headphones", "Playback"},
            {"captions", "Lyrics"},
            {"music", "Services"},
            {"settings", "General"},
        }};

        bool same_color(std::string_view a, std::string_view b) {
            auto x = ui::parse_color(a), y = ui::parse_color(b);
            return x && y && *x == *y;
        }

        constexpr float eq_pop_pad = 8.f, eq_pop_col_gap = 6.f, eq_pop_row_gap = 4.f, eq_pop_cell_h = 38.f;

        // Smooth Catmull-Rom frequency response curve over the 10 octave EQ bands, drawn with rotated rects (zero heap allocation).
        void draw_eq_curve(ui::Painter &p, Rect plot, std::span<const float, audio::eq_band_count> bands, float min_db, float max_db, float thick, ui::Color color,
                           int subdivisions) {
            if (plot.w <= 1.f || plot.h <= 1.f || color.a * p.alpha() <= 1.f / 512.f) {
                return;
            }
            std::array<float, audio::eq_band_count> ys{};
            for (size_t i = 0; i < audio::eq_band_count; ++i) {
                ys[i] = plot.y + (1.f - std::clamp((bands[i] - min_db) / (max_db - min_db), 0.f, 1.f)) * plot.h;
            }
            const float step_x = plot.w / static_cast<float>(audio::eq_band_count - 1), half_t = thick * 0.5f;
            float px = plot.x, py = ys[0];
            for (size_t i = 0; i + 1 < audio::eq_band_count; ++i) {
                const float y0 = ys[i > 0 ? i - 1 : 0], y1 = ys[i], y2 = ys[i + 1], y3 = ys[i + 2 < audio::eq_band_count ? i + 2 : audio::eq_band_count - 1];
                for (int s = 1; s <= subdivisions; ++s) {
                    const float u = static_cast<float>(s) / static_cast<float>(subdivisions), u2 = u * u, u3 = u2 * u;
                    const float raw_y = 0.5f * (2.f * y1 + (-y0 + y2) * u + (2.f * y0 - 5.f * y1 + 4.f * y2 - y3) * u2 + (-y0 + 3.f * y1 - 3.f * y2 + y3) * u3);
                    const float nx = plot.x + (static_cast<float>(i) + u) * step_x, ny = std::clamp(raw_y, plot.y, plot.bottom());
                    const float dx = nx - px, dy = ny - py, len = std::hypot(dx, dy);
                    if (len > 1e-4f) {
                        const float seg_w = len + half_t;
                        p.rect({(px + nx - seg_w) * 0.5f, (py + ny) * 0.5f - half_t, seg_w, thick}, color, half_t, {}, 0.f, std::atan2(dy, dx));
                    }
                    px = nx;
                    py = ny;
                }
            }
        }
    } // namespace

    // Layout builder for grouped setting cards shared across all five tabs.
    struct SettingsPage::Rows {
        SettingsPage &page;
        ui::Ui &ui;
        float x, y, w, radius;
        double entered_at;
        ui::Color card_fill;
        int card_index = 0;
        float card_dy = 0;
        float extra_dy = 0;

        bool visible(Rect rr) const {
            const Rect clip = ui.clip();
            return rr.bottom() >= clip.y && rr.y <= clip.bottom();
        }

        Rect row(float h, bool first, bool last) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            if (first) {
                if (card_index > 0) {
                    y += 16;
                }
                const float c_in = ui.cascade(entered_at, card_index++, pace::arrive);
                card_dy = (1 - c_in) * 8;
            }
            const Rect rr{x, y + card_dy + extra_dy, w, h};
            if (visible(rr)) {
                p.rect(rr, card_fill, {first ? radius : 0, first ? radius : 0, last ? radius : 0, last ? radius : 0});
                if (!first) {
                    p.rect({x + 20, rr.y, w - 40, 1}, t.line(0.65f));
                }
            }
            y += h;
            return rr;
        }

        void caption(Rect rr, std::string_view title, std::string_view hint, float control_w, float alpha = 1) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            const float tw = std::max(0.f, rr.w - 40 - control_w - (control_w > 0 ? 16.f : 0.f));
            if (hint.empty()) {
                ui.label({rr.x + 20, rr.y, tw, rr.h}, title, t.style(type::body, t.text.with_alpha(alpha)));
                return;
            }
            const auto [b1, b2] = two_line_baselines(p, rr, t.fs(type::body), t.fs(type::caption), 4.f);
            p.text(rr.x + 20, b1, title, t.style(type::body, t.text.with_alpha(alpha)), tw);
            p.text(rr.x + 20, b2, hint, t.style(type::caption, t.text_dim.with_alpha(alpha)), tw);
        }

        bool toggle(std::string_view id, std::string_view title, std::string_view hint, bool &on, bool first, bool last, bool enabled = true) {
            const Rect rr = row(hint.empty() ? 56 : 68, first, last);
            if (!visible(rr)) {
                return false;
            }
            const ui::Id tid = ui.id(id);
            const float a = ui.anim(ui::sub_id(tid, 0xe1), enabled ? 1 : 0.4f, pace::steady);
            caption(rr, title, hint, 44, a);
            Fade dim(ui.painter(), a);
            ui::Enabled live(ui, enabled, 1);
            return ui.toggle(tid, {rr.right() - 64, rr.y + (rr.h - 24) / 2, 44, 24}, on);
        }

        void bool_setting(std::string_view id, std::string_view title, std::string_view hint, bool current, std::string_view section, std::string_view key, bool first, bool last,
                          bool enabled = true) {
            bool on = current;
            if (toggle(id, title, hint, on, first, last, enabled)) {
                page.shell_.set_setting(section, key, on ? "true" : "false");
            }
        }

        bool segmented(std::string_view id, std::string_view title, std::string_view hint, std::span<const std::string_view> labels, int &selected, bool first, bool last,
                       bool enabled = true) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            float widest = 0;
            for (auto l : labels) {
                widest = std::max(widest, p.measure(l, t.style(type::label, {}, text::medium)));
            }
            const float ideal = (widest + 28) * static_cast<float>(labels.size());
            const float label_w = std::max(p.measure(title, t.style(type::body, {})), p.measure(hint, t.style(type::caption, {})));
            const bool stacked = w - 40 - ideal - 20 < std::min(label_w, 180.f);
            const float head_h = hint.empty() ? 42.f : 56.f;
            const Rect rr = row(stacked ? head_h + 48 : (hint.empty() ? 56 : 68), first, last);
            if (!visible(rr)) {
                return false;
            }
            const ui::Id sid = ui.id(id);
            const float a = ui.anim(ui::sub_id(sid, 0xe1), enabled ? 1 : 0.4f, pace::steady);
            const float cw = std::min(ideal, w * 0.62f);
            caption(stacked ? Rect{rr.x, rr.y + 4, rr.w, head_h} : rr, title, hint, stacked ? 0 : cw, a);
            Fade dim(p, a);
            ui::Enabled live(ui, enabled, 1);
            const Rect ctrl = stacked ? Rect{rr.x + 20, rr.y + head_h + 4, rr.w - 40, 32} : Rect{rr.right() - 20 - cw, rr.y + (rr.h - 32) / 2, cw, 32};
            return ui.segmented(sid, ctrl, labels, selected);
        }

        struct Noop {
            void operator()(auto &&...) const {}
        };

        template <class Display, class OnChange = Noop, class OnCommit = Noop>
        float slider(std::string_view id, std::string_view title, std::string_view hint, double current, double low, double high, double step, double default_value,
                     Display &&display, std::string_view section, std::string_view key, bool first, bool last, float alpha = 1.f, bool enabled = true, float label_w = 46.f,
                     std::optional<double> center_value = std::nullopt, float snap_zone = 0.f, OnChange &&on_change = {}, OnCommit &&on_commit = {}) {
            const auto &t = ui.theme();
            const Rect rr = row(hint.empty() ? 56 : 68, first, last);
            const ui::Id slider_id = ui.id(id);
            const bool has_draft = page.drag_slider_ == slider_id;
            if (!visible(rr) && !has_draft && !ui.is_active(slider_id)) {
                return static_cast<float>(current);
            }
            const float cw = std::min(260.f, w * 0.48f), lw = std::ceil(label_w * (t.font_size / 14.f));
            caption(rr, title, hint, cw, alpha);
            Fade dim(ui.painter(), alpha);
            ui::Enabled live(ui, enabled, 1);

            auto quant = [&](double v) {
                double q = std::clamp(std::round(v / step) * step, low, high);
                return std::abs(q) < 1e-6 ? 0.0 : q;
            };
            auto to_norm = [&](double v) {
                return static_cast<float>(std::clamp((v - low) / (high - low), 0.0, 1.0));
            };
            float value = has_draft ? page.drag_value_ : to_norm(current);
            const Rect track{rr.right() - 20.f - cw, rr.y + (rr.h - 24.f) * 0.5f, std::max(40.f, cw - lw - 8.f), 24.f};
            const Rect val_r{rr.right() - 20.f - lw, track.y, lw, 24.f};
            bool reset = false;
            const bool changed =
                ui.fader(slider_id, track, value, center_value ? std::optional<float>{to_norm(*center_value)} : std::nullopt, snap_zone, to_norm(default_value), &reset);
            double result = quant(low + static_cast<double>(value) * (high - low));
            bool commit = reset || (!ui.is_active(slider_id) && (changed || has_draft));
            if (changed && !reset) {
                page.drag_slider_ = slider_id;
                page.drag_value_ = value;
                on_change(result);
            }

            const ui::Id val_id = ui::sub_id(slider_id, 0x76);
            const bool can_reset = std::abs(result - default_value) > step * 0.25;
            const auto vit = ui.interact(val_id, val_r);
            if (can_reset && vit.hovered) {
                ui.cursor = wl::Cursor::pointer;
                if (!vit.held) {
                    ui.tooltip(val_id, val_r, lyren::tr("Reset"));
                }
            }
            ui.label(val_r, display(result),
                     t.style(type::label, t.text_dim.mix(t.text, ui.anim_zero(val_id, can_reset && vit.hovered ? 1.f : 0.f, pace::quick)), text::tabular_nums), Align::right);
            if (!commit && can_reset && vit.clicked) {
                result = default_value;
                commit = true;
            } else if (!commit && !ui.is_active(slider_id) && !ui.menu_open() && !page.eq_popover_open_) {
                if (const int steps = page.wheel_steps(ui, slider_id, {track.x, rr.y + 4.f, rr.right() - 20.f - track.x, rr.h - 8.f}, 24.f); steps != 0) {
                    if (const double next = quant(result - static_cast<double>(steps) * step); std::abs(next - result) > 1e-6) {
                        result = next;
                        commit = true;
                    }
                }
            }
            if (commit) {
                page.shell_.set_setting(section, key, step >= 0.5 ? std::format("{:.1f}", result) : std::format("{:.2f}", result));
                if (page.drag_slider_ == slider_id) {
                    page.drag_slider_ = 0;
                }
                on_change(result);
                on_commit();
            }
            return static_cast<float>(commit || changed || has_draft ? result : current);
        }

        bool button(std::string_view id, std::string_view title, std::string_view hint, std::string_view label, std::string_view icon, bool first, bool last) {
            const Rect rr = row(hint.empty() ? 56 : 68, first, last);
            if (!visible(rr)) {
                return false;
            }
            const float bw = ui.button_width(label, !icon.empty());
            caption(rr, title, hint, bw);
            return ui.button(ui.id(id), {rr.right() - 20 - bw, rr.y + (rr.h - control::medium) / 2, bw, control::medium}, label, ui::ButtonKind::secondary, icon);
        }

        struct Picker {
            Rect pill{};
            ui::Id id = 0;
            bool clicked = false;
            bool shown = false;
        };

        Picker picker(std::string_view id, std::string_view title, std::string_view hint, std::string_view value, bool first, bool last, float max_cw = 200.f,
                      uint8_t value_features = text::medium, float alpha = 1.f, bool enabled = true, bool open = false, std::string_view trail = "chevrons-up-down") {
            const Rect rr = row(hint.empty() ? 56 : 68, first, last);
            const ui::Id pid = ui.id(id);
            if (!visible(rr)) {
                return {.id = pid};
            }
            const float cw = ui.select_width(value, 72.f, std::min(max_cw, w * 0.46f), value_features, {}, !trail.empty());
            Fade dim(ui.painter(), alpha);
            ui::Enabled live(ui, enabled, 1);
            caption(rr, title, hint, cw);
            const Rect pill{rr.right() - 20 - cw, rr.y + (rr.h - control::medium) / 2, cw, control::medium};
            const bool clicked = ui.select(pid, pill, value, value_features, {}, open, trail);
            return {.pill = pill, .id = pid, .clicked = clicked, .shown = true};
        }

        std::optional<int> wheel_choice(const Picker &pk, int count, int selected, bool enabled = true) {
            if (!pk.shown || !enabled || count <= 1 || ui.menu_open() || page.eq_popover_open_) {
                return std::nullopt;
            }
            const int steps = page.wheel_steps(ui, pk.id, pk.pill, 36.f);
            if (steps == 0) {
                return std::nullopt;
            }
            const int base = selected < 0 ? (steps > 0 ? -1 : count) : selected;
            const int next = std::clamp(base + steps, 0, count - 1);
            if (next == selected) {
                return std::nullopt;
            }
            return next;
        }

        template <class BuildMenu, class OnPick>
        void choice(std::string_view id, std::string_view title, std::string_view hint, std::string_view current, int count, int selected, BuildMenu &&build_menu, OnPick &&on_pick,
                    bool first, bool last, float max_cw = 180.f, uint8_t value_features = text::medium) {
            const auto pk = picker(id, title, hint, current, first, last, max_cw, value_features);
            if (pk.clicked) {
                ui.open_menu(pk.pill.right(), pk.pill.bottom() + 6, build_menu(), true, pk.id);
            } else if (const auto next = wheel_choice(pk, count, selected)) {
                on_pick(static_cast<size_t>(*next));
            }
        }

        template <class OnPick>
        void dropdown(std::string_view id, std::string_view title, std::string_view hint, std::span<const std::string_view> labels, int selected, std::string_view fallback,
                      OnPick on_pick, bool first, bool last, float max_cw = 180.f, uint8_t value_features = text::medium, std::span<const std::string_view> details = {}) {
            const std::string_view current = selected >= 0 && static_cast<size_t>(selected) < labels.size() ? labels[static_cast<size_t>(selected)] : fallback;
            choice(
                id, title, hint, current, static_cast<int>(labels.size()), selected,
                [&] {
                    std::vector<ui::MenuItem> menu;
                    menu.reserve(labels.size());
                    for (size_t i = 0; i < labels.size(); ++i) {
                        menu.push_back({.label = std::string(labels[i]),
                                        .action =
                                            [on_pick, i] {
                                                on_pick(i);
                                            },
                                        .checked = static_cast<int>(i) == selected,
                                        .detail = i < details.size() ? std::string(details[i]) : std::string{}});
                    }
                    return menu;
                },
                on_pick, first, last, max_cw, value_features);
        }

        template <class Paint>
        int swatches(std::string_view id, std::string_view title, std::string_view hint, size_t count, int chosen, bool first, bool last, Paint &&paint,
                     std::span<const std::string_view> tips = {}) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            const float n = static_cast<float>(count);
            const float label_w = std::max(p.measure(title, t.style(type::body, {})), p.measure(hint, t.style(type::caption, {})));
            const bool stacked = w - 40 - std::min(label_w, w * 0.4f) - 24 < n * 22 + (n - 1) * 6;
            const float head_h = hint.empty() ? 42.f : 56.f;
            const Rect rr = row(stacked ? head_h + 44 : (hint.empty() ? 56 : 68), first, last);
            if (!visible(rr)) {
                return -1;
            }
            const float avail = rr.w - 40 - (stacked ? 0 : std::min(label_w, rr.w * 0.42f) + 24);
            const float d = std::clamp((avail - 6 * (n - 1)) / n, 18.f, 24.f);
            const float gap = std::clamp((avail - d * n) / std::max(n - 1, 1.f), 6.f, 12.f);
            const float span = d * n + gap * (n - 1);
            const float x0 = stacked ? rr.x + 20 : rr.right() - 20 - span;
            const float cy = rr.y + (stacked ? head_h + 18 : rr.h / 2);
            caption(stacked ? Rect{rr.x, rr.y + 4, rr.w, head_h} : rr, title, hint, stacked ? 0 : span);
            int clicked = -1;
            ui.push_id(ui.id(id));
            const float ring_x = x0 + ui.spring(ui.id("ring-x"), static_cast<float>(std::max(chosen, 0)), pace::glide, 0.18f) * (d + gap);
            const float ring_a = ui.anim(ui.id("ring-a"), chosen >= 0 ? 1 : 0, pace::quick);
            for (size_t i = 0; i < count; ++i) {
                const Rect s{x0 + static_cast<float>(i) * (d + gap), cy - d / 2, d, d};
                const ui::Id sid = ui.id(static_cast<uint64_t>(i));
                const auto it = ui.interact(sid, s.inset(-3));
                if (it.hovered) {
                    ui.cursor = wl::Cursor::pointer;
                    if (!it.held && i < tips.size() && !tips[i].empty()) {
                        ui.tooltip(sid, s, tips[i]);
                    }
                }
                const auto [hot, down] = ui.feel(sid, it, pace::quick);
                const Rect face = s.inset(-1.8f * hot + 1.2f * down);
                paint(i, face);
                p.rect(face, {}, face.w / 2, t.text.with_alpha(0.16f + 0.14f * hot), 1);
                if (it.clicked) {
                    clicked = static_cast<int>(i);
                }
            }
            if (ring_a > 0) {
                p.rect({ring_x - 4, cy - d / 2 - 4, d + 8, d + 8}, {}, d / 2 + 4, t.text.with_alpha(0.88f * ring_a), 2);
            }
            ui.pop_id();
            return clicked;
        }

        bool preview(ui::Id id, Rect tile, bool selected, Rect label, std::string_view name, auto paint) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            const Rect hit{tile.x, tile.y, tile.w, std::max(tile.h, label.bottom() - tile.y)};
            const auto it = ui.interact(id, hit);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const auto [hot, down] = ui.feel(id, it, pace::steady);
            const float lit = ui.anim(ui::sub_id(id, 1), selected ? 1 : 0, pace::steady);
            const Rect lifted = Rect{tile.x, tile.y - 2.5f * hot, tile.w, tile.h}.inset(down * 1.2f);
            paint(lifted);
            p.rect(lifted.inset(-3), {}, 14, t.accent.with_alpha(lit), 2);
            if (lit > 0.01f) {
                const float pop = ui.spring(ui::sub_id(id, 0xbb), lit > 0.5f ? 1.f : 0.4f, 240, 0.35f);
                const float sz = 20 * std::clamp(pop, 0.4f, 1.15f);
                const Rect badge = ui::center({lifted.right() - 28, lifted.y + 8, 20, 20}, sz, sz);
                Fade fade(p, lit);
                p.rect(badge, t.accent, sz / 2);
                p.icon("check", ui::center(badge, sz * 0.56f, sz * 0.56f), t.on_accent());
            }
            ui.label(label, name, t.style(type::label, t.text_dim.mix(t.text, std::max(lit, 0.5f * hot)), selected ? text::medium : 0), Align::center);
            return it.clicked;
        }
    };

    struct SettingsPage::FontSlot {
        enum class Kind : uint8_t {
            latin,
            cjk,
            numeric,
            lyrics
        };
        Kind kind;
        std::string_view row_id, title, hint, key, fallback, sample;
        std::string text::FontSpec::*member;
        std::inplace_vector<std::string_view, 4> filters;
    };

    void SettingsPage::open_font_picker(ui::Ui &ui, const FontSlot &spec) {
        if (!system_fonts_) {
            if (font_scan_thread_.joinable()) {
                font_scan_thread_.join();
                system_fonts_ = std::move(scanned_fonts_);
            } else {
                system_fonts_ = std::make_shared<const std::vector<text::FontInfo>>(text::list_system_fonts());
            }
        }
        auto matches_tag = [](const text::FontInfo &f, std::string_view tag) {
            return tag == "All" || (tag == "CJK" && f.cjk) || (tag == "Mono" && f.mono) || (tag == "Serif" && f.serif) || (tag == "Sans" && !f.serif && !f.mono);
        };
        const std::string &initial = env_.config.theme.fonts.*(spec.member);
        int init_filter = 0;
        if (!initial.empty()) {
            if (auto it = std::ranges::find(*system_fonts_, initial, &text::FontInfo::family); it != system_fonts_->end() && !matches_tag(*it, spec.filters[0])) {
                if (auto all = std::ranges::find(spec.filters, std::string_view("All")); all != spec.filters.end()) {
                    init_filter = static_cast<int>(all - spec.filters.begin());
                }
            }
        }
        struct State {
            std::string draft;
            std::string query, cached_query;
            std::vector<const text::FontInfo *> matches;
            int filter = 0, cached_filter = -1;
            int kbd_idx = -1;
            float last_px = -1.f, last_py = -1.f;
            bool focus_search = true;
            bool scroll_to_current = true;
        };
        const float init_w = ui.width >= 720 ? std::min(680.f, ui.width - 40) : std::min(460.f, ui.width - 40);
        const float init_h = std::min(536.f, ui.height - 64);
        auto state = std::make_shared<State>(State{.draft = initial, .filter = init_filter});
        ui.open_modal(init_w, init_h, [this, &spec, matches_tag, fonts = system_fonts_, state = std::move(state)](ui::Ui &u, Rect r) mutable {
            State &st = *state;
            auto &p = u.painter();
            const auto &t = u.theme();
            const std::string &current = env_.config.theme.fonts.*(spec.member);
            const std::string_view default_label = lyren::tr(spec.fallback);

            auto stage = [&](std::string_view fam) {
                if (st.draft == fam) {
                    return;
                }
                st.draft.assign(fam);
                if (st.draft == current) {
                    shell_.preview_fonts(std::nullopt);
                } else {
                    text::FontSpec next = env_.config.theme.fonts;
                    next.*(spec.member) = st.draft;
                    shell_.preview_fonts(std::move(next));
                }
            };
            auto commit = [&] {
                if (st.draft != current) {
                    shell_.set_setting("theme.fonts", spec.key, toml_quote(st.draft));
                }
                u.close_modal();
            };

            const bool wide_modal = u.width >= 720;
            u.resize_modal(wide_modal ? std::min(680.f, u.width - 40) : std::min(460.f, u.width - 40), std::min(536.f, u.height - 64));

            dialog_title(u, r, lyren::tr(spec.title), lyren::tr(spec.hint));
            p.rect({r.x, r.y + 58, r.w, 1}, t.line(0.75f));

            constexpr float header_h = 68.f, footer_h = 46.f;
            Rect body{r.x, r.y + header_h, r.w, std::max(140.f, r.h - header_h - footer_h - 10.f)};
            const bool split = body.w >= 520.f;
            Rect list_col, preview_col;
            if (split) {
                list_col = ui::cut_left(body, std::round(body.w * 0.54f));
                ui::cut_left(body, 18.f);
                preview_col = body;
            } else {
                preview_col = ui::cut_top(body, 74.f);
                ui::cut_top(body, 12.f);
                list_col = body;
            }

            // Intercept Escape and Enter before text_box so Esc closes/reverts in one press and Enter works even after clicking list/filter controls.
            bool enter_pressed = false;
            if (u.modal_open() && !u.menu_open()) {
                auto &keys = u.input().keys;
                for (auto it = keys.begin(); it != keys.end();) {
                    if (it->keysym == XKB_KEY_Escape) {
                        it = keys.erase(it);
                        u.close_modal();
                        continue;
                    }
                    if (it->keysym == XKB_KEY_Return || it->keysym == XKB_KEY_KP_Enter) {
                        it = keys.erase(it);
                        enter_pressed = true;
                        continue;
                    }
                    ++it;
                }
            }

            const ui::Id search_id = u.id("font-search"), list_id = u.id("font-list");
            if (std::exchange(st.focus_search, false)) {
                u.keep_focus(search_id);
            }
            const bool submitted = enter_pressed | u.text_box(search_id, {list_col.x, list_col.y, list_col.w, 34.f}, st.query, lyren::tr("Search fonts"), "search");

            const float filter_y = list_col.y + 42.f;
            float seg_w = 0;
            {
                std::inplace_vector<std::string_view, 4> labels;
                const auto seg_st = t.style(type::label, {}, text::medium);
                for (std::string_view f : spec.filters) {
                    labels.push_back(lyren::tr(f));
                }
                const float max_w = std::max(120.f, list_col.w - 38.f);
                if (labels.size() <= 2) {
                    float ideal_seg = 0;
                    for (std::string_view lbl : labels) {
                        ideal_seg += std::ceil(p.measure(lbl, seg_st)) + 24.f;
                    }
                    seg_w = std::min(ideal_seg, max_w);
                    u.segmented(u.id("font-filter"), {list_col.x, filter_y, seg_w, 28.f}, labels, st.filter, true);
                } else {
                    const size_t cur = static_cast<size_t>(std::clamp(st.filter, 0, static_cast<int>(labels.size()) - 1));
                    seg_w = u.select_width(labels[cur], 72.f, max_w);
                    const Rect pill{list_col.x, filter_y, seg_w, 28.f};
                    if (u.select(u.id("font-filter"), pill, labels[cur])) {
                        std::vector<ui::MenuItem> menu;
                        menu.reserve(labels.size());
                        for (size_t i = 0; i < labels.size(); ++i) {
                            menu.push_back({.label = std::string(labels[i]),
                                            .action =
                                                [weak = std::weak_ptr(state), i] {
                                                    if (auto s = weak.lock()) {
                                                        s->filter = static_cast<int>(i);
                                                    }
                                                },
                                            .checked = i == cur});
                        }
                        u.open_menu(pill.x, pill.bottom() + 6, std::move(menu), false, u.id("font-filter"));
                    }
                }
            }

            const std::string_view q = trim(st.query);
            if (st.cached_filter != st.filter || st.cached_query != q) {
                const std::string_view tag = spec.filters[static_cast<size_t>(st.filter)];
                st.matches.clear();
                if (q.empty()) {
                    st.matches.push_back(nullptr); // use the default family
                }
                const auto match = matches_query(q);
                for (const auto &f : *fonts) {
                    if (match(f.family) && matches_tag(f, tag)) {
                        st.matches.push_back(&f);
                    }
                }
                if (st.cached_filter >= 0) {
                    u.scroll_to(list_id, 0);
                }
                st.kbd_idx = -1;
                st.cached_filter = st.filter;
                st.cached_query = q;
            }

            const bool has_default = !st.matches.empty() && st.matches.front() == nullptr;
            const size_t font_count = st.matches.size() - (has_default ? 1uz : 0uz);
            {
                const auto count_txt = int_text(static_cast<int64_t>(font_count));
                u.label({list_col.x + seg_w + 6.f, filter_y, std::max(0.f, list_col.right() - list_col.x - seg_w - 6.f), 28.f}, count_txt,
                        t.style(type::micro, t.faint(), text::tabular_nums), Align::right);
            }

            const float list_top = filter_y + 38.f;
            const Rect list_box{list_col.x, list_top, list_col.w, std::max(80.f, list_col.bottom() - list_top)};
            p.rect(list_box, t.fill(0.45f), t.radius, t.surface_edge(1.1f), 1);

            const Rect view = list_box.inset(4, 4);
            constexpr float row_h = 38.f, default_sep_h = 9.f;
            const size_t total_rows = st.matches.size();
            const bool has_default_sep = has_default && total_rows > 1;
            auto row_y_at = [&](size_t i) {
                return static_cast<float>(i) * row_h + (has_default_sep && i > 0 ? default_sep_h : 0.f);
            };
            const float content_h = static_cast<float>(total_rows) * row_h + (has_default_sep ? default_sep_h : 0.f);

            auto find_selected_idx = [&]() -> int {
                for (size_t i = 0; i < total_rows; ++i) {
                    const std::string_view fam = st.matches[i] ? std::string_view(st.matches[i]->family) : std::string_view{};
                    if (fam == st.draft) {
                        return static_cast<int>(i);
                    }
                }
                return -1;
            };

            const bool ptr_moved = st.last_px >= 0.f && (std::abs(u.input().x - st.last_px) > 0.5f || std::abs(u.input().y - st.last_py) > 0.5f);
            st.last_px = u.input().x;
            st.last_py = u.input().y;
            if (ptr_moved) {
                st.kbd_idx = -1;
            }

            float off = u.begin_scroll(list_id, view, content_h);
            if (std::exchange(st.scroll_to_current, false)) {
                float target = 0.f;
                if (!st.draft.empty()) {
                    if (const int sel = find_selected_idx(); sel > 0) {
                        const float sy = row_y_at(static_cast<size_t>(sel));
                        if (sy + row_h > view.h) {
                            target = std::max(0.f, sy - (view.h - row_h) * 0.5f);
                        }
                    }
                }
                u.scroll_to(list_id, target);
                off = u.scroll_offset(list_id);
            }

            // Up/Down arrows step through the filtered list regardless of search box focus.
            if (u.modal_open() && !u.menu_open() && total_rows > 0) {
                auto &keys = u.input().keys;
                for (auto it = keys.begin(); it != keys.end();) {
                    const bool up = it->keysym == XKB_KEY_Up || it->keysym == XKB_KEY_KP_Up;
                    const bool down = it->keysym == XKB_KEY_Down || it->keysym == XKB_KEY_KP_Down;
                    if (!up && !down) {
                        ++it;
                        continue;
                    }
                    int base = st.kbd_idx >= 0 ? st.kbd_idx : find_selected_idx();
                    if (base < 0) {
                        base = down ? -1 : static_cast<int>(total_rows);
                    }
                    st.kbd_idx = std::clamp(base + (down ? 1 : -1), 0, static_cast<int>(total_rows) - 1);
                    const float ry = row_y_at(static_cast<size_t>(st.kbd_idx));
                    const float cur_off = u.scroll_offset(list_id);
                    if (ry < cur_off) {
                        u.scroll_to(list_id, ry, true);
                        off = u.scroll_offset(list_id);
                    } else if (ry + row_h > cur_off + view.h) {
                        u.scroll_to(list_id, ry + row_h - view.h, true);
                        off = u.scroll_offset(list_id);
                    }
                    it = keys.erase(it);
                    u.redraw();
                }
            }

            const bool scrolls = content_h > view.h;
            const float right_pad = scrolls ? 16.f : 10.f;

            std::optional<std::string_view> picked;
            bool commit_now = false;
            if (submitted && u.modal_open()) {
                if (total_rows > 0) {
                    const int idx = (st.kbd_idx >= 0 && st.kbd_idx < static_cast<int>(total_rows)) ? st.kbd_idx : (!q.empty() ? 0 : -1);
                    if (idx >= 0) {
                        const auto *info = st.matches[static_cast<size_t>(idx)];
                        picked = info ? std::string_view(info->family) : std::string_view{};
                        commit_now = true;
                    }
                }
                if (!commit_now && st.draft != current) {
                    commit_now = true;
                }
            }

            int hovered_now = -1;
            u.push_id(u.id("font-items"));
            const size_t first_row = off < row_h ? 0uz : static_cast<size_t>(std::max(0.f, std::floor((off - (has_default_sep ? default_sep_h : 0.f)) / row_h)));
            const size_t last_row = std::min(total_rows, static_cast<size_t>(std::ceil((off + view.h) / row_h)) + 1);
            for (size_t row_i = first_row; row_i < last_row; ++row_i) {
                const auto *info = st.matches[row_i];
                const std::string_view family = info ? std::string_view(info->family) : std::string_view{};
                const bool selected = family == st.draft;
                const bool kbd_focus = st.kbd_idx == static_cast<int>(row_i);
                const Rect row{view.x, view.y - off + row_y_at(row_i), view.w, row_h};
                const ui::Id rid = u.id(family);
                const auto it = u.interact(rid, row);
                if (it.hovered) {
                    u.cursor = wl::Cursor::pointer;
                    hovered_now = static_cast<int>(row_i);
                }
                const float hot = u.anim(rid, (st.kbd_idx >= 0 ? kbd_focus : it.hovered) ? 1.f : 0.f, pace::quick);
                if (selected) {
                    p.rect(row.inset(1), t.accent.with_alpha(0.12f + 0.05f * hot), t.radius_s());
                } else if (hot > 0) {
                    p.rect(row.inset(1), t.fill(hot), t.radius_s());
                }
                float right = row.right() - right_pad;
                if (selected) {
                    p.icon("check", {right - 14.f, row.y + (row.h - 14.f) / 2, 14.f, 14.f}, t.accent);
                    right -= 20.f;
                }
                if (info) {
                    const std::string_view tag = info->mono ? "Mono" : info->serif ? "Serif" : std::string_view{};
                    if (!tag.empty()) {
                        const auto tag_st = t.style(type::micro, t.faint());
                        const float tw = std::ceil(p.measure(tag, tag_st)) + 2.f;
                        u.label({right - tw, row.y, tw, row.h}, tag, tag_st, Align::right);
                        right -= tw + 8.f;
                    }
                }
                const uint16_t pf = info ? p.preview_face(info->path, info->index) : text::no_face;
                ui::TextStyle name_st = t.style(type::body, selected ? t.accent : t.text, selected ? text::medium : 0);
                name_st.face = pf;
                u.label({row.x + 12.f, row.y, std::max(0.f, right - row.x - 12.f), row.h}, info ? family : default_label, name_st);
                if (it.double_clicked && u.modal_open()) {
                    picked = family;
                    commit_now = true;
                    st.kbd_idx = -1;
                } else if (it.clicked && u.modal_open()) {
                    picked = family;
                    st.kbd_idx = -1;
                }
            }
            if (has_default_sep && off < row_h + default_sep_h) {
                p.rect({view.x + 10.f, view.y - off + row_h + 4.f, std::max(0.f, view.w - 20.f), 1}, t.line(0.55f));
            }
            if (total_rows == 0) {
                u.label({view.x, view.y + 40.f, view.w, 28.f}, lyren::tr("No matching fonts"), t.style(type::label, t.faint()), Align::center);
            }
            u.pop_id();
            u.end_scroll();

            // Resolve which font to showcase in the live specimen card: keyboard > hovered > staged draft.
            const text::FontInfo *draft_info = nullptr;
            if (!st.draft.empty()) {
                if (auto it = std::ranges::find(*fonts, st.draft, &text::FontInfo::family); it != fonts->end()) {
                    draft_info = &*it;
                }
            }
            const int preview_row = (st.kbd_idx >= 0 && st.kbd_idx < static_cast<int>(total_rows)) ? st.kbd_idx : hovered_now;
            const bool has_preview_override = preview_row >= 0;
            const text::FontInfo *shown_info = has_preview_override ? st.matches[static_cast<size_t>(preview_row)] : draft_info;
            const std::string_view shown_family = shown_info ? std::string_view(shown_info->family) : std::string_view{};
            const bool previewing_other = has_preview_override && shown_family != st.draft;
            const bool dirty = st.draft != current;
            const uint16_t preview_pf = shown_info ? p.preview_face(shown_info->path, shown_info->index) : text::no_face;

            // Live specimen panel.
            p.rect(preview_col, t.fill(0.52f), t.radius, t.surface_edge(1.1f), 1);
            auto face_style = [&](float sz, ui::Color col, uint8_t feats = 0) {
                ui::TextStyle st_out = t.style(sz, col, feats);
                st_out.face = preview_pf;
                return st_out;
            };
            const std::string_view status_lbl = previewing_other ? lyren::tr_ctx("font", "Preview") : dirty ? lyren::tr("Selected") : lyren::tr("Active");
            const ui::Color status_col = (previewing_other || dirty) ? t.accent : t.faint();
            if (split) {
                const Rect inner = preview_col.inset(18, 16);
                u.label({inner.x, inner.y, 90.f, 20.f}, status_lbl, t.style(type::micro, status_col, text::medium));
                // Subtle attribute badges for the previewed font.
                std::inplace_vector<std::string_view, 2> badges;
                if (!shown_info) {
                    badges.push_back(lyren::tr("Default"));
                } else {
                    if (shown_info->cjk) {
                        badges.push_back("CJK");
                    }
                    badges.push_back(shown_info->mono ? "Mono" : shown_info->serif ? "Serif" : "Sans");
                }
                float bx = inner.right();
                const auto badge_st = t.style(type::micro, t.text_dim);
                for (auto b : badges | std::views::reverse) {
                    const float bw = std::ceil(p.measure(b, badge_st)) + 14.f;
                    bx -= bw;
                    const Rect pill{bx, inner.y, bw, 20.f};
                    p.rect(pill, t.fill(0.95f), t.round(pill.h));
                    u.label(pill, b, badge_st, Align::center);
                    bx -= 6.f;
                }

                constexpr float meta_h = 42.f;
                const Rect spec_area{inner.x, inner.y + 30.f, inner.w, std::max(80.f, inner.h - 30.f - meta_h - 10.f)};
                u.push_clip(spec_area);
                float y = spec_area.y;
                const uint8_t num_feat = shown_info ? text::tabular_nums : 0;
                switch (spec.kind) {
                    case FontSlot::Kind::latin: {
                        const auto hero = face_style(30, t.text);
                        u.label({spec_area.x, y, spec_area.w, 42.f}, "Aa Bb", hero);
                        y += 48.f;
                        p.rect({spec_area.x, y, spec_area.w, 1}, t.line(0.55f));
                        y += 14.f;
                        u.label({spec_area.x, y, spec_area.w, 24.f}, "Faded Light", face_style(type::heading, t.text, text::semibold));
                        y += 23.f;
                        u.label({spec_area.x, y, spec_area.w, 19.f}, "PYLOT · Solai", face_style(type::label, t.text_dim));
                        y += 30.f;
                        const auto prose = face_style(type::label, t.text.with_alpha(0.86f));
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "The quick brown fox jumps", prose);
                        y += 20.f;
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "over the lazy dog.", prose);
                        y += 28.f;
                        const auto chars = face_style(type::caption, t.text_dim);
                        u.label({spec_area.x, y, spec_area.w, 18.f}, "ABCDEFGHIJKLM", chars);
                        y += 18.f;
                        u.label({spec_area.x, y, spec_area.w, 18.f}, "0123456789  ()[]-:/", chars);
                        break;
                    }
                    case FontSlot::Kind::cjk: {
                        u.label({spec_area.x, y, spec_area.w, 42.f}, "弦间旋律", face_style(28, t.text));
                        y += 48.f;
                        p.rect({spec_area.x, y, spec_area.w, 1}, t.line(0.55f));
                        y += 14.f;
                        u.label({spec_area.x, y, spec_area.w, 24.f}, "夜航星", face_style(type::heading, t.text, text::semibold));
                        y += 23.f;
                        u.label({spec_area.x, y, spec_area.w, 19.f}, "雨夜霓虹与温柔节拍", face_style(type::label, t.text_dim));
                        y += 30.f;
                        const auto prose = face_style(type::label, t.text.with_alpha(0.86f));
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "风穿过城市与灯火,", prose);
                        y += 20.f;
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "把未说出口的旋律留在耳边.", prose);
                        y += 28.f;
                        u.label({spec_area.x, y, spec_area.w, 18.f}, "无损音质 (FLAC), 共 12 首", face_style(type::caption, t.text_dim));
                        break;
                    }
                    case FontSlot::Kind::numeric: {
                        u.label({spec_area.x, y, spec_area.w, 44.f}, "03:42", face_style(32, t.text, num_feat));
                        y += 50.f;
                        p.rect({spec_area.x, y, spec_area.w, 1}, t.line(0.55f));
                        y += 16.f;
                        // Mini playback progress mock.
                        const auto tm_st = face_style(type::micro, t.text_dim, num_feat);
                        u.label({spec_area.x, y, 48.f, 16.f}, "01:28", tm_st);
                        u.label({spec_area.right() - 48.f, y, 48.f, 16.f}, "04:15", tm_st, Align::right);
                        y += 20.f;
                        p.rect({spec_area.x, y, spec_area.w, 3.f}, t.text.with_alpha(0.14f), 1.5f);
                        p.rect({spec_area.x, y, spec_area.w * 0.36f, 3.f}, t.accent, 1.5f);
                        y += 22.f;
                        const auto spec_st = face_style(type::label, t.text.with_alpha(0.86f), num_feat);
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "FLAC 24-bit  96.0 kHz", spec_st);
                        y += 22.f;
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "1,411 kbps  +1.25 dB", face_style(type::caption, t.text_dim, num_feat));
                        y += 32.f;
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "0 1 2 3 4 5 6 7 8 9", face_style(type::lead, t.text_dim, num_feat));
                        y += 22.f;
                        u.label({spec_area.x, y, spec_area.w, 18.f}, "12,345  99.8%  : / -", face_style(type::caption, t.faint(), num_feat));
                        break;
                    }
                    case FontSlot::Kind::lyrics: {
                        const ui::Color stage_bg = t.dark ? t.bg.with_alpha(0.65f) : ui::Color{0.09f, 0.09f, 0.11f, 1.f};
                        const Rect box{spec_area.x, y, spec_area.w, 140.f};
                        p.rect(box, stage_bg, t.radius_s(), t.surface_edge(1.1f), 1);
                        const Rect in_box = box.inset(14, 14);
                        float ly = in_box.y;
                        u.label({in_box.x, ly, in_box.w, 20.f}, "风吹过雨夜霓虹", face_style(type::label, white.with_alpha(0.36f)));
                        ly += 26.f;
                        u.label({in_box.x, ly, in_box.w, 28.f}, "把旋律留在耳边", face_style(20, white, text::semibold));
                        ly += 29.f;
                        u.label({in_box.x, ly, in_box.w, 20.f}, "Neon rain across the street", face_style(type::caption, white.with_alpha(0.68f)));
                        ly += 27.f;
                        u.label({in_box.x, ly, in_box.w, 20.f}, "灯火尽头是黎明", face_style(type::label, white.with_alpha(0.42f)));
                        y = box.bottom() + 18.f;
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "Faded Light · 弦间旋律", face_style(type::label, t.text.with_alpha(0.84f)));
                        y += 22.f;
                        u.label({spec_area.x, y, spec_area.w, 18.f}, "03:42  PYLOT · Solai", face_style(type::caption, t.text_dim));
                        break;
                    }
                }
                u.pop_clip();

                const float meta_y = inner.bottom() - meta_h;
                p.rect({inner.x, meta_y - 6.f, inner.w, 1}, t.line(0.55f));
                u.label({inner.x, meta_y, inner.w, 20.f}, shown_info ? shown_family : default_label, t.style(type::label, t.text, text::medium));
                const std::string_view sub_note = previewing_other ? lyren::tr("Click to select") : lyren::tr(spec.hint);
                u.label({inner.x, meta_y + 20.f, inner.w, 18.f}, sub_note, t.style(type::micro, t.faint()));
            } else {
                const Rect inner = preview_col.inset(14, 10);
                const float badge_w = std::ceil(p.measure(status_lbl, t.style(type::micro, {}, text::medium))) + 4.f;
                u.label({inner.x, inner.y, std::max(0.f, inner.w - badge_w - 8.f), 18.f}, shown_info ? shown_family : default_label,
                        t.style(type::caption, t.text_dim, text::medium));
                u.label({inner.right() - badge_w, inner.y, badge_w, 18.f}, status_lbl, t.style(type::micro, status_col, text::medium), Align::right);
                u.label({inner.x, inner.y + 22.f, inner.w, 30.f}, spec.sample,
                        face_style(type::title, t.text, spec.kind == FontSlot::Kind::numeric && shown_info ? text::tabular_nums : 0));
            }

            // Footer: optional Reset on the left, Cancel + Apply on the right.
            p.rect({r.x, r.bottom() - footer_h, r.w, 1}, t.line(0.75f));
            const float btn_y = r.bottom() - control::medium;
            if (!st.draft.empty()) {
                const auto reset_lbl = lyren::tr("Reset");
                const float reset_w = u.button_width(reset_lbl, true);
                if (u.button(u.id("font-reset"), {r.x, btn_y, reset_w, control::medium}, reset_lbl, ui::ButtonKind::ghost, "rotate-ccw") && u.modal_open()) {
                    picked = std::string_view{};
                    st.kbd_idx = -1;
                    if (has_default) {
                        u.scroll_to(list_id, 0, true);
                    }
                }
            }
            const auto apply_lbl = lyren::tr("Apply"), cancel_lbl = lyren::tr("Cancel");
            const float apply_w = std::max(76.f, u.button_width(apply_lbl));
            const float cancel_w = std::max(72.f, u.button_width(cancel_lbl));
            const Rect apply_r{r.right() - apply_w, btn_y, apply_w, control::medium};
            const Rect cancel_r{apply_r.x - cancel_w - 8.f, btn_y, cancel_w, control::medium};
            if (u.button(u.id("font-cancel"), cancel_r, cancel_lbl, ui::ButtonKind::ghost) && u.modal_open()) {
                u.close_modal();
            }
            {
                ui::Enabled can_apply(u, dirty);
                if (u.button(u.id("font-apply"), apply_r, apply_lbl, ui::ButtonKind::primary) && u.modal_open()) {
                    commit_now = true;
                }
            }
            if (picked) {
                stage(*picked);
            }
            if (commit_now) {
                commit();
            }
        });
        ui.on_modal_close([this] {
            shell_.preview_fonts(std::nullopt);
        });
    }

    void SettingsPage::draw(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();

        if (eq_popover_open_) {
            auto &keys = ui.input().keys;
            bool dismiss = ui.modal_open() || ui.menu_open() || !env_.config.playback.eq.enabled || std::erase_if(keys, [](const wl::KeyEvent &k) {
                                                                                                        return k.keysym == XKB_KEY_Escape;
                                                                                                    }) > 0;
            for (auto &a : ui.input().actions) {
                if (!dismiss && a.press && !a.consumed && !eq_popover_rect_.contains(a.x, a.y)) {
                    dismiss = true;
                    a.consumed = a.button == BTN_LEFT;
                }
            }
            if (dismiss) {
                cancel_eq_popover();
                ui.redraw();
            }
        }

        // A small dead band keeps resizing near the breakpoint from flipping between the side rail and top tabs.
        if (r.w >= 872) {
            rail_ = true;
        } else if (r.w < 848) {
            rail_ = false;
        }

        const std::array<std::string_view, 5> tab_labels{lyren::tr(categories[0].title), lyren::tr(categories[1].title), lyren::tr(categories[2].title),
                                                         lyren::tr(categories[3].title), lyren::tr(categories[4].title)};

        auto select_tab = [&](int next) {
            if (next == tab_) {
                return;
            }
            cancel_eq_popover(true);
            eq_wave_init_ = false;
            tab_dir_ = next > tab_ ? 1 : -1;
            tab_ = next;
            tab_since_ = ui.now;
            ui.scroll_to(ui::sub_id(ui.id("settings-pane"), static_cast<uint64_t>(tab_)), 0);
        };

        const ui::Id pane_scroll = ui::sub_id(ui.id("settings-pane"), static_cast<uint64_t>(tab_));

        // Compute both wide (left rail) and narrow (top tabs) layouts so resizing morphs smoothly between them.
        const float rail_k = ui.spring(ui.id("settings-rail-k"), rail_ ? 1.f : 0.f, 300);

        constexpr float rail_w = 204, rail_gap = 36;
        const float wide_canvas = std::min(r.w - 64.f, 980.f);
        const float wide_left = r.x + std::round((r.w - wide_canvas) / 2);
        const Rect wide_title{wide_left + 14, r.y + metrics::page_top, rail_w - 14, 38};
        const float wide_cx = wide_left + rail_w + rail_gap;
        const float wide_cw = std::max(280.f, wide_canvas - rail_w - rail_gap);
        const Rect wide_vp{wide_cx - 10, r.y, wide_cw + 20, r.h};

        const float narrow_pad = r.w < 680 ? 20.f : 32.f;
        const float narrow_cw = std::min(r.w - 2 * narrow_pad, 740.f);
        const float narrow_cx = r.x + std::round((r.w - narrow_cw) / 2);
        const Rect narrow_title{narrow_cx, r.y + metrics::page_top, narrow_cw, 38};
        constexpr float bar_y = 78, bar_h = 38;
        const Rect narrow_vp{narrow_cx - 10, r.y + bar_y + bar_h, narrow_cw + 20, std::max(0.f, r.h - bar_y - bar_h)};

        // Shared-element "Settings" title glides seamlessly between left rail and top header across the breakpoint.
        const Rect title_r = title_slot_.resolve(ui, rail_ ? wide_title : narrow_title, rail_ ? 1 : 0, 320);
        ui.label(title_r, lyren::tr("Settings"), t.style(type::display, t.text, text::semibold));

        if (rail_k > 0.01f) {
            Fade fade(p, rail_k);
            ui::Enabled live(ui, rail_, 1);
            const Rect nav{wide_left - (1 - rail_k) * 16.f, r.y + 28, rail_w, r.h - 56};
            constexpr float nav_top = 56, item_h = 40, step = 44;
            const float target_y = nav_top + static_cast<float>(tab_) * step;
            const float pill_y = ui.spring(ui.id("settings-rail-sel"), target_y, 240);
            p.rect({nav.x, nav.y + pill_y, nav.w, item_h}, t.fill(1.4f), t.radius_s());

            for (size_t i = 0; i < categories.size(); ++i) {
                const Rect item{nav.x, nav.y + nav_top + static_cast<float>(i) * step, nav.w, item_h};
                const ui::Id id = ui::sub_id(ui.id("settings-nav"), i);
                const auto it = ui.interact(id, item);
                if (it.hovered) {
                    ui.cursor = wl::Cursor::pointer;
                }
                const auto [hot, down] = ui.feel(id, it, pace::quick);
                const bool on = static_cast<int>(i) == tab_;
                const float active_k = ui.anim(ui::sub_id(id, 0xa1), on ? 1 : 0, pace::steady);
                if (hot > 0 && active_k < 1.f) {
                    p.rect(item.inset(down), t.fill(hot * (1.f - active_k)), t.radius_s());
                }
                p.icon(categories[i].icon, {item.x + 14, item.y + (item.h - 16) / 2, 16, 16}, t.text_dim.mix(t.text, hot * 0.7f).mix(t.accent, active_k));
                const ui::Color ink_color = t.text_dim.mix(t.text, 0.45f + 0.55f * std::max(hot, active_k));
                const bool show_dot = i == 4 && shell_.updates.has_update();
                ui.label({item.x + 40, item.y, item.w - (show_dot ? 62 : 48), item.h}, tab_labels[i], t.style(type::body, ink_color, on ? text::medium : 0));
                if (show_dot) {
                    p.rect({item.right() - 18, item.y + (item.h - 6) / 2, 6, 6}, t.accent, 3);
                }
                if (it.clicked) {
                    select_tab(static_cast<int>(i));
                }
            }
        }

        if (rail_k < 0.99f) {
            const float top_k = 1 - rail_k;
            Fade fade(p, top_k);
            ui::Enabled live(ui, !rail_, 1);
            const float ty = r.y + bar_y - rail_k * 10.f;
            int picked = tab_;
            if (ui.tabs(ui.id("settings-tabs"), {narrow_cx, ty, narrow_cw, bar_h}, tab_labels, picked)) {
                select_tab(picked);
            }
            p.rect({narrow_cx, ty + bar_h - 1, narrow_cw, 1}, t.line(0.85f));
        }

        const float content_x = std::lerp(narrow_cx, wide_cx, rail_k);
        const float content_w = std::lerp(narrow_cw, wide_cw, rail_k);
        const Rect viewport = mix(narrow_vp, wide_vp, rail_k);

        const float known_h = heights_[static_cast<size_t>(tab_)];
        const float off = ui.begin_scroll(pane_scroll, viewport, std::max(known_h, viewport.h));
        const double entered_at = std::max(browser_.entered, tab_since_);
        const float enter = ui.progress(entered_at, pace::arrive);

        // Directional slide on category change, paired with per-card cascade.
        const float slide_x = (1 - enter) * 14.f * static_cast<float>(tab_dir_);
        const float top_pad = std::lerp(20.f, 28.f, rail_k);
        const float start_y = viewport.y + top_pad - off + (1 - enter) * 6;
        Rows rows{
            .page = *this,
            .ui = ui,
            .x = content_x + slide_x,
            .y = start_y,
            .w = content_w,
            .radius = t.radius_l(),
            .entered_at = entered_at,
            .card_fill = t.card_bg(),
        };
        const float page_alpha = p.alpha();
        Fade tab_fade(p, enter);

        if (rail_k > 0.01f) {
            Fade fade(p, rail_k);
            ui.label({rows.x, rows.y, rows.w, 38}, lyren::tr(categories[static_cast<size_t>(tab_)].title), t.style(type::title + 2.f, t.text, text::semibold));
            rows.y += 56.f * rail_k;
        }

        bool moving = false;
        switch (tab_) {
            case 0:
                appearance_tab(ui, rows, moving);
                break;
            case 1:
                playback_tab(ui, rows);
                break;
            case 2:
                lyrics_tab(ui, rows);
                break;
            case 3:
                services_tab(ui, rows);
                break;
            default:
                general_tab(ui, rows);
                break;
        }

        if (moving) {
            ui.keep_animating();
        }
        p.set_alpha(page_alpha);
        const float total_h = (rows.y - start_y) + top_pad + 36;
        if (float &stored = heights_[static_cast<size_t>(tab_)]; std::abs(stored - total_h) > 0.5f) {
            stored = total_h;
            ui.redraw();
        }
        ui.end_scroll();
    }

    void SettingsPage::appearance_tab(ui::Ui &ui, Rows &rows, bool &moving) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto &theme_cfg = env_.config.theme;

        // Pre-warm Fontconfig enumeration off the UI thread so opening a font picker does not stall.
        if (!system_fonts_) {
            if (font_scan_ready_.load(std::memory_order_acquire)) {
                if (font_scan_thread_.joinable()) {
                    font_scan_thread_.join();
                }
                system_fonts_ = std::move(scanned_fonts_);
            } else if (!font_scan_started_) {
                font_scan_started_ = true;
                font_scan_thread_ = std::jthread([this] {
                    scanned_fonts_ = std::make_shared<const std::vector<text::FontInfo>>(text::list_system_fonts());
                    font_scan_ready_.store(true, std::memory_order_release);
                });
            }
        }

        // Card 1: System theme sync, manual dark/light polarity, and color scheme presets.
        bool follow_system = theme_cfg.mode == ThemeMode::system;
        const bool target_dark = follow_system ? shell_.theme_env.system_dark : theme_cfg.mode == ThemeMode::dark;
        const std::string_view sys_hint = follow_system ? lyren::tr(target_dark ? "Currently dark" : "Currently light") : lyren::tr("Switch automatically with your desktop");
        if (rows.toggle("theme-system", lyren::tr("Follow system"), sys_hint, follow_system, true, false)) {
            shell_.set_setting("theme", "mode", follow_system ? "\"system\"" : (target_dark ? "\"dark\"" : "\"light\""));
        }
        int polarity = target_dark ? 0 : 1;
        const std::array<std::string_view, 2> modes{lyren::tr("Dark"), lyren::tr("Light")};
        if (rows.segmented("theme-mode", lyren::tr("Theme"), {}, modes, polarity, false, false, !follow_system)) {
            shell_.set_setting("theme", "mode", polarity == 0 ? "\"dark\"" : "\"light\"");
        }

        const auto &active = shell_.theme_env.selected(t.dark ? theme_cfg.dark_scheme : theme_cfg.light_scheme, t.dark);
        const ui::Color live_auto_accent = t.auto_accent ? t.accent : shell_.accent(ui.now, t.dark, moving, active.accent);
        {
            auto schemes = shell_.theme_env.schemes(t.dark);
            const auto num_rows = (std::ranges::distance(schemes) + 1) / 2;
            constexpr float pad = 20.f, gap = 16.f, label_h = 34.f;
            const float tw = (rows.w - 2 * pad - gap) / 2;
            const float tile_h = std::round(std::clamp(tw * 0.54f, 108.f, 154.f)), cell_h = tile_h + label_h;
            const Rect rr = rows.row(pad + static_cast<float>(num_rows) * cell_h + static_cast<float>(num_rows - 1) * 12.f + 10.f, false, true);
            ui.push_id(ui.id(t.dark ? "schemes-dark" : "schemes-light"));
            for (const auto &[i, s] : std::views::enumerate(schemes)) {
                const Rect tile{rr.x + pad + static_cast<float>(i % 2) * (tw + gap), rr.y + pad + static_cast<float>(i / 2) * (cell_h + 12.f), tw, tile_h};
                if (tile.y - 6 > ui.clip().bottom()) {
                    break;
                }
                if (tile.bottom() + label_h < ui.clip().y) {
                    continue;
                }
                const bool on = &s == &active;
                const std::string_view name = s.custom ? std::string_view(s.name) : lyren::tr(s.name);
                if (rows.preview(ui.id(s.id), tile, on, {tile.x, tile.bottom() + 8, tile.w, 22}, name,
                                 [&](Rect lifted) {
                                     const ui::Color accent = t.neutral_accent ? (s.dark ? s.text.mix(s.bg, 0.08f) : s.text.mix(s.surface, 0.10f))
                                                              : t.auto_accent  ? (playback_.current() ? live_auto_accent : s.accent)
                                                                               : t.accent;
                                     theme_mock(ui, lifted, s, accent, t.neutral_accent);
                                     p.rect(lifted, {}, 12, s.border.with_alpha(0.75f), 1);
                                 }) &&
                    !on) {
                    shell_.set_setting("theme", t.dark ? "dark_scheme" : "light_scheme", toml_quote(s.id));
                }
            }
            ui.pop_id();
        }

        // Card 2: Accent color (auto / neutral / tuned presets), text size, motion, progress bar.
        {
            const auto presets = ui::accent_presets();
            int chosen = theme_cfg.accent == "auto" ? 0 : theme_cfg.accent == "neutral" ? 1 : -1;
            std::inplace_vector<std::string_view, 12> tips{lyren::tr("Follows the album cover"), lyren::tr("Monochrome highlights")};
            for (size_t i = 0; i < presets.size(); ++i) {
                tips.push_back(lyren::tr(presets[i].name));
                if (theme_cfg.accent == presets[i].id) {
                    chosen = static_cast<int>(i + 2);
                }
            }
            const std::string_view hint = chosen >= 0 ? tips[static_cast<size_t>(chosen)] : std::string_view(theme_cfg.accent);
            const int picked = rows.swatches(
                "accent", lyren::tr("Accent color"), hint, presets.size() + 2, chosen, true, false,
                [&](size_t i, Rect s) {
                    if (i == 0) {
                        p.rect(s, live_auto_accent, s.w / 2);
                        if (const Track *track = playback_.current()) {
                            cover(ui, s, track->cover, s.w / 2, "");
                        } else {
                            p.icon("image", ui::center(s, 12, 12), ui::Theme{.accent = live_auto_accent}.on_accent());
                        }
                        return;
                    }
                    if (i == 1) {
                        p.rect(s, t.dark ? ui::Color{0.84f, 0.84f, 0.88f, 1} : ui::Color{0.20f, 0.20f, 0.24f, 1}, s.w / 2);
                        p.rect(ui::center(s, s.w * 0.42f, s.w * 0.42f), t.dark ? ui::Color{0.18f, 0.18f, 0.22f, 1} : ui::Color{0.92f, 0.92f, 0.95f, 1}, s.w * 0.21f);
                        return;
                    }
                    p.rect(s, presets[i - 2].for_mode(t.dark), s.w / 2);
                },
                tips);
            if (picked >= 0 && picked != chosen) {
                shell_.set_setting("theme", "accent", picked == 0 ? "\"auto\"" : picked == 1 ? "\"neutral\"" : toml_quote(presets[static_cast<size_t>(picked - 2)].id));
            }
        }
        {
            const std::array sizes{lyren::tr("Small"), lyren::tr("Default"), lyren::tr("Large"), lyren::tr("Larger")};
            static constexpr std::array<std::string_view, 4> size_details{"13 px", "14 px", "15 px", "16 px"};
            const double cur_fs = std::clamp(theme_cfg.font_size, 9.0, 32.0);
            int size = -1;
            for (size_t i = 0; i < text_sizes.size(); ++i) {
                if (std::abs(cur_fs - text_sizes[i]) < 0.01) {
                    size = static_cast<int>(i);
                    break;
                }
            }
            const auto custom_size = size < 0 ? small_format<16>("{:g} px", cur_fs) : SmallText<16>{};
            rows.dropdown(
                "text-size", lyren::tr("Text size"), {}, sizes, size, custom_size,
                [this](size_t i) {
                    shell_.set_setting("theme", "font_size", std::to_string(text_sizes[i]));
                },
                false, false, 180.f, text::medium, size_details);
        }
        {
            const std::array labels{lyren::tr("Standard"), lyren::tr("Relaxed")};
            int motion = find_index(motions, theme_cfg.motion);
            if (rows.segmented("motion", lyren::tr("Motion"), {}, labels, motion, false, false)) {
                shell_.set_setting("theme", "motion", std::format("{:.1f}", motions[static_cast<size_t>(motion)]));
            }
        }
        {
            const std::array fills{lyren::tr("Wave"), lyren::tr("Line")};
            int fill = env_.config.interface.progress == ProgressStyle::wave ? 0 : 1;
            if (rows.segmented("progress-fill", lyren::tr("Progress bar"), {}, fills, fill, false, true)) {
                shell_.set_setting("interface", "progress", fill == 0 ? "\"wave\"" : "\"line\"");
            }
        }

        static const std::array<FontSlot, 4> font_slot_specs{{
            {FontSlot::Kind::latin,
             "font-latin",
             "Latin font",
             "English text and symbols",
             "latin",
             "System default",
             "Aa Bb 123",
             &text::FontSpec::latin,
             {"All", "Sans", "Serif", "Mono"}},
            {FontSlot::Kind::cjk, "font-cjk", "Chinese font", "Chinese text and punctuation", "cjk", "System default", "弦间旋律", &text::FontSpec::cjk, {"CJK", "All"}},
            {FontSlot::Kind::numeric,
             "font-numeric",
             "Numeric font",
             "Timers, counts and audio specs",
             "numeric",
             "Follow UI font",
             "03:42 / 04:18",
             &text::FontSpec::numeric,
             {"Mono", "All"}},
            {FontSlot::Kind::lyrics,
             "font-lyrics",
             "Lyrics font",
             "Now playing and desktop lyrics",
             "lyrics",
             "Follow UI font",
             "把旋律留在耳边",
             &text::FontSpec::lyrics,
             {"All", "CJK", "Serif"}},
        }};
        for (size_t i = 0; i < font_slot_specs.size(); ++i) {
            const auto &spec = font_slot_specs[i];
            const std::string &val = theme_cfg.fonts.*(spec.member);
            const std::string_view shown = val.empty() ? lyren::tr(spec.fallback) : std::string_view(val);
            const uint8_t feats = (spec.member == &text::FontSpec::lyrics && !val.empty()) ? text::lyrics : text::medium;
            if (rows.picker(spec.row_id, lyren::tr(spec.title), lyren::tr(spec.hint), shown, i == 0, i + 1 == font_slot_specs.size(), 200.f, feats, 1.f, true, false, "").clicked) {
                open_font_picker(ui, spec);
            }
        }

        if (rows.button("reset", lyren::tr("Reset appearance"), lyren::tr("Theme colors, fonts, text size, accent and motion"), lyren::tr("Reset"), "rotate-ccw", true, true)) {
            static constexpr std::array<SettingChange, 17> defaults{{
                {"theme", "dark_scheme", "\"obsidian\""},
                {"theme", "light_scheme", "\"paper\""},
                {"theme", "accent", "\"auto\""},
                {"theme", "font_size", "14"},
                {"theme", "radius", "10"},
                {"theme", "motion", "1.0"},
                {"theme.fonts", "latin", "\"\""},
                {"theme.fonts", "cjk", "\"\""},
                {"theme.fonts", "numeric", "\"\""},
                {"theme.fonts", "lyrics", "\"\""},
                {"theme.colors", "bg", {}},
                {"theme.colors", "surface", {}},
                {"theme.colors", "elevated", {}},
                {"theme.colors", "border", {}},
                {"theme.colors", "text", {}},
                {"theme.colors", "text_dim", {}},
                {"theme.colors", "danger", {}},
            }};
            shell_.set_settings(defaults);
            ui.toast(std::string(lyren::tr("Appearance reset")), "rotate-ccw");
        }
    }

    void SettingsPage::playback_tab(ui::Ui &ui, Rows &rows) {
        // Playback: output & timing controls, equalizer, and listening behavior.
        const bool skip_now = env_.config.playback.trial == TrialMode::skip;
        const bool norm_now = env_.config.playback.normalize;

        // Default quality, output device, sample-rate passthrough, and crossfade.
        {
            std::array<std::string_view, quality_tiers.size()> q_labels{}, q_specs{};
            for (size_t i = 0; i < quality_tiers.size(); ++i) {
                q_labels[i] = lyren::tr(quality_tiers[i].name);
                q_specs[i] = quality_tiers[i].spec;
            }
            rows.dropdown(
                "default-quality", lyren::tr("Default audio quality"), lyren::tr("Default limit for songs; falls back when unavailable"), q_labels,
                static_cast<int>(env_.config.playback.quality), {},
                [this](size_t i) {
                    shell_.set_setting("playback", "quality", toml_quote(quality_tiers[i].key));
                },
                true, false, 180.f, text::medium, q_specs);
        }
        {
            const auto &devices = playback_.audio_devices();
            const std::string &current_dev = env_.config.playback.output_device;
            const auto device = std::ranges::find(devices, current_dev, &audio::AudioDevice::name);
            const int cur_di = device != devices.end() ? static_cast<int>(device - devices.begin()) + 1 : (current_dev.empty() ? 0 : -1);
            const std::string unavail = device == devices.end() && !current_dev.empty() ? lyren::trf("{} (unavailable)", current_dev) : std::string{};
            const std::string_view display_dev =
                device != devices.end() ? std::string_view(device->description) : (!unavail.empty() ? std::string_view(unavail) : lyren::tr("System default"));
            auto pick_dev = [this, &devices](size_t i) {
                shell_.set_setting("playback", "output_device", i == 0 ? "\"\"" : toml_quote(devices[i - 1].name));
            };
            rows.choice(
                "audio-output", lyren::tr("Output device"), lyren::tr("PipeWire audio playback sink"), display_dev, static_cast<int>(devices.size()) + 1, cur_di,
                [&] {
                    std::vector<ui::MenuItem> menu;
                    menu.push_back({.label = std::string(lyren::tr("System default")),
                                    .action =
                                        [this] {
                                            shell_.set_setting("playback", "output_device", "\"\"");
                                        },
                                    .checked = current_dev.empty()});
                    for (const auto &d : devices) {
                        menu.push_back({.label = d.description,
                                        .action =
                                            [this, name = d.name] {
                                                shell_.set_setting("playback", "output_device", toml_quote(name));
                                            },
                                        .checked = current_dev == d.name});
                    }
                    return menu;
                },
                pick_dev, false, false, 220.f);
        }
        const bool exclusive_now = env_.config.playback.exclusive;
        rows.bool_setting("exclusive-mode", lyren::tr("Exclusive mode"), lyren::tr("Use the output sink exclusively while playing; releases on pause"), exclusive_now, "playback",
                          "exclusive", false, false);
        rows.bool_setting("rate-passthrough", lyren::tr("Match track sample rate"),
                          exclusive_now ? lyren::tr("Included with exclusive mode") : lyren::tr("Request PipeWire to follow each track's sample rate"),
                          exclusive_now || env_.config.playback.rate_passthrough, "playback", "rate_passthrough", false, false, !exclusive_now);
        {
            const std::array<std::string_view, 5> cf_labels{lyren::tr("Off"), "1s", "2s", "3s", "6s"};
            const int cur_cf = clamp_crossfade(env_.config.playback.crossfade);
            const int cf_idx = find_index(crossfade_seconds, cur_cf);
            const auto custom_cf = cf_idx < 0 ? small_format<16>("{}s", cur_cf) : SmallText<16>{};
            rows.dropdown(
                "crossfade", lyren::tr("Crossfade"), lyren::tr("Blend between tracks; keeps consecutive album tracks gapless"), cf_labels, cf_idx, custom_cf,
                [this](size_t i) {
                    shell_.set_setting("playback", "crossfade", std::to_string(crossfade_seconds[i]));
                },
                false, true, 180.f, text::medium | text::tabular_nums);
        }

        eq_card(ui, rows);

        bool skip = skip_now;
        if (rows.toggle("trial", lyren::tr("Skip previews"), lyren::tr("Pass over songs that only play a short clip"), skip, true, false)) {
            shell_.set_setting("playback", "trial", skip ? "\"skip\"" : "\"play\"");
        }
        rows.bool_setting("auto-fallback", lyren::tr("Auto source fallback"), lyren::tr("Match and play from another platform when a song is unavailable"),
                          env_.config.playback.auto_fallback, "playback", "auto_fallback", false, false);
        rows.bool_setting("lyric-fallback", lyren::tr("Cross-platform lyrics fallback"), lyren::tr("Look up lyrics or word timing on other platforms when missing"),
                          env_.config.playback.lyric_fallback, "playback", "lyric_fallback", false, false);
        const bool has_dislikes = browser_.supports(Page::dislikes, browser_.active(), browser_.active_key().instance);
        rows.bool_setting("normalize", lyren::tr("Volume normalization"), lyren::tr("Even out loudness between songs"), norm_now, "playback", "normalize", false, !has_dislikes);
        if (has_dislikes &&
            rows.button("open-dislikes", lyren::tr("Disliked"), lyren::tr("Manage what you hear in recommendations"), lyren::tr("Open"), "thumbs-down", false, true)) {
            browser_.open(Page::dislikes);
        }
    }

    int SettingsPage::wheel_steps(ui::Ui &ui, ui::Id id, Rect r, float touchpad_px) {
        if (wheel_id_ == id && ui.input().scroll_stop) {
            wheel_acc_ = 0.f;
        }
        const bool is_wheel = ui.input().wheel;
        const float dy = ui.take_wheel(r);
        if (dy == 0.f) {
            return 0;
        }
        if (wheel_id_ != id || ui.now - wheel_time_ > 0.35 || wheel_acc_ * dy < 0.f) {
            wheel_acc_ = 0.f;
            wheel_id_ = id;
        }
        wheel_acc_ += dy;
        wheel_time_ = ui.now;
        const float thresh = is_wheel ? 48.f : touchpad_px;
        const int steps = static_cast<int>(std::trunc(wheel_acc_ / thresh));
        wheel_acc_ -= static_cast<float>(steps) * thresh;
        return steps;
    }

    void SettingsPage::commit_eq_preset(const audio::EqPreset &preset) {
        eq_draft_.reset();
        eq_drag_band_ = eq_last_band_ = -1;
        eq_sweeping_ = eq_reset_ = false;
        const std::string qid = toml_quote(preset.id), arr = std::format("{::.1f}", preset.bands);
        std::inplace_vector<SettingChange, 3> changes{{"playback.eq", "preset", qid}, {"playback.eq", "bands", arr}};
        if (preset.id == "flat") {
            changes.push_back({"playback.eq", "preamp", "0.0"});
        }
        shell_.set_settings(changes);
        playback_.preview_eq(env_.config.playback.eq.to_settings());
    }

    void SettingsPage::cancel_eq_popover(bool immediate) {
        if (eq_popover_open_) {
            eq_popover_open_ = false;
            eq_popover_closed_ = immediate ? -1.0 : env_.now();
        } else if (immediate) {
            eq_popover_closed_ = -1.0;
        }
        if (std::exchange(eq_preview_preset_, -1) >= 0) {
            playback_.preview_eq(env_.config.playback.eq.to_settings());
        }
    }

    void SettingsPage::draw_eq_popover(ui::Ui &u, Rect box, bool below, float vis) {
        auto &p = u.painter();
        const auto &t = u.theme();
        const auto presets = audio::eq_presets();
        const auto &eq_cfg = env_.config.playback.eq;
        const auto *committed = audio::match_eq_preset(eq_cfg.to_settings().bands);
        const int committed_idx = committed ? static_cast<int>(committed - presets.data()) : -1;

        Rect draw_r = box;
        draw_r.y += (below ? -6.f : 6.f) * (1.f - vis);
        Fade fade(p, vis);
        u.popup_panel(draw_r);

        const float cell_w = std::max(60.f, (draw_r.w - eq_pop_pad * 2.f - eq_pop_col_gap) * 0.5f);
        auto cell_rect = [&](size_t i) {
            return Rect{draw_r.x + eq_pop_pad + static_cast<float>(i % 2) * (cell_w + eq_pop_col_gap),
                        draw_r.y + eq_pop_pad + static_cast<float>(i / 2) * (eq_pop_cell_h + eq_pop_row_gap), cell_w, eq_pop_cell_h};
        };

        int hovered_idx = -1, clicked_idx = -1;
        u.push_id(u.id("eq-preset-grid"));
        for (size_t i = 0; i < presets.size(); ++i) {
            const auto it = u.interact(u.id(static_cast<uint64_t>(i)), cell_rect(i));
            if (it.hovered) {
                u.cursor = wl::Cursor::pointer;
                hovered_idx = static_cast<int>(i);
            }
            if (it.clicked) {
                clicked_idx = static_cast<int>(i);
            }
        }
        u.pop_id();
        if (eq_popover_open_) {
            u.interact(u.id("eq-preset-panel"), draw_r);
        }

        if (committed_idx >= 0) {
            p.rect(cell_rect(static_cast<size_t>(committed_idx)), t.accent.with_alpha(t.dark ? 0.14f : 0.10f), t.radius_s());
        }
        const int target_idx = eq_popover_open_ ? hovered_idx : -1;
        if (const float hl_a = u.anim_zero(u.id("eq-hl-a"), target_idx >= 0 ? 1.f : 0.f, target_idx >= 0 ? pace::snap : pace::quick); hl_a > 0.01f) {
            const ui::Id hx_id = u.id("eq-hl-x"), hy_id = u.id("eq-hl-y");
            const Rect tc = target_idx >= 0 ? cell_rect(static_cast<size_t>(target_idx)) : Rect{};
            const float hx = u.spring(hx_id, target_idx >= 0 ? tc.x - draw_r.x : u.spring_value(hx_id, 0.f), 260.f, 0.36f);
            const float hy = u.spring(hy_id, target_idx >= 0 ? tc.y - draw_r.y : u.spring_value(hy_id, 0.f), 260.f, 0.36f);
            p.rect({draw_r.x + hx, draw_r.y + hy, cell_w, eq_pop_cell_h}, t.fill(1.35f).with_alpha(hl_a), t.radius_s());
        }

        const float curve_w = std::min(48.f, cell_w * 0.34f);
        for (size_t i = 0; i < presets.size(); ++i) {
            const Rect cell = cell_rect(i);
            const bool is_cur = static_cast<int>(i) == committed_idx, is_hot = static_cast<int>(i) == target_idx;
            const float hot_k = u.anim_zero(ui::sub_id(u.id("eq-pop-c"), i), is_hot ? 1.f : 0.f, pace::quick);
            const Rect curve_r{cell.right() - 10.f - curve_w, cell.y + (cell.h - 18.f) * 0.5f, curve_w, 18.f};
            u.label({cell.x + 10.f, cell.y, std::max(0.f, curve_r.x - cell.x - 18.f), cell.h}, lyren::tr(presets[i].name),
                    t.style(type::label, is_cur ? t.accent : t.text, is_cur ? text::medium : 0));
            p.rect({curve_r.x, std::round(curve_r.y + curve_r.h * 0.5f), curve_r.w, 1.f}, t.line(0.45f));
            ui::Color bg = is_cur ? t.elevated.mix(t.accent, t.dark ? 0.14f : 0.10f) : t.elevated;
            bg = bg.mix(t.text, (t.dark ? 0.06f : 0.045f) * 1.35f * hot_k);
            const ui::Color curve_col = is_cur ? t.accent : bg.mix(t.text_dim.mix(t.accent, hot_k), std::lerp(0.68f, 0.85f, hot_k));
            draw_eq_curve(p, curve_r, presets[i].bands, -6.5f, 6.5f, 1.6f + 0.25f * hot_k, curve_col, 2);
        }

        if (eq_popover_open_ && clicked_idx >= 0) {
            eq_popover_open_ = false;
            eq_popover_closed_ = u.now;
            eq_preview_preset_ = -1;
            commit_eq_preset(presets[static_cast<size_t>(clicked_idx)]);
            u.redraw();
        } else if (eq_popover_open_ && target_idx != eq_preview_preset_) {
            eq_preview_preset_ = target_idx;
            audio::EqSettings preview = eq_cfg.to_settings();
            if (target_idx >= 0) {
                preview.bands = presets[static_cast<size_t>(target_idx)].bands;
            }
            playback_.preview_eq(preview);
            u.redraw();
        }
    }

    void SettingsPage::eq_card(ui::Ui &ui, Rows &rows) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto &eq_cfg = env_.config.playback.eq;
        audio::EqSettings active_eq = eq_draft_ ? *eq_draft_ : eq_cfg.to_settings();

        bool enabled = eq_cfg.enabled;
        if (rows.toggle("eq-enabled", lyren::tr("Equalizer"), lyren::tr("10-band biquad equalizer"), enabled, true, false)) {
            cancel_eq_popover();
            eq_draft_.reset();
            eq_drag_band_ = eq_last_band_ = -1;
            eq_sweeping_ = eq_reset_ = false;
            shell_.set_setting("playback.eq", "enabled", enabled ? "true" : "false");
        }

        const float body_a = ui.anim(ui.id("eq-body-a"), eq_cfg.enabled ? 1.f : 0.42f, pace::steady);
        const auto presets = audio::eq_presets();
        const auto *matched = audio::match_eq_preset(active_eq.bands);
        const int matched_idx = matched ? static_cast<int>(matched - presets.data()) : -1;
        const auto pk = rows.picker("eq-preset", lyren::tr("Preset"), {}, matched ? lyren::tr(matched->name) : lyren::tr("Custom"), false, false, 180.f, text::medium, body_a,
                                    eq_cfg.enabled, eq_popover_open_);
        if (!pk.shown && eq_popover_open_) {
            cancel_eq_popover(true);
        }
        if (pk.clicked && eq_cfg.enabled) {
            eq_popover_open_ = true;
            eq_popover_since_ = ui.now;
            eq_popover_closed_ = -1.0;
            eq_preview_preset_ = -1;
            ui.redraw();
        } else if (const auto next = rows.wheel_choice(pk, static_cast<int>(presets.size()), matched_idx, eq_cfg.enabled)) {
            commit_eq_preset(presets[static_cast<size_t>(*next)]);
        }

        if (eq_popover_open_ || eq_popover_closed_ >= 0.0) {
            const float vis = ui.overlay_progress(eq_popover_since_, eq_popover_closed_, pace::steady, 120.f);
            if (!eq_popover_open_ && vis <= 0.f) {
                eq_popover_closed_ = -1.0;
            } else {
                if (eq_popover_open_) {
                    const auto lbl_st = t.style(type::label, {}, text::medium);
                    float max_lbl = 0.f;
                    for (const auto &pr : presets) {
                        max_lbl = std::max(max_lbl, p.measure(lyren::tr(pr.name), lbl_st));
                    }
                    const float pop_w = std::min(eq_pop_pad * 2.f + eq_pop_col_gap + std::clamp(std::ceil(max_lbl) + 78.f, 154.f, 204.f) * 2.f, std::max(220.f, ui.width - 16.f));
                    const int grid_rows = static_cast<int>((presets.size() + 1) / 2);
                    const float pop_h = eq_pop_pad * 2.f + static_cast<float>(grid_rows) * eq_pop_cell_h + static_cast<float>(grid_rows - 1) * eq_pop_row_gap;
                    const float px = std::clamp(pk.pill.right() - pop_w, 8.f, std::max(8.f, ui.width - pop_w - 8.f));
                    const bool below = pk.pill.bottom() + 6.f + pop_h <= ui.height - 8.f;
                    const float py = below ? pk.pill.bottom() + 6.f : std::clamp(pk.pill.y - 6.f - pop_h, 8.f, std::max(8.f, ui.height - pop_h - 8.f));
                    eq_popover_rect_ = {px, py, pop_w, pop_h};
                }
                const bool below = !pk.shown || eq_popover_rect_.y >= pk.pill.y;
                ui.set_popover(
                    eq_popover_rect_,
                    [this, below, vis](ui::Ui &u, Rect box) {
                        draw_eq_popover(u, box, below, vis);
                    },
                    eq_popover_open_);
            }
        }

        const auto &display_bands = (eq_popover_open_ && eq_preview_preset_ >= 0 && static_cast<size_t>(eq_preview_preset_) < presets.size())
                                        ? presets[static_cast<size_t>(eq_preview_preset_)].bands
                                        : active_eq.bands;

        // 10-band vertical tactile fader bank (90° mirror of horizontal fader) with live Catmull-Rom response curve.
        {
            const Rect rr = rows.row(184, false, false);
            Fade dim(p, body_a);
            ui::Enabled live(ui, eq_cfg.enabled, 1);

            constexpr float pad_x = 20.f, top_y = 26.f, bottom_h = 28.f, cap_half = 5.f;
            const auto scale_st = t.style(type::micro, t.faint(), text::tabular_nums);
            const float scale_w = std::max(28.f, std::ceil(std::max(p.measure("+12", scale_st), p.measure("-12", scale_st))) + 6.f);
            const float rail_top = rr.y + top_y, rail_h = rr.h - top_y - bottom_h;
            const float travel_top = rail_top + cap_half, travel_h = std::max(1.f, rail_h - cap_half * 2.f), mid_y = rail_top + rail_h * 0.5f;
            const float plot_x = rr.x + pad_x + scale_w, plot_w = std::max(100.f, rr.w - 2 * pad_x - scale_w);
            const float col_w = plot_w / static_cast<float>(audio::eq_band_count);

            ui.label({rr.x + pad_x, travel_top - 7.f, scale_w - 4.f, 14.f}, "+12", scale_st, Align::right);
            ui.label({rr.x + pad_x, mid_y - 7.f, scale_w - 4.f, 14.f}, "0", scale_st, Align::right);
            ui.label({rr.x + pad_x, travel_top + travel_h - 7.f, scale_w - 4.f, 14.f}, "-12", scale_st, Align::right);
            p.rect({plot_x + 4.f, std::round(mid_y), plot_w - 8.f, 1.f}, t.line(0.55f));

            auto col_of = [&](float x) {
                return std::clamp(static_cast<int>((x - plot_x) / col_w), 0, static_cast<int>(audio::eq_band_count) - 1);
            };
            auto snap_db = [](float db) {
                float q = std::clamp(std::round(db * 2.f) * 0.5f, audio::eq_min_db, audio::eq_max_db);
                return std::abs(q) < 1e-4f ? 0.f : q;
            };
            auto db_of = [&](float y) {
                return snap_db(audio::eq_min_db + std::clamp(1.f - (y - travel_top) / travel_h, 0.f, 1.f) * (audio::eq_max_db - audio::eq_min_db));
            };

            const Rect plot_hit{plot_x, rail_top - 8.f, plot_w, rail_h + 16.f};
            const ui::Id bank_id = ui.id("eq-bank");
            const auto it = ui.interact(bank_id, plot_hit);
            if (it.hovered || it.held) {
                ui.cursor = wl::Cursor::pointer;
            }

            bool dirty = false, commit_bands = false;
            auto set_band = [&](int b, float db) {
                if (float &dst = active_eq.bands[static_cast<size_t>(b)]; dst != db) {
                    dst = db;
                    dirty = true;
                }
            };
            if (it.double_clicked) {
                set_band(col_of(it.px), 0.f);
                eq_drag_band_ = eq_last_band_ = -1;
                eq_sweeping_ = false;
                eq_reset_ = true;
                commit_bands = true;
            } else if (eq_reset_) {
                eq_reset_ = it.held || ui.is_active(bank_id);
            } else if (it.pressed) {
                eq_drag_band_ = eq_last_band_ = col_of(it.px);
                eq_last_db_ = db_of(it.py);
                eq_sweeping_ = false;
                set_band(eq_drag_band_, eq_last_db_);
            } else if ((it.held || it.released) && eq_drag_band_ >= 0) {
                const int cur_col = col_of(it.drag_x);
                const float cur_db = db_of(it.drag_y);
                if (!eq_sweeping_ && cur_col != eq_drag_band_ && std::abs(it.drag_x - (plot_x + (static_cast<float>(eq_drag_band_) + 0.5f) * col_w)) > col_w * 0.62f) {
                    eq_sweeping_ = true;
                }
                const int from = eq_sweeping_ ? eq_last_band_ : eq_drag_band_, to = eq_sweeping_ ? cur_col : eq_drag_band_;
                const int span = std::abs(to - from);
                if (span == 0) {
                    set_band(to, cur_db);
                } else {
                    for (int s = 1, dir = to > from ? 1 : -1; s <= span; ++s) {
                        set_band(from + dir * s, snap_db(std::lerp(eq_last_db_, cur_db, static_cast<float>(s) / static_cast<float>(span))));
                    }
                }
                eq_last_band_ = to;
                eq_last_db_ = cur_db;
            }
            if (eq_drag_band_ >= 0 && !ui.is_active(bank_id)) {
                eq_drag_band_ = eq_last_band_ = -1;
                eq_sweeping_ = false;
                commit_bands = true;
            }

            const int hover_band = it.held ? (eq_sweeping_ ? eq_last_band_ : eq_drag_band_) : (it.hovered ? col_of(ui.input().x) : -1);
            if (!commit_bands && eq_cfg.enabled && !eq_popover_open_ && !ui.menu_open() && eq_drag_band_ < 0) {
                const ui::Id wbid = ui::sub_id(ui.id("eq-band-wheel"), static_cast<uint64_t>(hover_band >= 0 ? hover_band : col_of(ui.input().x)));
                if (const int steps = wheel_steps(ui, wbid, plot_hit, 24.f); steps != 0 && hover_band >= 0) {
                    set_band(hover_band, snap_db(active_eq.bands[static_cast<size_t>(hover_band)] - static_cast<float>(steps) * 0.5f));
                    commit_bands = dirty;
                }
            }
            if (dirty) {
                eq_draft_ = active_eq;
                playback_.preview_eq(active_eq);
            }

            std::array<float, audio::eq_band_count> desired_vals{}, shown_vals{};
            if (eq_cfg.enabled) {
                desired_vals = display_bands;
            }
            ui.push_id(ui.id("eq-bands"));
            if (!eq_wave_init_ || dirty || commit_bands) {
                eq_wave_from_ = eq_wave_target_ = desired_vals;
                eq_wave_at_ = -10.0;
                eq_wave_init_ = true;
            } else if (desired_vals != eq_wave_target_) {
                for (size_t i = 0; i < audio::eq_band_count; ++i) {
                    eq_wave_from_[i] = ui.spring_value(ui::sub_id(ui.id(static_cast<uint64_t>(i)), 1), eq_wave_target_[i]);
                }
                eq_wave_target_ = desired_vals;
                eq_wave_at_ = ui.now;
                eq_wave_rev_ = !eq_cfg.enabled;
            }
            for (size_t i = 0; i < audio::eq_band_count; ++i) {
                const bool dragging_i = !it.pressed && it.held && dirty && (eq_sweeping_ || eq_drag_band_ == static_cast<int>(i));
                const bool direct_i = hover_band == static_cast<int>(i);
                const size_t order = eq_wave_rev_ ? (audio::eq_band_count - 1 - i) : i;
                const double release_at = eq_wave_at_ + 0.022 * static_cast<double>(order) * static_cast<double>(t.motion);
                const bool waiting = !dragging_i && !direct_i && t.motion > 0.f && ui.now < release_at;
                if (waiting) {
                    ui.keep_animating();
                }
                const float target_v = waiting ? eq_wave_from_[i] : eq_wave_target_[i];
                const float resp = dragging_i ? 55.f : (direct_i ? 340.f : (eq_cfg.enabled ? 420.f : 360.f));
                const float bounce = dragging_i ? 0.f : (eq_cfg.enabled ? 0.46f : 0.24f);
                shown_vals[i] = ui.spring(ui::sub_id(ui.id(static_cast<uint64_t>(i)), 1), target_v, resp, bounce);
            }

            const ui::Color card_bg = t.dark ? t.surface.mix(t.text, 0.055f) : rows.card_fill;
            const bool curve_active = eq_cfg.enabled && (it.hovered || it.held || (eq_popover_open_ && eq_preview_preset_ >= 0));
            const float focus_k = ui.anim_zero(ui.id("eq-curve-focus"), curve_active ? 1.f : 0.f, pace::quick);
            const float curve_mix = (t.dark ? 0.34f : 0.28f) + (t.dark ? 0.30f : 0.28f) * focus_k;
            draw_eq_curve(p, {plot_x + col_w * 0.5f, travel_top, col_w * static_cast<float>(audio::eq_band_count - 1), travel_h}, shown_vals, audio::eq_min_db, audio::eq_max_db,
                          2.2f + 1.0f * focus_k, card_bg.mix(t.accent, curve_mix), 5);

            const float cap_max = std::min(20.f, std::max(12.f, col_w - 6.f));
            for (size_t i = 0; i < audio::eq_band_count; ++i) {
                const float cx = plot_x + (static_cast<float>(i) + 0.5f) * col_w;
                const Rect col_r{plot_x + static_cast<float>(i) * col_w, rail_top, col_w, rail_h};
                const ui::Id bid = ui.id(static_cast<uint64_t>(i));
                const bool band_hot = hover_band == static_cast<int>(i);
                const float hot = ui.spring_zero(bid, band_hot ? 1.f : 0.f, 240.f, 0.36f);
                const float press = ui.spring_zero(ui::sub_id(bid, 3), it.held && band_hot ? 1.f : 0.f, 280.f, 0.48f);
                const float hot_c = std::clamp(hot, 0.f, 1.f), press_c = std::clamp(press, 0.f, 1.f);
                const float norm = std::clamp((shown_vals[i] - audio::eq_min_db) / (audio::eq_max_db - audio::eq_min_db), 0.f, 1.f);
                ui.draw_fader({cx - cap_max * 0.5f, rail_top, cap_max, rail_h}, norm, 0.5f, hot, press, true);

                const float val = display_bands[i];
                const bool show_db = eq_cfg.enabled && (band_hot || std::abs(val) >= 0.05f);
                if (const float db_a = ui.anim_zero(ui::sub_id(bid, 2), show_db ? 1.f : 0.f, pace::quick); db_a > 0.01f) {
                    const auto db_txt = small_format<12>("{:+.1f}", std::abs(val) < 1e-4f ? 0.f : val);
                    const ui::Color db_col = t.text_dim.mix(t.text, hot_c).mix(t.accent, press_c).with_alpha(db_a);
                    ui.label({col_r.x, rr.y + 4.f + (1.f - db_a) * 5.f, col_r.w, 16.f}, db_txt, t.style(type::micro, db_col, text::tabular_nums), Align::center);
                }
                ui.label({col_r.x, rail_top + rail_h + 7.f, col_r.w, 16.f}, audio::eq_band_labels[i], t.style(type::micro, t.faint().mix(t.text, hot_c), text::tabular_nums),
                         Align::center);
            }
            ui.pop_id();

            if (commit_bands) {
                const auto *preset = audio::match_eq_preset(active_eq.bands);
                const std::string qid = toml_quote(preset ? preset->id : std::string_view("custom")), arr = std::format("{::.1f}", active_eq.bands);
                const std::array<SettingChange, 2> changes{{{"playback.eq", "preset", qid}, {"playback.eq", "bands", arr}}};
                shell_.set_settings(changes);
                eq_draft_.reset();
                playback_.preview_eq(env_.config.playback.eq.to_settings());
            }
        }

        // Preamp tactile fader (bipolar from 0 dB with zero magnetic snap, wheel fine-tuning, double-click / value-click reset).
        rows.slider(
            "eq-preamp", lyren::tr("Preamp"), lyren::tr("Adjust overall level before equalization"), active_eq.preamp, audio::eq_min_db, audio::eq_max_db, 0.5, 0.0,
            [](double v) {
                return small_format<24>("{:+.1f} dB", std::abs(v) < 1e-6 ? 0.0 : v);
            },
            "playback.eq", "preamp", false, true, body_a, eq_cfg.enabled, 56.f, 0.0, 0.025f,
            [&](double v) {
                active_eq.preamp = static_cast<float>(v);
                playback_.preview_eq(active_eq);
            },
            [&] {
                playback_.preview_eq(env_.config.playback.eq.to_settings());
            });
    }

    void SettingsPage::lyrics_tab(ui::Ui &ui, Rows &rows) {
        auto &p = ui.painter();
        auto &desktop = shell_.desktop;

        // The choice of style, then the lyrics as they show on the desktop. Turning them on belongs to the player bar and
        // its shortcut.
        {
            const std::array styles{lyren::tr("Floating lyrics"), lyren::tr("Dynamic Island")};
            int style = desktop.is_island() ? 1 : 0;
            if (rows.segmented("lyric-style", lyren::tr("Display style"), {}, styles, style, true, false)) {
                desktop.set_island(style == 1);
            }
        }
        const bool island = desktop.is_island();
        const float island_k = ui.anim(ui.id("lyric-style-k"), island ? 1.f : 0.f, pace::arrive, ui::ease::emphasized);
        // Room for the island opened, or for two lines of floating lyrics, so that pointing at the island or changing the
        // number of lines moves nothing below. Only large text and translations need more.
        constexpr float pad = 20, island_h = 274, floating_h = 184;
        const Rect stage = rows.row(std::round(std::lerp(std::max(floating_h, lyrics_h_ + 2 * pad), island_h, island_k)) + 2 * pad, false, true).inset(pad);
        if (GnomeExtension *ext = shell_.gnome_extension; ext && ext->available()) {
            using S = GnomeExtension::Status;
            const S st = ext->status();
            const bool in_user_dir = ext->installed_in_user_dir();
            const bool show_update = st == S::enabled && ext->outdated() && in_user_dir;
            const std::string_view hint = st == S::not_installed ? lyren::tr("Install to show desktop lyrics on GNOME")
                                          : st == S::relogin     ? lyren::tr("Installed, log out and back in to activate")
                                          : st == S::enabled     ? lyren::tr(show_update ? "Update available, takes effect after re-login" : "Active for desktop lyrics")
                                          : st == S::disabled    ? lyren::tr("Installed, currently disabled")
                                                                 : lyren::tr("Failed to load in GNOME Shell");
            const Rect rr = rows.row(68, true, true);
            if (rows.visible(rr)) {
                const auto title = lyren::tr("GNOME Shell extension");
                if (ext->busy()) {
                    rows.caption(rr, title, hint, 24.f);
                    ui.spinner(ui::center({rr.right() - 40, rr.y, 20, rr.h}, 16, 16), ui.theme().text_dim, 2);
                } else if (st == S::not_installed || st == S::relogin) {
                    const bool install = st == S::not_installed;
                    const auto label = lyren::tr(install ? "Install" : "Uninstall");
                    const float bw = ui.button_width(label, true);
                    rows.caption(rr, title, hint, bw);
                    if (ui.button(ui.id(install ? "gnome-ext-install" : "gnome-ext-uninstall"), {rr.right() - 20 - bw, rr.y + (rr.h - control::medium) / 2, bw, control::medium},
                                  label, install ? ui::ButtonKind::primary : ui::ButtonKind::secondary, install ? "download" : "trash")) {
                        install ? ext->install() : ext->uninstall();
                    }
                } else {
                    const auto upd_label = lyren::tr("Update");
                    const float upd_w = show_update ? ui.button_width(upd_label, true) : 0.f;
                    const float del_w = in_user_dir ? control::medium : 0.f;
                    constexpr float tog_w = 44.f;
                    rows.caption(rr, title, hint, tog_w + (del_w > 0 ? del_w + 10.f : 0.f) + (upd_w > 0 ? upd_w + 8.f : 0.f));
                    float right = rr.right() - 20;
                    bool on = st == S::enabled;
                    if (ui.toggle(ui.id("gnome-ext-toggle"), {right - tog_w, rr.y + (rr.h - 24) / 2, tog_w, 24}, on)) {
                        ext->set_enabled(on);
                    }
                    right -= tog_w + 10.f;
                    if (in_user_dir) {
                        if (ui.icon_button(ui.id("gnome-ext-uninstall"), {right - del_w, rr.y + (rr.h - control::medium) / 2, del_w, control::medium}, "trash", 15, false,
                                           lyren::tr("Uninstall"))) {
                            ext->uninstall();
                        }
                        right -= del_w + 8.f;
                    }
                    if (show_update && ui.button(ui.id("gnome-ext-update"), {right - upd_w, rr.y + (rr.h - control::medium) / 2, upd_w, control::medium}, upd_label,
                                                 ui::ButtonKind::secondary, "refresh-cw")) {
                        ext->install();
                    }
                }
            }
        }
        const float style_in = island ? island_k : 1 - island_k;
        // Sliders preview their value while held and only write the setting on release.
        auto preview = shell_.stage_theme();
        {
            Fade style_fade(p, style_in);
            rows.extra_dy = (1 - style_in) * 8;
            lyrics_controls(ui, rows, preview);
        }

        if (rows.visible(stage)) {
            // A plain ground. In a light theme only the white words need a dark one.
            const auto &t = ui.theme();
            p.rect(stage, t.bg.mix(t.text, t.dark ? 0.2f : std::lerp(0.84f, 0.04f, island_k)), t.radius_sheet());
            ui.push_clip(stage);
            UseTheme on_desktop(ui, preview);
            if (island_k < 1) {
                Fade fade(p, 1 - island_k);
                if (const float h = desktop.floating(ui, stage, false).h; h != std::exchange(lyrics_h_, h)) {
                    ui.redraw();
                }
            }
            if (island_k > 0) {
                Fade fade(p, island_k);
                desktop.island(ui, stage, false);
            }
            ui.pop_clip();
        }
    }

    void SettingsPage::lyrics_controls(ui::Ui &ui, Rows &rows, ui::Theme &preview) {
        auto &p = ui.painter();
        const auto &lyric_opts = env_.config.desktop_lyrics;
        if (!shell_.desktop.is_island()) {
            {
                const std::array line_labels{lyren::tr("One line"), lyren::tr("Two lines")};
                int line_choice = lyric_opts.lines == 1 ? 0 : 1;
                if (rows.segmented("lyric-lines", lyren::tr("Lines"), {}, line_labels, line_choice, true, false)) {
                    shell_.set_setting("desktop_lyrics", "lines", line_choice == 0 ? "1" : "2");
                }
            }
            {
                const std::array align_labels{lyren::tr("Center"), lyren::tr("Left")};
                int align_choice = lyric_opts.align == LyricAlign::left ? 1 : 0;
                if (rows.segmented("lyric-align", lyren::tr("Alignment"), {}, align_labels, align_choice, false, false)) {
                    shell_.set_setting("desktop_lyrics", "align", align_choice == 1 ? "\"left\"" : "\"center\"");
                }
            }
            preview.lyric_size = rows.slider(
                "lyric-size", lyren::tr("Text size"), {}, preview.lyric_size, 16, 72, 1, 30,
                [](double v) {
                    return small_format<8>("{:.0f}", v);
                },
                "desktop_lyrics", "font_size", false, false);
            {
                const bool follows = lyric_opts.highlight == "accent";
                int chosen = follows ? 0 : -1;
                for (size_t i = 0; i < sung_colors.size(); ++i) {
                    if (same_color(lyric_opts.highlight, sung_colors[i])) {
                        chosen = static_cast<int>(i + 1);
                    }
                }
                const int picked = rows.swatches("sung", lyren::tr("Sung words"), {}, sung_colors.size() + 1, chosen, false, false, [&](size_t i, Rect s) {
                    p.rect(s, i == 0 ? preview.accent : *ui::parse_color(sung_colors[i - 1]), s.w / 2);
                    if (i == 0) {
                        p.icon("image", ui::center(s, 12, 12), preview.on_accent());
                    }
                });
                if (picked >= 0 && picked != chosen) {
                    shell_.set_setting("desktop_lyrics", "highlight", picked == 0 ? "\"accent\"" : '"' + std::string(sung_colors[static_cast<size_t>(picked - 1)]) + '"');
                }
            }
            {
                int chosen = -1;
                for (size_t i = 0; i < rest_colors.size(); ++i) {
                    if (same_color(lyric_opts.color, rest_colors[i])) {
                        chosen = static_cast<int>(i);
                    }
                }
                const int picked = rows.swatches("rest", lyren::tr("Other words"), {}, rest_colors.size(), chosen, false, false, [&](size_t i, Rect s) {
                    p.rect(s, *ui::parse_color(rest_colors[i]), s.w / 2);
                });
                if (picked >= 0 && picked != chosen) {
                    shell_.set_setting("desktop_lyrics", "color", '"' + std::string(rest_colors[static_cast<size_t>(picked)]) + '"');
                }
            }
            bool outlined = preview.lyric_outline.a > 0;
            if (rows.toggle("outline", lyren::tr("Outline"), lyren::tr("Keeps the words readable over bright wallpapers"), outlined, false, false)) {
                shell_.set_setting("desktop_lyrics", "outline", outlined ? outline_on : outline_off);
            }
            rows.bool_setting("lyric-auto-hide", lyren::tr("Auto-hide"), lyren::tr("Fade out when paused or without lyrics"), lyric_opts.auto_hide, "desktop_lyrics", "auto_hide",
                              false, true);
        } else {
            const auto &island_options = lyric_opts.island;
            rows.bool_setting("island-cover", lyren::tr("Cover"), lyren::tr("The album cover at the start of the island"), island_options.cover, "desktop_lyrics.island", "cover",
                              true, false);
            rows.bool_setting("island-ring", lyren::tr("Progress ring"), island_options.cover ? lyren::tr("Playback progress around the cover") : lyren::tr("Needs the cover"),
                              island_options.cover && island_options.progress, "desktop_lyrics.island", "progress", false, false, island_options.cover);
            rows.bool_setting("island-translation", lyren::tr("Translation"), lyren::tr("Show translation when expanded"), island_options.translation, "desktop_lyrics.island",
                              "translation", false, true);
        }

        // Shared desktop lyrics settings: opacity and target display output.
        preview.lyric_opacity = rows.slider(
            "lyric-opacity", lyren::tr("Opacity"), lyren::tr("Transparency of the desktop lyrics overlay"), preview.lyric_opacity, 0.2, 1.0, 0.05, 1.0,
            [](double v) {
                return small_format<8>("{:.0f}%", v * 100.0);
            },
            "desktop_lyrics", "opacity", true, false);
        {
            if (ui.now - outputs_checked_ >= 1.0) {
                cached_outputs_ = shell_.list_outputs();
                outputs_checked_ = ui.now;
            }
            const std::string &current_out = lyric_opts.output;
            auto output_label = [](const std::string &name, const std::string &desc) {
                return desc.empty() ? name : std::format("{} ({})", name, desc);
            };
            const auto out = std::ranges::find(cached_outputs_, current_out, &std::pair<std::string, std::string>::first);
            const int cur_oi = out != cached_outputs_.end() ? static_cast<int>(out - cached_outputs_.begin()) + 1 : (current_out.empty() ? 0 : -1);
            const std::string display_label =
                out != cached_outputs_.end() ? output_label(out->first, out->second) : (current_out.empty() ? std::string(lyren::tr("Auto")) : current_out);
            rows.choice(
                "lyric-output", lyren::tr("Display"), lyren::tr("Monitor where desktop lyrics appear"), display_label, static_cast<int>(cached_outputs_.size()) + 1, cur_oi,
                [&] {
                    cached_outputs_ = shell_.list_outputs();
                    outputs_checked_ = ui.now;
                    std::vector<ui::MenuItem> menu;
                    menu.push_back({.label = std::string(lyren::tr("Auto")),
                                    .action =
                                        [this] {
                                            shell_.set_setting("desktop_lyrics", "output", "\"\"");
                                        },
                                    .checked = current_out.empty()});
                    for (const auto &[name, desc] : cached_outputs_) {
                        menu.push_back({.label = output_label(name, desc),
                                        .action =
                                            [this, name] {
                                                shell_.set_setting("desktop_lyrics", "output", toml_quote(name));
                                            },
                                        .checked = current_out == name});
                    }
                    return menu;
                },
                [this](size_t i) {
                    shell_.set_setting("desktop_lyrics", "output", i == 0 ? "\"\"" : toml_quote(cached_outputs_[i - 1].first));
                },
                false, true, 180.f);
        }
    }

    void SettingsPage::release_cache() {
        cancel_eq_popover(true);
        eq_wave_init_ = false;
        drag_slider_ = wheel_id_ = 0;
        wheel_acc_ = 0.f;
        system_fonts_.reset();
        if (font_scan_ready_.load(std::memory_order_acquire)) {
            if (font_scan_thread_.joinable()) {
                font_scan_thread_.join();
            }
            scanned_fonts_.reset();
            font_scan_started_ = false;
            font_scan_ready_.store(false, std::memory_order_relaxed);
        }
        cached_outputs_.clear();
        cached_outputs_.shrink_to_fit();
        outputs_checked_ = -100;
    }

    void SettingsPage::services_tab(ui::Ui &ui, Rows &rows) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto &entries = env_.providers.entries();
        int connected_count = 0, account_sources = 0;
        for (const auto &entry : entries) {
            if (entry.provider->capabilities.accounts) {
                ++account_sources;
                if (env_.signed_in(entry.source, entry.instance)) {
                    ++connected_count;
                }
            }
        }
        {
            const auto count_str = lyren::trf("{}/{} connected", connected_count, account_sources);
            const auto note_st = t.style(type::caption, t.text_dim);
            const float cw = std::ceil(p.measure(count_str, note_st)) + 1;
            ui.label({rows.x, rows.y, cw, 20}, count_str, note_st);
            if (rows.w - cw > 180) {
                p.icon("lock", {rows.x + cw + 14, rows.y + 4, 12, 12}, t.faint());
                ui.label({rows.x + cw + 30, rows.y, rows.w - cw - 30, 20}, lyren::tr("Sign-ins are encrypted on this device"), t.style(type::caption, t.faint()));
            }
            rows.y += 28;
        }

        std::optional<SourceKey> open_profile_of, sign_in_of, sign_out_of, switch_to;
        std::optional<std::pair<std::string, std::string>> remove_subsonic;
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto &entry = entries[i];
            const auto &caps = entry.provider->capabilities;
            const auto &account = library_.shelf(entry.source, entry.instance).account;
            const bool has_acct = caps.accounts;
            const bool is_subsonic = entry.source == Source::subsonic;
            const bool in = has_acct && env_.signed_in(entry.source, entry.instance);
            const bool active = entry.source == browser_.active() && entry.instance == browser_.active_key().instance;
            const bool qr = caps.qr_login;
            const bool signer_only = has_acct && accounts_.signer_connected(entry.source, entry.instance);
            const Rect rr = rows.row(68, i == 0, i + 1 == entries.size());
            const ui::Id rid = ui::sub_id(ui.id("svc-row"), i);

            const Rect face{rr.x + 20, rr.y + (rr.h - 40) / 2, 40, 40};
            if (active) {
                p.rect(face.inset(-2.5f), {}, 22.5f, t.accent.with_alpha(0.85f), 1.5f);
            }
            const bool is_local = entry.source == Source::local;
            source_face(ui, face, entry.source, account ? std::optional<std::string_view>(account->avatar) : std::nullopt);

            // Right-aligned icon actions on a uniform grid.
            float right = rr.right() - 20;
            auto slot = [&] {
                const Rect r{right - control::medium, rr.y + (rr.h - control::medium) / 2, control::medium, control::medium};
                right = r.x - 6;
                return r;
            };
            if (is_local) {
                if (local_) {
                    const Rect scan_r = slot();
                    if (local_->scanning()) {
                        ui.spinner(ui::center(scan_r, 16, 16), t.text_dim, 2);
                    } else if (ui.icon_button(ui::sub_id(rid, 6), scan_r, "refresh-cw", 15, false, lyren::tr("Rescan"))) {
                        local_->rescan();
                    }
                }
                if (ui.icon_button(ui::sub_id(rid, 7), slot(), "folder", 16, false, lyren::tr("Folders"))) {
                    shell_.dialogs.manage_local_folders(ui);
                }
            } else if (has_acct) {
                if (is_subsonic && accounts_.on_remove_subsonic && ui.icon_button(ui::sub_id(rid, 8), slot(), "trash", 15, false, lyren::tr("Remove server"))) {
                    remove_subsonic = {entry.instance, entry.name};
                }
                if (in) {
                    if (ui.icon_button(ui::sub_id(rid, 3), slot(), "log-out", 16, false, lyren::tr("Sign out"))) {
                        sign_out_of = SourceKey{entry.source, entry.instance};
                    }
                    if (caps.session_import && ui.icon_button(ui::sub_id(rid, 4), slot(), "pencil", 15, false, lyren::tr("Edit connection"))) {
                        sign_in_of = SourceKey{entry.source, entry.instance};
                    }
                    if (account && ui.icon_button(ui::sub_id(rid, 2), slot(), "user", 16, false, lyren::tr("My profile"))) {
                        open_profile_of = SourceKey{entry.source, entry.instance};
                    }
                } else {
                    if (signer_only && ui.icon_button(ui::sub_id(rid, 5), slot(), "log-out", 16, false, lyren::tr("Disconnect signing service"))) {
                        sign_out_of = SourceKey{entry.source, entry.instance};
                    }
                    const auto tip = lyren::tr(qr ? "Scan to sign in" : is_subsonic ? "Connect server" : "Connect account");
                    if (ui.icon_button(ui::sub_id(rid, 1), slot(), qr ? "qr-code" : "link", 16, true, tip)) {
                        sign_in_of = SourceKey{entry.source, entry.instance};
                    }
                }
            }
            if (right < rr.right() - 20) {
                right -= 4;
            }

            const float tx = face.right() + 14, text_w = std::max(0.f, right - tx);
            const auto name_style = t.style(type::body, t.text, text::semibold);
            const auto [b1, b2] = two_line_baselines(p, rr, name_style.size, t.fs(type::caption), 4.f);
            const float nw = p.text(tx, b1, lyren::tr(entry.name), name_style, text_w);
            if (account && account->vip) {
                const auto vip_st = t.style(type::micro, t.accent, text::semibold);
                if (nw + 8 + p.measure("VIP", vip_st) <= text_w) {
                    p.text(tx + nw + 8, b1, "VIP", vip_st);
                }
            }

            std::string local_status;
            if (is_local && local_) {
                if (local_->scanning()) {
                    local_status = std::string(lyren::tr("Scanning folders..."));
                } else if (local_->folders().empty()) {
                    local_status = std::string(lyren::tr("No folders added"));
                } else {
                    local_status = lyren::trf("{} songs, {} folders", local_->all_tracks().size(), local_->folders().size());
                }
            }
            const std::string_view status = is_local && local_    ? std::string_view(local_status)
                                            : !has_acct           ? lyren::tr("No sign-in required")
                                            : account             ? std::string_view(account->name)
                                            : in                  ? lyren::tr("Loading account")
                                            : is_subsonic         ? lyren::tr("Not connected")
                                            : signer_only         ? lyren::tr("Signing service connected, not signed in")
                                            : caps.session_import ? lyren::tr("Not signed in, anonymous playback ready")
                                                                  : lyren::tr("Not signed in");
            p.text(tx, b2, status, t.style(type::caption, (!has_acct || account || signer_only) ? t.text_dim : t.faint()), text_w);

            // Clicking the info area switches to that platform.
            if (const auto hit = ui.interact(rid, {rr.x + 12, rr.y + 6, std::max(0.f, right - rr.x - 16), rr.h - 12}); !active) {
                if (hit.hovered) {
                    ui.cursor = wl::Cursor::pointer;
                }
                if (hit.clicked) {
                    switch_to = SourceKey{entry.source, entry.instance};
                }
            }
        }
        bool add_subsonic = false;
        if (accounts_.on_upsert_subsonic) {
            add_subsonic = rows.button("add-subsonic", lyren::tr("Self-hosted server"), lyren::tr("Connect Navidrome, Gonic, or another OpenSubsonic server"),
                                       lyren::tr("Add server"), "plus", true, true);
        }
        if (remove_subsonic) {
            auto [inst, name] = std::move(*remove_subsonic);
            ui.confirm(std::string(lyren::tr("Remove Subsonic server")), lyren::trf("{} will be removed from Lyren.", name), std::string(lyren::tr("Remove")), "trash",
                       [this, inst = std::move(inst)] {
                           accounts_.remove_subsonic(inst);
                       });
        } else if (add_subsonic) {
            shell_.account.open(ui);
            accounts_.begin_add_subsonic();
        } else if (open_profile_of) {
            browser_.open_own_profile(std::move(*open_profile_of));
        } else if (switch_to) {
            browser_.switch_platform(switch_to->source, std::move(switch_to->instance));
        } else if (sign_in_of) {
            shell_.account.open(ui);
            accounts_.begin(std::move(*sign_in_of));
        } else if (sign_out_of) {
            accounts_.sign_out(std::move(*sign_out_of));
        }
    }

    void SettingsPage::general_tab(ui::Ui &ui, Rows &rows) {
        const std::array<std::string_view, 2> language_labels{"中文", "English"};
        int language = env_.config.interface.language == Language::zh ? 0 : 1;
        if (rows.segmented("language", lyren::tr("Language"), {}, language_labels, language, true, false)) {
            shell_.set_setting("interface", "language", language == 0 ? "\"zh\"" : "\"en\"");
        }
        {
            static constexpr std::array<std::string_view, 6> spd_labels{"0.5x", "0.75x", "1x", "1.5x", "2x", "3x"};
            int spd_idx = -1;
            const double cur_speed = clamp_scroll_speed(env_.config.interface.scroll_speed);
            for (size_t i = 0; i < scroll_speeds.size(); ++i) {
                if (std::abs(scroll_speeds[i] - cur_speed) < 0.01) {
                    spd_idx = static_cast<int>(i);
                    break;
                }
            }
            const auto custom_spd = spd_idx < 0 ? small_format<16>("{:g}x", cur_speed) : SmallText<16>{};
            rows.dropdown(
                "scroll-speed", lyren::tr("Scroll speed"), {}, spd_labels, spd_idx, custom_spd,
                [this](size_t i) {
                    shell_.set_setting("interface", "scroll_speed", std::format("{:.2f}", scroll_speeds[i]));
                },
                false, false, 180.f, text::medium | text::tabular_nums);
        }
        {
            const std::array<std::string_view, 6> fps_labels{lyren::tr("Display rate"), "30 fps", "60 fps", "90 fps", "120 fps", "144 fps"};
            const int cur_fps = std::max(0, env_.config.render.max_fps);
            const int fps_idx = find_index(frame_rates, cur_fps);
            const auto custom_fps = fps_idx < 0 ? small_format<16>("{} fps", cur_fps) : SmallText<16>{};
            rows.dropdown(
                "frame-rate", lyren::tr("Animation frame rate"), lyren::tr("Lower rates save power"), fps_labels, fps_idx, custom_fps,
                [this](size_t i) {
                    shell_.set_setting("render", "max_fps", std::to_string(frame_rates[i]));
                },
                false, false, 180.f, text::medium | text::tabular_nums);
        }
        const std::array gpus{lyren::tr("Integrated"), lyren::tr("Dedicated")};
        int gpu = static_cast<int>(env_.config.gpu.device);
        if (rows.segmented("gpu", lyren::tr("Graphics"), lyren::tr("Takes effect after a restart"), gpus, gpu, false, false)) {
            shell_.set_setting("gpu", "device", gpu == 0 ? "\"integrated\"" : "\"discrete\"");
        }
        rows.bool_setting("close-to-background", lyren::tr("Close to background"), lyren::tr("Keep playing in the background when the window closes"),
                          env_.config.interface.close_to_background, "interface", "close_to_background", false, false);
        rows.bool_setting("check-updates", lyren::tr("Automatic update checks"), lyren::tr("Check GitHub Releases for new versions on startup"),
                          env_.config.interface.check_updates, "interface", "check_updates", false, true);

        const auto audio_bytes = format_bytes(audio_cache_bytes_);
        const auto image_bytes = format_bytes(images_.bytes() + images_.disk_bytes());
        const auto cache_hint = pinned_cache_bytes_ > 0 ? small_trf<128>("Audio {} (Offline {}), Images {}", std::string_view(audio_bytes),
                                                                         std::string_view(format_bytes(pinned_cache_bytes_)), std::string_view(image_bytes))
                                                        : small_trf<128>("Audio {}, Images {}", std::string_view(audio_bytes), std::string_view(image_bytes));
        const bool clear = rows.button("clear-cache", lyren::tr("Cache"), cache_hint, lyren::tr("Clear"), "trash", true, false);
        if (clear) {
            images_.clear();
        }
        if (clear || (!cache_query_pending_ && (cache_checked_ < 0 || ui.now - cache_checked_ >= 5.0))) {
            cache_query_pending_ = true;
            cache_checked_ = ui.now;
            using enum audio::Spool::CacheAction;
            audio::Spool::update_cache(clear ? clear_unpinned : inspect, [this, gate = cache_gate_, clear](audio::Spool::CacheStats stats) {
                gate->post([this, stats, clear] {
                    cache_query_pending_ = false;
                    if (clear) {
                        env_.notify_keyed("cache", std::string(lyren::tr(stats.pinned ? "Cache cleared (offline songs kept)" : "Cache cleared")), "trash");
                    }
                    if (audio_cache_bytes_ != stats.total || pinned_cache_bytes_ != stats.pinned) {
                        audio_cache_bytes_ = stats.total;
                        pinned_cache_bytes_ = stats.pinned;
                        env_.redraw();
                    }
                });
            });
        }
        if (rows.button("shortcuts", lyren::tr("Keyboard shortcuts"), lyren::tr("Customize bindings, single-key toggle, and CLI commands"), lyren::tr("Open"), "keyboard", false,
                        false)) {
            shell_.show_shortcuts(ui);
        }
        if (rows.button("config-file", lyren::tr("Config file"), lyren::tr("Corner radius and custom color overrides live here"), lyren::tr("Open"), "file-cog", false, false)) {
            shell_.open_config();
        }
        if (rows.button("purge-data", lyren::tr("User data"), lyren::tr("Delete config, accounts, local playlists, cache, and GNOME extension, then quit"), lyren::tr("Delete all"),
                        "trash", false, true)) {
            ui.confirm(std::string(lyren::tr("Delete all user data")),
                       std::string(lyren::tr("This permanently removes Lyren's config, saved accounts, local playlists, listening history, cache, and GNOME Shell extension, then "
                                             "quits Lyren. Exported files in your Pictures and Music folders are kept.")),
                       std::string(lyren::tr("Delete and quit")), "trash", [this] {
                           shell_.purge_data();
                       });
        }

        // About & version status card.
        {
            const Rect rr = rows.row(68, true, true);
            if (rows.visible(rr)) {
                auto &p = ui.painter();
                const auto &t = ui.theme();
                auto &upd = shell_.updates;
                const auto st = upd.status();

                float right = rr.right() - 20;
                if (st == Updates::Status::checking) {
                    const Rect spin{right - control::medium, rr.y + (rr.h - control::medium) / 2, control::medium, control::medium};
                    ui.spinner(ui::center(spin, 16, 16), t.text_dim, 2);
                    right = spin.x - 10;
                } else if (st == Updates::Status::available) {
                    const Rect recheck{right - control::medium, rr.y + (rr.h - control::medium) / 2, control::medium, control::medium};
                    if (ui.icon_button(ui.id("update-recheck"), recheck, "refresh-cw", 15, false, lyren::tr("Check for updates"))) {
                        upd.check(false);
                    }
                    right = recheck.x - 8;
                    const auto view_lbl = lyren::tr("View release");
                    const float vw = ui.button_width(view_lbl, true);
                    const Rect vbtn{right - vw, rr.y + (rr.h - control::medium) / 2, vw, control::medium};
                    if (ui.button(ui.id("update-open"), vbtn, view_lbl, ui::ButtonKind::tonal, "download")) {
                        upd.open_release();
                    }
                    right = vbtn.x - 14;
                } else {
                    const auto check_lbl = lyren::tr("Check for updates");
                    const float cw = ui.button_width(check_lbl, true);
                    const Rect cbtn{right - cw, rr.y + (rr.h - control::medium) / 2, cw, control::medium};
                    if (ui.button(ui.id("update-check"), cbtn, check_lbl, ui::ButtonKind::secondary, "refresh-cw")) {
                        upd.check(false);
                    }
                    right = cbtn.x - 14;
                }

                const float tx = rr.x + 20, text_w = std::max(0.f, right - tx);
                const auto title_st = t.style(type::body, t.text, text::semibold);
                const auto [b1, b2] = two_line_baselines(p, rr, title_st.size, t.fs(type::caption), 4.f);
                const float name_w = std::min(std::ceil(p.measure("Lyren", title_st)) + 1, text_w);
                p.text(tx, b1, "Lyren", title_st, name_w);
                const auto ver_text = small_format<32>("v{}", upd.current());
                const auto ver_st = t.style(type::caption, t.text_dim, text::tabular_nums);
                if (name_w + 8 + p.measure(ver_text, ver_st) <= text_w) {
                    p.text(tx + name_w + 8, b1, ver_text, ver_st);
                }

                std::string status_str;
                ui::Color status_col = t.text_dim;
                switch (st) {
                    case Updates::Status::idle:
                        status_str = "GitHub Releases";
                        break;
                    case Updates::Status::checking:
                        status_str = std::string(lyren::tr("Checking for updates..."));
                        break;
                    case Updates::Status::up_to_date:
                        status_str = std::string(lyren::tr("Up to date"));
                        break;
                    case Updates::Status::available:
                        status_str = lyren::trf("Update available: v{}", upd.latest());
                        status_col = t.accent;
                        break;
                    case Updates::Status::failed:
                        status_str = std::string(lyren::tr("Could not check for updates"));
                        break;
                }
                p.text(tx, b2, status_str, t.style(type::caption, status_col), text_w);
            }
        }
    }

    // A window in miniature, in the colours of a theme: sidebar, page with covers, and a player bar.
    void SettingsPage::theme_mock(ui::Ui &ui, Rect m, const ui::ColorScheme &s, ui::Color accent, bool neutral) {
        auto &p = ui.painter();
        p.rect(m, s.bg, 12);
        const Rect side{m.x + 10, m.y + 14, m.w * 0.22f, m.h - 44};
        for (int i = 0; i < 4; ++i) {
            const float bw = side.w - 6 - static_cast<float>(i % 2) * 8;
            p.rect({side.x, side.y + static_cast<float>(i) * 12, bw, 6}, i == 0 ? accent.with_alpha(0.9f) : s.text.with_alpha(0.16f), 3);
        }
        const Rect page{side.right() + 8, m.y + 8, m.right() - side.right() - 16, m.h - 38};
        p.rect(page, s.surface, 7, s.border.with_alpha(0.55f), 1);
        const float mock_wash = neutral ? (s.dark ? 0.05f : 0.03f) : (s.dark ? 0.14f : 0.07f);
        p.gradient({page.x, page.y, page.w, page.h * 0.5f}, accent.with_alpha(mock_wash), accent.with_alpha(0), 7);
        p.rect({page.x + 10, page.y + 10, page.w * 0.34f, 7}, s.text.with_alpha(0.78f), 3.5f);
        const float cw = (page.w - 20 - 16) / 3;
        for (int i = 0; i < 3; ++i) {
            const Rect c{page.x + 10 + static_cast<float>(i) * (cw + 8), page.y + 26, cw, std::min(cw, page.h - 34)};
            if (i == 0 && playback_.current()) {
                cover(ui, c, playback_.current()->cover, 4, "");
            } else {
                const ui::Color tile_c = s.dark ? s.elevated.mix(accent, 0.24f - 0.07f * static_cast<float>(i)) : s.bg.mix(accent, 0.22f - 0.05f * static_cast<float>(i));
                p.rect(c, tile_c, 4);
            }
        }
        const Rect console{m.x + 8, m.bottom() - 24, m.w - 16, 18};
        p.rect(console, s.surface, 6, s.border.with_alpha(0.45f), 1);
        const float by = console.y + console.h / 2;
        p.rect({console.x + 6, by - 5, 10, 10}, s.text.with_alpha(0.22f), 2.5f);
        p.rect({console.x + 21, by - 2, m.w * 0.14f, 4}, s.text.with_alpha(0.3f), 2);
        const float rail_x = m.x + m.w * 0.42f, rail_w = m.w * 0.36f;
        const bool wave_on = env_.config.interface.progress == ProgressStyle::wave;
        constexpr float tau = 2 * std::numbers::pi_v<float>;
        const bool live = wave_on && playback_.playing() && ui.theme().motion > 0;
        const float speed = live ? 1.f / ui.theme().motion : 0.f;
        const float phase = live ? -static_cast<float>(std::fmod(ui.now * 1.1 * speed, 1.0)) * tau : 0.f;
        const float prog = live ? 0.42f + 0.14f * std::sin(static_cast<float>(ui.now) * 0.7f * speed) : 0.48f;
        if (live) {
            ui.keep_animating();
        }
        p.wave({rail_x, by - 1, rail_w, 2}, rail_w * prog, wave_on ? 1.4f : 0.f, 14, phase, accent, s.text.with_alpha(0.16f));
        p.rect({rail_x - 12, by - 4, 8, 8}, s.text.with_alpha(0.85f), 4);
    }

} // namespace lyren
