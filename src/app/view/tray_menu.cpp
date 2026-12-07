#include "app/view/tray_menu.hpp"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <array>
#include <cmath>

#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"

namespace lyren {

    using ui::Align;
    using ui::Rect;
    namespace type = ui::type;
    namespace pace = ui::pace;

    void TrayMenu::open(float anchor_x, float anchor_y, bool has_anchor, double now) {
        anchor_x_ = anchor_x;
        anchor_y_ = anchor_y;
        has_anchor_ = has_anchor;
        opened_at_ = now;
        closed_at_ = -1.0;
        dismissed_ = false;
        seek_.dragging = false;
        card_ = {};
    }

    TrayMenu::Action TrayMenu::draw(ui::Ui &ui, float w, float h) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Track *track = playback_.current();
        const bool show_progress = track != nullptr;

        constexpr float pad = 12.f, art_sz = 48.f, transport_h = 36.f, foot_h = 30.f;
        const float cw = std::round(260.f * std::clamp(t.font_size / 14.f, 1.f, 1.25f));
        const float inner_w = cw - pad * 2;
        const float ch = pad + art_sz + (show_progress ? 8.f + 16.f + 8.f : 10.f) + transport_h + 10.f + 1.f + 8.f + foot_h + 10.f;

        // Place beside/above/below the tray icon while staying cleanly inside the output bounds.
        constexpr float edge = 12.f, gap = 14.f;
        const float max_x = std::max(edge, w - cw - edge);
        const float max_y = std::max(edge, h - ch - edge);
        bool open_above = true;
        float cx = max_x, cy = std::clamp(h - ch - 56.f, edge, max_y);
        if (has_anchor_) {
            const bool mid_y = anchor_y_ > h * 0.2f && anchor_y_ < h * 0.8f;
            if (anchor_x_ < 64.f && mid_y) {
                cx = std::clamp(anchor_x_ + gap, edge, max_x);
                cy = std::clamp(anchor_y_ - ch * 0.5f, edge, max_y);
                open_above = false;
            } else if (anchor_x_ > w - 64.f && mid_y) {
                cx = std::clamp(anchor_x_ - cw - gap, edge, max_x);
                cy = std::clamp(anchor_y_ - ch * 0.5f, edge, max_y);
                open_above = false;
            } else {
                open_above = anchor_y_ > h * 0.5f;
                cx = std::clamp(anchor_x_ - cw * 0.5f, edge, max_x);
                cy = std::clamp(open_above ? anchor_y_ - ch - gap : anchor_y_ + gap, edge, max_y);
            }
        }
        cx = std::round(cx);
        cy = std::round(cy);
        card_ = {cx, cy, cw, ch};

        const bool closing = closed_at_ >= 0.0;
        const float open_k = ui.progress(opened_at_, pace::steady);
        const float close_k = closing ? ui.progress(closed_at_, 110.f, ui::ease::exit) : 0.f;
        if (closing && close_k >= 1.f) {
            dismissed_ = true;
            return Action::none;
        }
        const float vis = std::clamp(open_k * (1.f - close_k), 0.f, 1.f);
        const Rect card{cx, cy + (open_above ? 8.f : -8.f) * (1.f - vis), cw, ch};
        const float card_r = t.radius + 4.f;

        Fade fade(p, vis);
        ui::Enabled reachable(ui, !closing, 1.f);
        p.shadow({card.x, card.y + 8, card.w, card.h}, card_r, 28, t.shadow.with_alpha(t.shadow.a * 0.88f));
        p.rect(card, t.elevated, card_r, t.surface_edge(1.45f), 1);

        Action result = Action::none;
        float y = card.y + pad;

        // 1. Now Playing header (clicking opens/focuses Lyren).
        {
            const Rect hdr{card.x + pad, y, inner_w, art_sz};
            const Rect hdr_bg = hdr.inset(-4.f, -4.f);
            const ui::Id hdr_id = ui.id("tray-header");
            const auto hit = ui.interact(hdr_id, hdr_bg);
            if (hit.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            if (const float hot = ui.anim(hdr_id, hit.hovered ? 1.f : 0.f, pace::snap); hot > 0) {
                p.rect(hdr_bg, t.fill(1.05f).with_alpha(hot), t.radius_s() + 2.f);
            }
            if (hit.clicked) {
                result = Action::show_window;
            }

            const Rect art{hdr.x, hdr.y, art_sz, art_sz};
            const float art_r = t.radius_s() + 2.f;
            if (track) {
                cover(ui, art, track->cover, art_r, "music");
                p.rect(art, {}, art_r, t.surface_edge(1.1f), 1);
            } else {
                p.rect(art, t.fill(1.35f), art_r);
                p.icon("lyren", ui::center(art, 20, 20), t.accent.with_alpha(0.82f));
            }

            const float tx = art.right() + 12.f;
            const float tw = std::max(0.f, hdr.right() - tx);
            if (track) {
                const std::string_view sub = !track->artist.empty() ? std::string_view(track->artist) : std::string_view(track->album);
                if (!sub.empty()) {
                    ui.label({tx, hdr.y + 5.f, tw, 20.f}, track->title, t.style(type::body, t.text, text::semibold));
                    ui.label({tx, hdr.y + 26.f, tw, 17.f}, sub, t.style(type::caption, t.text_dim));
                } else {
                    ui.label({tx, hdr.y, tw, hdr.h}, track->title, t.style(type::body, t.text, text::semibold));
                }
            } else {
                ui.label({tx, hdr.y + 5.f, tw, 20.f}, "Lyren", t.style(type::body, t.text, text::semibold));
                ui.label({tx, hdr.y + 26.f, tw, 17.f}, tr("Nothing playing"), t.style(type::caption, t.text_dim));
            }
            y += art_sz;
        }

        // 2. Interactive playback progress strip (shown when a track is loaded).
        if (show_progress) {
            y += 8.f;
            seek_bar(ui, ui.id("tray-progress"), {card.x + pad, y, inner_w, 16.f}, seek_);
            y += 16.f + 8.f;
        } else {
            seek_.dragging = false;
            y += 10.f;
        }

        // 3. Symmetrical transport bar: Mode | Prev  Play/Pause  Next | Like.
        {
            const float mid_x = std::round(card.x + card.w * 0.5f);
            const float mid_y = y + transport_h * 0.5f;
            static constexpr std::array<std::string_view, 3> mode_icons{"repeat", "repeat-1", "shuffle"};
            static constexpr std::array<std::string_view, 3> mode_names{"Repeat all", "Repeat one", "Shuffle"};
            const auto mode = static_cast<size_t>(playback_.mode());
            if (ui.icon_button(ui.id("tray-mode"), {card.x + pad, mid_y - 15.f, 30.f, 30.f}, mode_icons[mode], 15, playback_.mode() != PlayMode::list, tr(mode_names[mode]))) {
                playback_.set_mode(static_cast<PlayMode>((mode + 1) % mode_icons.size()));
            }

            const size_t qn = playback_.queue().size();
            const bool can_prev = qn > 1;
            const bool can_next = qn > 1 || (track && playback_.radio(track->source));
            {
                ui::Enabled prev_en(ui, can_prev);
                if (ui.icon_button(ui.id("tray-prev"), {mid_x - 58.f, mid_y - 15.f, 30.f, 30.f}, "skip-back-fill", 16, false, tr("Previous"))) {
                    playback_.skip(-1);
                }
            }
            {
                ui::Enabled play_en(ui, track != nullptr);
                if (play_morph_button(ui, ui.id("tray-play"), {mid_x - 18.f, mid_y - 18.f, 36.f, 36.f}, playback_.playing(), 14, false, playback_.waiting())) {
                    playback_.toggle();
                }
            }
            {
                ui::Enabled next_en(ui, can_next);
                if (ui.icon_button(ui.id("tray-next"), {mid_x + 28.f, mid_y - 15.f, 30.f, 30.f}, "skip-forward-fill", 16, false, tr("Next"))) {
                    playback_.skip(1);
                }
            }
            if (track) {
                heart(ui, ui.id("tray-like"), {card.right() - pad - 30.f, mid_y - 15.f, 30.f, 30.f}, *track, 16);
            }
            y += transport_h + 10.f;
        }

        // Hairline divider.
        p.rect({card.x + pad, y, inner_w, 1.f}, t.line());
        y += 1.f + 8.f;

        // 4. Compact footer bar: icon-only Desktop lyrics & Mini player toggles on left, Quit on right.
        {
            const float rad = t.radius_s() + 2.f;
            auto icon_toggle = [&](ui::Id id, Rect r, std::string_view icon, bool active, std::string_view tip) {
                const auto it = ui.interact(id, r);
                if (it.hovered) {
                    ui.cursor = wl::Cursor::pointer;
                }
                const auto [hot, down] = ui.feel(id, it);
                const float on = ui.anim(ui::sub_id(id, 0x5e), active ? 1.f : 0.f, pace::steady);
                const Rect box = r.inset(down * 1.f);
                const ui::Color bg = t.fill(1.3f * hot).mix(t.accent.with_alpha(0.14f + 0.06f * hot), on);
                if (bg.a > 0.005f) {
                    p.rect(box, bg, rad);
                }
                const ui::Color fg = t.text_dim.mix(t.text, hot).mix(t.accent, on);
                p.icon(icon, ui::center(box, 16.f, 16.f), fg);
                if (it.hovered && !it.held) {
                    ui.tooltip(id, r, tip);
                }
                return it.clicked;
            };

            if (icon_toggle(ui.id("tray-lyrics"), {card.x + pad, y, 30.f, foot_h}, "captions", shell_.desktop.enabled(), tr("Desktop lyrics"))) {
                shell_.desktop.set_enabled(!shell_.desktop.enabled());
            }
            if (icon_toggle(ui.id("tray-mini"), {card.x + pad + 36.f, y, 30.f, foot_h}, "mini-player", shell_.mini(), tr("Mini player"))) {
                result = Action::toggle_mini;
            }

            // Right-aligned icon-only Quit button with danger hover tint and tooltip.
            const Rect quit_r{card.right() - pad - 30.f, y, 30.f, foot_h};
            const ui::Id quit_id = ui.id("tray-quit");
            const auto qit = ui.interact(quit_id, quit_r);
            if (qit.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const auto [qhot, qdown] = ui.feel(quit_id, qit);
            const Rect qbox = quit_r.inset(qdown * 1.f);
            if (qhot > 0) {
                p.rect(qbox, t.danger.with_alpha(0.12f * qhot), rad);
            }
            const ui::Color qfg = t.text_dim.mix(t.danger, 0.55f + 0.45f * qhot);
            p.icon("log-out", ui::center(qbox, 16.f, 16.f), qfg);
            if (qit.hovered && !qit.held) {
                ui.tooltip(quit_id, quit_r, tr("Quit"));
            }
            if (qit.clicked) {
                result = Action::quit;
            }
        }

        if (closing) {
            return Action::none;
        }
        // Keyboard shortcuts: Esc dismisses, Space toggles playback.
        for (const auto &k : ui.input().keys) {
            if (k.keysym == XKB_KEY_Escape) {
                return Action::dismiss;
            }
            if (k.keysym == XKB_KEY_space && track && !k.repeat) {
                playback_.toggle();
            }
        }

        // Any pointer press outside the popup card dismisses it.
        if (result == Action::none) {
            for (const auto &a : ui.input().actions) {
                if (a.press && !a.consumed && !card.contains(a.x, a.y)) {
                    return Action::dismiss;
                }
            }
        }
        return result;
    }

} // namespace lyren
