#include <algorithm>
#include <array>
#include <cmath>
#include <inplace_vector>
#include <numbers>
#include <ranges>

#include "core/i18n.hpp"
#include "ui/ui.hpp"

namespace lyren::ui {

    constexpr Color white{1, 1, 1, 1};

    bool Ui::button(Id id, Rect r, std::string_view label, ButtonKind kind, std::string_view icon, std::string_view tip) {
        const Theme &t = *theme_;
        auto it = interact(id, r);
        if (it.hovered) {
            cursor = wl::Cursor::pointer;
        }
        const auto [hot, down] = feel(id, it);
        r = r.inset(down * 1.2f);
        Color bg, fg = t.text;
        switch (kind) {
            case ButtonKind::primary:
                bg = t.accent.mix(white, 0.08f * hot).mix({0, 0, 0, 1}, 0.1f * down);
                fg = t.on_accent();
                break;
            case ButtonKind::danger:
                bg = t.danger.mix(white, 0.08f * hot).mix({0, 0, 0, 1}, 0.1f * down);
                fg = white;
                break;
            case ButtonKind::secondary:
            case ButtonKind::tonal: {
                const float on = anim(sub_id(id, 0x5a), kind == ButtonKind::tonal ? 1.f : 0.f, pace::steady);
                bg = t.fill(1.25f + 0.75f * hot + 0.5f * down).mix(t.accent.with_alpha(0.13f + 0.07f * hot + 0.05f * down), on);
                fg = t.text.mix(t.accent, on);
                break;
            }
            case ButtonKind::ghost:
                bg = t.fill(1.15f * hot + 0.6f * down);
                fg = t.text_dim.mix(t.text, hot);
                break;
        }
        p_->rect(r, bg, t.round(r.h));
        const TextStyle st = t.style(type::label, fg, text::medium);
        const auto *sh = label.empty() ? nullptr : &p_->shape(label, st);
        const float tw = sh ? sh->width * st.size : 0.f, iw = icon.empty() ? 0 : label.empty() ? 16 : 22;
        const float x = r.x + (r.w - tw - iw) / 2 - (!icon.empty() && sh ? 2.f : 0.f);
        if (!icon.empty()) {
            p_->icon(icon, {x, r.y + (r.h - 16) / 2, 16, 16}, fg);
        }
        if (sh) {
            p_->text_in_shaped({x + iw, r.y, tw + 1, r.h}, label, *sh, st);
        }
        if (it.hovered && !it.held) {
            tooltip(id, r, tip);
        }
        return it.clicked;
    }

    float Ui::button_width(std::string_view label, bool icon) {
        const float w = p_->measure(label, theme_->style(type::label, {}, text::medium));
        return std::round(w + (icon ? 22 : 0) + (label.empty() ? 18 : icon ? 32 : 36));
    }

    bool Ui::icon_button(Id id, Rect r, std::string_view icon, float icon_size, bool active, std::string_view tip) {
        const Theme &t = *theme_;
        auto it = interact(id, r);
        if (it.hovered) {
            cursor = wl::Cursor::pointer;
        }
        const auto [hot, down] = feel(id, it);
        const float on = anim(sub_id(id, 0x5a), active ? 1.f : 0.f, pace::steady);
        Rect bg = r.inset(down * 1.5f);
        if (hot > 0) {
            p_->rect(bg, t.fill((1.25f + 0.65f * down) * hot), t.round(std::min(bg.w, bg.h)));
        }
        const float zoom = (icon_size - down * 1.2f) / icon_size;
        p_->set_zoom(zoom, r.x + r.w / 2, r.y + r.h / 2);
        p_->icon(icon, center(r, icon_size, icon_size), t.text_dim.mix(t.text, hot).mix(t.accent, on));
        p_->set_zoom(1);
        if (it.hovered && !it.held) {
            tooltip(id, r, tip);
        }
        return it.clicked;
    }

    float Ui::chip_width(std::string_view label, bool icon, bool lead) {
        return std::ceil(p_->measure(label, theme_->style(type::label, {}))) + 28 + (icon ? 18 : 0) + (lead ? 22 : 0);
    }

    bool Ui::chip(Id id, Rect r, std::string_view label, bool selected, std::string_view icon, std::string_view lead) {
        const Theme &t = *theme_;
        auto it = interact(id, r);
        if (it.hovered) {
            cursor = wl::Cursor::pointer;
        }
        const auto [hot, down] = feel(id, it);
        const float on = anim(sub_id(id, 0x5e), selected ? 1 : 0, pace::steady);
        r = r.inset(down * 1.2f);
        p_->rect(r, t.fill(1 + 0.75f * hot).mix(t.accent.with_alpha(0.16f + 0.05f * hot), on), t.round(r.h));
        const Color fg = t.text_dim.mix(t.text, hot).mix(t.accent, on);
        const TextStyle st = t.style(type::label, fg);
        const auto *sh = label.empty() ? nullptr : &p_->shape(label, st);
        const float tw = sh ? sh->width * st.size : 0.f;
        const float lx = lead.empty() ? 0.f : 22.f;
        const float trail = icon.empty() ? 0.f : 18.f;
        const float max_tw = std::max(0.f, r.w - 28.f - lx - trail);
        const float drawn_tw = std::min(tw, max_tw);
        if (!lead.empty()) {
            p_->icon(lead, {r.x + 12, r.y + (r.h - 16) / 2, 16, 16}, fg);
        }
        if (sh && max_tw > 0.f) {
            p_->text_in_shaped({r.x + 14 + lx, r.y, max_tw + 1.f, r.h}, label, *sh, st);
        }
        if (!icon.empty()) {
            const float ix = std::min(r.x + 18 + lx + drawn_tw, r.right() - 24.f);
            p_->icon(icon, {ix, r.y + (r.h - 14) / 2, 14, 14}, fg);
        }
        return it.clicked;
    }

    float Ui::select_width(std::string_view label, float min_w, float max_w, uint8_t features, std::string_view lead, bool has_trail) {
        const float text_w = std::ceil(p_->measure(label, theme_->style(type::label, {}, features)));
        const float pad = (lead.empty() ? 14.f : 34.f) + (has_trail ? 32.f : 14.f);
        return std::clamp(text_w + pad, std::min(min_w, max_w), max_w);
    }

    bool Ui::select(Id id, Rect r, std::string_view label, uint8_t features, std::string_view lead, bool open, std::string_view trail) {
        const Theme &t = *theme_;
        const bool is_open = open || menu_open_for(id);
        const auto it = interact(id, r);
        if (it.hovered) {
            cursor = wl::Cursor::pointer;
        }
        const auto [hot, down] = feel(id, it, pace::quick);
        const float lit = anim_zero(sub_id(id, 0x5c), is_open ? 1.f : 0.f, pace::quick);
        const Rect box = r.inset(down);
        const Color bg = t.fill(1.f + 0.75f * std::max(hot, lit * 0.65f));
        if (lit > 0.01f) {
            p_->rect(box, bg, t.round(box.h), t.accent.with_alpha(0.75f * lit), 1.f);
        } else {
            p_->rect(box, bg, t.round(box.h));
        }
        const float lx = lead.empty() ? 14.f : 34.f, rx = trail.empty() ? 14.f : 30.f;
        if (!lead.empty()) {
            p_->icon(lead, {box.x + 12.f, box.y + (box.h - 16.f) / 2.f, 16.f, 16.f}, t.text_dim.mix(t.text, std::max(hot, lit)));
        }
        const TextStyle val_st = t.style(type::label, t.text, features);
        this->label({box.x + lx, box.y, std::max(0.f, box.w - lx - rx), box.h}, label, val_st, trail.empty() && lead.empty() ? Align::center : Align::left);
        if (!trail.empty()) {
            const float isz = trail == "chevrons-up-down" ? 13.f : 12.f;
            p_->icon(trail, {box.right() - 24.f, box.y + (box.h - isz) / 2.f, isz, isz}, t.text_dim.mix(t.text, hot).mix(t.accent, lit));
        }
        return it.clicked;
    }

    bool Ui::link(Id id, Rect r, std::string_view s, const TextStyle &style) {
        const Theme &t = *theme_;
        const auto &sh = p_->shape(s, style);
        r.w = std::min(std::ceil(sh.width * style.size) + 1, r.w);
        auto it = interact(id, r);
        const float hot = anim_zero(id, it.hovered ? 1 : 0, pace::quick);
        TextStyle st = style;
        st.color = style.color.mix(t.text, 0.6f * hot);
        const float w = p_->text_in_shaped(r, s, sh, st);
        if (hot > 0) {
            const float a = p_->ascent(st.size), d = p_->descent(st.size);
            p_->rect({r.x, std::round(r.y + (r.h - a - d) / 2 + a + 2), w, 1}, st.color.with_alpha(0.55f * hot));
        }
        if (it.hovered) {
            cursor = wl::Cursor::pointer;
        }
        return it.clicked;
    }

    bool Ui::slider(Id id, Rect r, float &value, bool accent) {
        const Theme &t = *theme_;
        auto it = interact(id, r);
        if (it.hovered || it.held) {
            cursor = wl::Cursor::pointer;
        }
        bool changed = false;
        if ((it.pressed || it.held || it.released) && r.w > 0) {
            const float v = std::clamp((it.drag_x - r.x) / r.w, 0.f, 1.f);
            changed = v != value;
            value = v;
        }
        const float hot = spring_zero(sub_id(id, 0x51), it.hovered || it.held ? 1.f : 0.f, 180, 0.25f);
        const float press = spring_zero(sub_id(id, 0x52), it.held ? 1.f : 0.f, 160, 0.34f);
        const float hot_clamped = std::clamp(hot, 0.f, 1.f);
        const float th = 2.6f + 1.4f * hot_clamped;
        const float cy = r.y + r.h / 2;
        const bool dragging = !it.pressed && (it.held || it.released);
        const float shown = std::clamp(spring(sub_id(id, 0x53), value, dragging ? 0.f : 180.f), 0.f, 1.f);
        const float filled = std::clamp(r.w * shown, 0.f, r.w);
        const Color fill = accent ? t.accent : t.text_dim.mix(t.text, hot_clamped);
        p_->wave({r.x, cy - th / 2, r.w, th}, filled, 0, 26, 0, fill, t.text.with_alpha(0.14f));
        const float knob = 10.5f * hot + 1.8f * press;
        if (knob > 0.5f) {
            const Rect k{r.x + filled - knob / 2, cy - knob / 2, knob, knob};
            p_->shadow(k, knob / 2, 8, t.shadow.with_alpha(hot_clamped));
            p_->rect(k, white, knob / 2, t.dark ? Color{} : t.line(1.2f), t.dark ? 0.f : 1.f);
        }
        return changed;
    }

    void Ui::draw_fader(Rect r, float shown, std::optional<float> center, float hot, float press, bool vertical) {
        const Theme &t = *theme_;
        const float v = std::clamp(shown, 0.f, 1.f);
        const float h = std::clamp(hot, -0.35f, 1.45f), pr = std::clamp(press, -0.35f, 1.45f);
        const float hc = std::clamp(hot, 0.f, 1.f), prc = std::clamp(press, 0.f, 1.f);
        const float detent = center ? std::clamp(1.f - std::abs(v - *center) / 0.012f, 0.f, 1.f) * hc : 0.f;
        constexpr float groove = 6.f, cap_base = 10.f;
        const float span = vertical ? r.h : r.w, travel = std::max(0.f, span - cap_base);
        const float k = cap_base * 0.5f + travel * v;
        const float along = cap_base + 1.4f * h - 1.8f * pr;
        const float cross = std::min(vertical ? r.w : r.h, 20.f) + 2.4f * h + 1.6f * pr + 1.4f * detent;
        const float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
        // Maps (along-axis start, along-axis length, cross-axis width) identically for horizontal and 90°-mirrored vertical faders.
        auto box = [&](float a0, float alen, float cw) {
            return vertical ? Rect{cx - cw * 0.5f, r.bottom() - a0 - alen, cw, alen} : Rect{r.x + a0, cy - cw * 0.5f, alen, cw};
        };

        p_->rect(box(0.f, span, groove), t.text.with_alpha(t.dark ? 0.14f : 0.11f), groove * 0.5f);
        const Color fill_col = t.accent.with_alpha((center ? 0.78f : 0.82f) + (center ? 0.22f : 0.18f) * hc);
        if (center) {
            const float c = cap_base * 0.5f + travel * std::clamp(*center, 0.f, 1.f);
            if (!vertical) {
                const float tick_h = 10.f + 16.f * detent;
                const Color tick_col = t.text.with_alpha(t.dark ? 0.18f : 0.16f).mix(t.accent, 0.85f * detent);
                p_->rect({std::round(r.x + c - 0.5f), cy - tick_h * 0.5f, 1.f, tick_h}, tick_col);
            }
            if (const float fl = std::abs(k - c); fl > 0.5f) {
                p_->rect(box(std::min(c, k), fl, groove), fill_col, groove * 0.5f);
            }
        } else if (k > 0.5f) {
            p_->rect(box(0.f, k, groove), fill_col, groove * 0.5f);
        }

        const Rect cap = box(k - along * 0.5f, along, cross);
        const float cr = std::min(cap.w, cap.h) * 0.5f;
        p_->shadow({cap.x, cap.y + 1.5f + 1.2f * hc, cap.w, cap.h}, cr, 6.f + 3.5f * hc + 2.f * prc, t.shadow.with_alpha(0.50f + 0.28f * hc));
        p_->rect(cap, t.dark ? t.text.mix(white, 0.45f) : white, cr, t.dark ? Color{} : t.line(1.35f), t.dark ? 0.f : 1.f);
        const float notch_lit = std::max(prc, detent * 0.85f);
        const Color notch_col = t.accent.luminance() > 0.45f ? Color{0.1f, 0.1f, 0.12f, 0.24f + 0.42f * std::max(hc, notch_lit)}
                                                             : Color{0.1f, 0.1f, 0.12f, 0.24f + 0.20f * std::max(hc, notch_lit)}.mix(t.accent, 0.82f * notch_lit);
        p_->rect(box(k - 0.75f, 1.5f, std::min(8.f, cross * 0.42f)), notch_col, 0.75f);
    }

    bool Ui::fader(Id id, Rect r, float &value, std::optional<float> center, float snap_zone, std::optional<float> reset_to, bool *reset) {
        const auto it = interact(id, r);
        if (it.hovered || it.held) {
            cursor = wl::Cursor::pointer;
        }
        bool changed = false, dragging = false;
        if (reset) {
            *reset = false;
        }
        if (reset_to && it.double_clicked) {
            const float target = std::clamp(*reset_to, 0.f, 1.f);
            changed = value != target;
            value = target;
            if (reset) {
                *reset = true;
            }
            if (is_active(id)) {
                fader_reset_id_ = id;
            }
        } else if (fader_reset_id_ == id) {
        } else if (it.pressed || it.held || it.released) {
            float norm = std::clamp((it.drag_x - (r.x + 5.f)) / std::max(1.f, r.w - 10.f), 0.f, 1.f);
            if (center && snap_zone > 0.f) {
                const float c = std::clamp(*center, 0.f, 1.f), d = snap_zone;
                norm = std::abs(norm - c) <= d ? c : (norm > c ? c + (1.f - c) * (norm - c - d) / (1.f - c - d) : c - c * (c - d - norm) / (c - d));
            }
            changed = norm != value;
            dragging = !it.pressed && it.held && changed;
            value = norm;
        }
        const float hot = spring_zero(sub_id(id, 0x51), it.hovered || it.held ? 1.f : 0.f, 240.f, 0.36f);
        const float press = spring_zero(sub_id(id, 0x52), it.held ? 1.f : 0.f, 280.f, 0.48f);
        const float shown = std::clamp(spring(sub_id(id, 0x53), value, dragging ? 55.f : 380.f, dragging ? 0.f : 0.45f), 0.f, 1.f);
        draw_fader(r, shown, center, hot, press, false);
        return changed;
    }

    bool Ui::tabs(Id id, Rect r, std::span<const std::string_view> labels, int &selected) {
        if (labels.empty() || r.w <= 0) {
            return false;
        }
        bool changed = false;
        if (tabs_picked_id_ == id) {
            tabs_picked_id_ = 0;
            if (tabs_picked_idx_ >= 0 && tabs_picked_idx_ < static_cast<int>(labels.size()) && selected != tabs_picked_idx_) {
                selected = tabs_picked_idx_;
                changed = true;
            }
        }
        const Theme &t = *theme_;
        const TextStyle st = t.style(type::lead, t.text, text::medium);
        constexpr float max_gap = 28.f, min_gap = 14.f, more_w = 28.f, more_gap = 10.f;

        const size_t n = std::min(labels.size(), size_t{16});
        std::array<const text::Shaped *, 16> shaped{};
        std::array<float, 16> widths{};
        float sum_w = 0;
        for (size_t i = 0; i < n; ++i) {
            const auto &sh = p_->shape(labels[i], st);
            shaped[i] = &sh;
            widths[i] = sh.width * st.size;
            sum_w += widths[i];
        }

        const int sel = std::clamp(selected, 0, static_cast<int>(n) - 1);
        std::inplace_vector<int, 16> shown;
        float gap = max_gap;
        const bool overflow = n > 1 && sum_w + static_cast<float>(n - 1) * min_gap > r.w;
        float avail = r.w;
        if (!overflow) {
            gap = n > 1 ? std::clamp((r.w - sum_w) / static_cast<float>(n - 1), min_gap, max_gap) : max_gap;
            for (size_t i = 0; i < n; ++i) {
                shown.push_back(static_cast<int>(i));
            }
        } else {
            gap = min_gap;
            avail = std::max(0.f, r.w - more_w - more_gap);
            float used = 0;
            for (size_t i = 0; i < n; ++i) {
                const float w = widths[i];
                const float add = shown.empty() ? w : gap + w;
                if (!shown.empty() && used + add > avail) {
                    break;
                }
                shown.push_back(static_cast<int>(i));
                used += add;
            }
            if (!std::ranges::contains(shown, sel)) {
                const float sw = widths[static_cast<size_t>(sel)];
                while (!shown.empty() && used + gap + sw > avail) {
                    const float last_w = widths[static_cast<size_t>(shown.back())];
                    used -= shown.size() > 1 ? gap + last_w : last_w;
                    shown.pop_back();
                }
                used += shown.empty() ? sw : gap + sw;
                shown.push_back(sel);
            }
        }

        float sel_x = 0, sel_w = 0, cur_x = 0;
        for (size_t k = 0; k < shown.size(); ++k) {
            const size_t idx = static_cast<size_t>(shown[k]);
            const float w = shown.size() == 1 ? std::min(widths[idx], avail) : widths[idx];
            if (shown[k] == sel) {
                sel_x = cur_x;
                sel_w = w;
            }
            cur_x += w + gap;
        }
        const bool has_more = overflow && shown.size() < n;
        const float more_x = has_more ? std::max(r.x, std::min(r.x + std::max(0.f, cur_x - gap) + more_gap, r.right() - more_w)) : r.right();
        const float tabs_right = has_more ? more_x : r.right();
        const Rect hit_bounds{r.x, r.y, std::max(0.f, tabs_right - r.x), r.h};

        // The indicator springs within the bar, so it stays under its tab while the bar itself moves. Its leading edge
        // sets off first and the trailing one follows, so it stretches towards the new tab and contracts as it lands.
        const float to0 = sel_x, to1 = sel_x + sel_w;
        const bool rightwards = to0 > spring_value(sub_id(id, 1), to0);
        const float x0 = spring(sub_id(id, 1), to0, rightwards ? 380 : 220), x1 = spring(sub_id(id, 2), to1, rightwards ? 220 : 380);
        const float max_x = std::max(0.f, tabs_right - r.x);
        const float c0 = std::clamp(x0, 0.f, max_x), c1 = std::clamp(x1, c0, max_x);
        float x = r.x;
        for (size_t k = 0; k < shown.size(); ++k) {
            const size_t idx = static_cast<size_t>(shown[k]);
            const float raw_w = widths[idx];
            const float w = shown.size() == 1 ? std::min(raw_w, avail) : raw_w;
            const Rect c{x, r.y, w, r.h};
            auto it = interact(sub_id(id, 0x100 + idx), intersect(c.inset(-gap / 2, 0), hit_bounds));
            if (it.hovered) {
                cursor = wl::Cursor::pointer;
            }
            if (it.clicked && selected != static_cast<int>(idx)) {
                selected = static_cast<int>(idx), changed = true;
            }
            const float hot = anim_zero(sub_id(id, 0x100 + idx), it.hovered ? 1 : 0, 120);
            const float on = anim(sub_id(id, 0x200 + idx), static_cast<int>(idx) == selected ? 1.f : 0.f, pace::quick);
            const Color fg = t.text_dim.mix(t.text, std::max(on, hot * 0.6f));
            const TextStyle fg_st{.size = st.size, .color = fg, .features = st.features};
            if (w + 0.5f < raw_w) {
                p_->text_in(c, labels[idx], fg_st);
            } else {
                p_->text_in_shaped(c, labels[idx], *shaped[idx], fg_st);
            }
            x += w + gap;
        }
        if (c1 > c0) {
            p_->rect({r.x + c0, r.bottom() - 2, c1 - c0, 2}, t.accent, 1);
        }

        if (has_more) {
            const Rect more_r{more_x, r.y + (r.h - more_w) / 2, more_w, more_w};
            if (icon_button(sub_id(id, 0x300), more_r, "ellipsis", 16, false, tr("More"))) {
                std::vector<MenuItem> items;
                items.reserve(n - shown.size());
                for (size_t i = 0; i < n; ++i) {
                    if (std::ranges::contains(shown, static_cast<int>(i))) {
                        continue;
                    }
                    items.push_back({
                        .label = std::string(labels[i]),
                        .action =
                            [this, id, idx = static_cast<int>(i)] {
                                tabs_picked_id_ = id;
                                tabs_picked_idx_ = idx;
                                redraw_ = true;
                            },
                    });
                }
                open_menu(more_r.x, more_r.bottom() + 4, std::move(items));
            }
        }
        return changed;
    }

    bool Ui::toggle(Id id, Rect r, bool &on) {
        const Theme &t = *theme_;
        auto it = interact(id, r);
        if (it.hovered) {
            cursor = wl::Cursor::pointer;
        }
        if (it.clicked) {
            on = !on;
        }
        const float k = std::clamp(spring(id, on ? 1 : 0, 220, 0.12f), 0.f, 1.f);
        const auto [hot, down] = feel(sub_id(id, 1), it);
        p_->rect(r, t.text.with_alpha(0.16f + 0.06f * hot).mix(t.accent, k), t.round(r.h));
        // The knob stretches while pressed; flip ink cleanly on bright accents (e.g. dark neutral mode).
        float d = r.h - 6, stretch = 4 * down;
        p_->rect({r.x + 3 + (r.w - 6 - d - stretch) * k, r.y + 3, d + stretch, d}, white.mix(t.on_accent(), k), t.round(d));
        return it.clicked;
    }

    bool Ui::segmented(Id id, Rect r, std::span<const std::string_view> labels, int &selected, bool proportional) {
        if (labels.empty()) {
            return false;
        }
        const Theme &t = *theme_;
        p_->rect(r, t.text.with_alpha(t.dark ? 0.07f : 0.055f), t.round(r.h));
        const float shown = anim(sub_id(id, 2), selected >= 0 ? 1 : 0, 150);

        std::array<float, 16> widths{};
        std::array<float, 16> offsets{};
        const size_t n = labels.size();
        const float eq_w = r.w / static_cast<float>(n);
        const bool use_prop = proportional && n <= widths.size();
        if (use_prop) {
            const TextStyle measure_st = t.style(type::label, {}, text::medium);
            float sum = 0.f;
            for (size_t i = 0; i < n; ++i) {
                widths[i] = std::ceil(p_->measure(labels[i], measure_st)) + 24.f;
                sum += widths[i];
            }
            const float scale = sum > 0.f ? r.w / sum : 1.f;
            float cx = 0.f;
            for (size_t i = 0; i < n; ++i) {
                offsets[i] = cx;
                widths[i] = i + 1 == n ? std::max(0.f, r.w - cx) : widths[i] * scale;
                cx += widths[i];
            }
        }
        auto seg_x = [&](size_t i) {
            return use_prop ? offsets[i] : eq_w * static_cast<float>(i);
        };
        auto seg_w = [&](size_t i) {
            return use_prop ? widths[i] : eq_w;
        };

        if (shown > 0) {
            const size_t cur = static_cast<size_t>(std::clamp(selected, 0, static_cast<int>(n) - 1));
            float tx = 0.f, tw = eq_w;
            if (use_prop) {
                tx = r.x + spring(sub_id(id, 1), seg_x(cur), 260);
                tw = spring(sub_id(id, 3), seg_w(cur), 260);
            } else {
                tx = r.x + eq_w * spring(sub_id(id, 1), static_cast<float>(cur), 260);
            }
            const Rect thumb = Rect{tx, r.y, tw, r.h}.inset(3);
            p_->rect(thumb, (t.dark ? t.elevated.mix(t.text, 0.2f) : t.surface).with_alpha(shown), t.round(thumb.h));
        }
        bool changed = false;
        for (size_t i = 0; i < n; ++i) {
            const Rect cell{r.x + seg_x(i), r.y, seg_w(i), r.h};
            const Id cid = sub_id(id, 0x100 + i);
            auto it = interact(cid, cell);
            if (it.hovered) {
                cursor = wl::Cursor::pointer;
            }
            if (it.clicked && selected != static_cast<int>(i)) {
                selected = static_cast<int>(i), changed = true;
            }
            const float hot = anim_zero(cid, it.hovered ? 1 : 0, 120);
            const bool on = selected == static_cast<int>(i);
            const float on_k = anim(sub_id(id, 0x200 + i), on ? 1.f : 0.f, pace::quick);
            label(cell, labels[i], t.style(type::label, t.text_dim.mix(t.text, std::max(on_k, 0.5f * hot)), on ? text::medium : 0), Align::center);
        }
        return changed;
    }

    void Ui::spinner(Rect r, Color color, float thickness) {
        const Rect vis = intersect(r, clip());
        if (vis.w <= 0.f || vis.h <= 0.f || color.a * p_->alpha() <= 1.f / 512.f) {
            return;
        }
        constexpr float tau = 2 * std::numbers::pi_v<float>;
        const double time = theme_->motion > 0 ? now : 0;
        float start = static_cast<float>(std::fmod(time * 1.3, 1.0)) * tau;
        float sweep = tau * (0.18f + 0.16f * static_cast<float>(std::sin(time * 2.4)));
        p_->arc(r, thickness, start, sweep + 0.6f, color);
        animating_ |= theme_->motion > 0;
    }

    void Ui::skeleton(Rect r, float radius) {
        const Rect vis = intersect(r, clip());
        if (vis.w <= 0.f || vis.h <= 0.f || p_->alpha() <= 1.f / 512.f) {
            return;
        }
        const Theme &t = *theme_;
        if (t.motion <= 0.f) {
            p_->rect(r, t.text.with_alpha(t.dark ? 0.075f : 0.06f), radius);
            return;
        }
        constexpr float dx = 0.9396926f, dy = 0.3420201f; // ~20° sheen sweeping across the window
        constexpr double cycle = 1.6;
        constexpr float sweep = 0.78f;
        const float span = std::max(1.f, width * dx + height * dy);
        const float half_w = std::clamp(span * 0.18f, 120.f, 280.f);
        const double period = cycle * static_cast<double>(t.motion);
        double phase = std::fmod(now, period) / period;
        if (phase < 0.0) {
            phase += 1.0;
        }
        const float at = -half_w + (span + 2.f * half_w) * std::min(1.f, static_cast<float>(phase) / sweep);
        const Color base = t.text.with_alpha(t.dark ? 0.055f : 0.07f);
        const Color peak = t.text.with_alpha(t.dark ? 0.115f : 0.02f);
        p_->shimmer(r, base, peak, radius, {dx, dy, at, half_w});
        animating_ = true;
    }

    void Ui::label(Rect r, std::string_view s, const TextStyle &style, Align align) {
        p_->text_in(r, s, style, align);
    }

} // namespace lyren::ui
