#include "app/view/mini_player.hpp"

#include <linux/input-event-codes.h>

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

    MiniPlayer::MiniPlayer(Shell &shell, const SavedState &saved)
    : Part(shell),
      x_(saved.mini_x),
      y_(saved.mini_y),
      snap_(saved.mini_snap),
      pinned_(saved.mini_pinned) {}

    void MiniPlayer::set_pinned(bool on) {
        if (pinned_ == on) {
            return;
        }
        pinned_ = on;
        dragging_ = false;
        shell_.changed();
        if (shell_.window.set_mini_pinned) {
            shell_.window.set_mini_pinned(on);
        }
        env_.redraw();
    }

    void MiniPlayer::save(SavedStateView &to) const {
        to.mini_x = x_;
        to.mini_y = y_;
        to.mini_snap = snap_;
        to.mini_pinned = pinned_;
    }

    ui::Rect MiniPlayer::draw_overlay(ui::Ui &ui, float surface_w, float surface_h) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const float cw = static_cast<float>(width), ch = static_cast<float>(height);

        if (dragging_) {
            if (!ui.input().left_down) {
                dragging_ = false;
                shell_.changed();
            } else {
                x_ = ui.input().x - grab_x_;
                y_ = ui.input().y - grab_y_;
                ui.cursor = wl::Cursor::grabbing;
            }
        }
        x_ = desktop_axis(x_, cw, surface_w, snap_.x, dragging_);
        y_ = desktop_axis(y_, ch, surface_h, snap_.y, dragging_);
        const Rect card{std::round(x_), std::round(y_), cw, ch};

        const float radius = t.radius_l();
        const float guide_a = ui.anim(ui.id("mini-snap-guides"), dragging_ && (snap_.x != DesktopAnchor::none || snap_.y != DesktopAnchor::none) ? 1.f : 0.f, 140);
        if (guide_a > 0.f) {
            const auto color = t.accent.with_alpha(guide_a * 0.45f);
            auto coord = [](DesktopAnchor anchor, float extent) {
                return anchor == DesktopAnchor::start ? desktop_edge : anchor == DesktopAnchor::center ? extent / 2 : extent - desktop_edge;
            };
            if (snap_.x != DesktopAnchor::none) {
                p.rect({coord(snap_.x, surface_w) - 0.5f, desktop_edge, 1, surface_h - 2 * desktop_edge}, color);
            }
            if (snap_.y != DesktopAnchor::none) {
                p.rect({desktop_edge, coord(snap_.y, surface_h) - 0.5f, surface_w - 2 * desktop_edge, 1}, color);
            }
            p.rect(card.inset(-3), {}, radius + 3, color.with_alpha(guide_a * 0.3f), 1);
        }

        ui.window_radius = radius;
        p.shadow(card, radius, 22, t.shadow, true);
        p.rect(card, t.bg, radius, t.surface_edge(1.1f), 1);

        draw(ui, card);

        for (auto &a : ui.input().actions) {
            if (a.button != BTN_LEFT) {
                continue;
            }
            if (!a.press) {
                if (dragging_) {
                    dragging_ = false;
                    shell_.changed();
                }
                continue;
            }
            if (!a.consumed && card.contains(a.x, a.y)) {
                a.consumed = true;
                if (a.double_click) {
                    dragging_ = false;
                    shell_.set_mini(false);
                } else if (ui.input().left_down) {
                    dragging_ = true;
                    grab_x_ = a.x - card.x;
                    grab_y_ = a.y - card.y;
                    ui.cursor = wl::Cursor::grabbing;
                }
            }
        }
        return dragging_ ? Rect{0, 0, surface_w, surface_h} : card;
    }

    void MiniPlayer::draw(ui::Ui &ui, Rect area) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Track *track = playback_.current();
        const auto clock = playback_.timeline();
        const double duration = clock.duration(), position = playback_.position();
        const double song_time = clock.to_song(position);

        constexpr float pad_x = 14.f, pad_y = 12.f, art_sz = 54.f;
        const Rect inner = area.inset(pad_x, pad_y);

        // Top row: cover, title/artist/current lyric, and compact window buttons.
        const Rect art{inner.x, inner.y, art_sz, art_sz};
        const float art_r = std::min(t.radius, ui.window_radius > 0.f ? std::max(4.f, ui.window_radius - 9.f) : t.radius_s());
        if (track) {
            const ui::Id art_id = ui.id("mini-cover");
            const auto it = ui.interact(art_id, art);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
                if (!it.held) {
                    ui.tooltip(art_id, art, lyren::tr("Now playing"));
                }
            }
            const float ahot = ui.anim_zero(art_id, it.hovered ? 1.f : 0.f, pace::quick);
            cover(ui, art, track->cover, art_r, "music");
            if (ahot > 0.01f) {
                p.rect(art, ui::Color{0, 0, 0, 0.4f * ahot}, art_r);
                p.icon("chevron-up", ui::center(art, 18, 18), white.with_alpha(ahot));
            }
            if (it.clicked) {
                shell_.set_mini(false);
                shell_.stage.show(true);
            }
        } else {
            p.rect(art, t.fill(1.4f), art_r);
            p.icon("music", ui::center(art, 20, 20), t.faint());
        }

        float right = inner.right();
        if (shell_.window.close) {
            const Rect close_r{right - 24, inner.y - 2, 24, 24};
            if (ui.icon_button(ui.id("mini-close"), close_r, "x", 15, false, lyren::tr("Close"))) {
                shell_.window.close();
            }
            right = close_r.x - 4;
        }
        {
            const Rect exp_r{right - 24, inner.y - 2, 24, 24};
            if (ui.icon_button(ui.id("mini-expand"), exp_r, "maximize", 14, false, lyren::tr("Exit mini player"))) {
                shell_.set_mini(false);
            }
            right = exp_r.x - 4;
        }
        if (shell_.window.can_pin_mini) {
            const Rect pin_r{right - 24, inner.y - 2, 24, 24};
            if (ui.icon_button(ui.id("mini-pin"), pin_r, pinned_ ? "pin" : "pin-off", 14, pinned_, lyren::tr(pinned_ ? "Unpin" : "Always on top"))) {
                set_pinned(!pinned_);
            }
            right = pin_r.x - 4;
        }
        right -= 4;

        const float tx = art.right() + 12;
        const float tw = std::max(0.f, right - tx);
        if (track) {
            ui.label({tx, art.y + 1, tw, 21}, track->title, t.style(type::lead, t.text, text::semibold));
            const float sub_w = std::max(0.f, inner.right() - tx);
            ui.label({tx, art.y + 22, sub_w, 17}, track->artist, t.style(type::caption, t.text_dim));
            const LyricLine *line = playback_.line_at(*track, song_time + lyric_lead);
            const std::string_view next_l = line ? std::string_view(line->text) : std::string_view{};
            if (next_l != lyric_cur_) {
                lyric_prev_ = std::move(lyric_cur_);
                lyric_cur_.assign(next_l);
                lyric_since_ = ui.now;
            }
            const float lk = ui.progress(lyric_since_, 260.f, ui::ease::standard);
            const Rect lyr_box{tx, art.y + 39, sub_w, 16};
            if (lk < 1.f || !lyric_cur_.empty()) {
                ui.push_clip({lyr_box.x, lyr_box.y - 2, lyr_box.w, lyr_box.h + 4});
                if (lk < 1.f && !lyric_prev_.empty()) {
                    Fade out_f(p, 1.f - lk);
                    ui.label({lyr_box.x, lyr_box.y - 4.f * lk, lyr_box.w, lyr_box.h}, lyric_prev_, t.style(type::micro, t.faint()));
                }
                if (!lyric_cur_.empty()) {
                    Fade in_f(p, lk);
                    ui.label({lyr_box.x, lyr_box.y + 4.f * (1.f - lk), lyr_box.w, lyr_box.h}, lyric_cur_, t.style(type::micro, t.faint()));
                }
                ui.pop_clip();
            }
        } else {
            lyric_cur_.clear();
            lyric_prev_.clear();
            ui.label({tx, art.y, tw, art.h}, lyren::tr("Nothing playing"), t.style(type::label, t.text_dim));
        }

        // Middle progress strip with inline elapsed/total timestamps and drag-to-seek.
        const Rect prog_row{inner.x, art.bottom() + 8, inner.w, 16};
        const double song = seek_bar(ui, ui.id("mini-progress"), prog_row, seek_);
        if (playback_.playing() && duration > 0) {
            const auto &lines = playback_.lyrics();
            const auto next = static_cast<size_t>(lyric_at(lines, song + lyric_lead) + 1);
            if (next < lines.size()) {
                ui.wake(ui.now + std::max(playback_.wall_seconds(lines[next].time - lyric_lead - song), 0.05));
            }
        }

        // Bottom control row: mode & like on left, transport centered, desktop lyrics & volume on right.
        const Rect ctrl{inner.x, prog_row.bottom() + 4, inner.w, std::max(32.f, inner.bottom() - prog_row.bottom() - 4)};
        const float mid_y = ctrl.y + ctrl.h / 2;
        const float cx = std::round(ctrl.x + ctrl.w / 2);

        static constexpr std::array<std::string_view, 3> mode_icons{"repeat", "repeat-1", "shuffle"}, mode_names{"Repeat all", "Repeat one", "Shuffle"};
        const auto mode = static_cast<size_t>(playback_.mode());
        if (ui.icon_button(ui.id("mini-mode"), {ctrl.x, mid_y - 14, 28, 28}, mode_icons[mode], 15, playback_.mode() != PlayMode::list, lyren::tr(mode_names[mode]))) {
            const size_t next = (mode + 1) % mode_icons.size();
            playback_.set_mode(static_cast<PlayMode>(next));
        }
        if (track) {
            heart(ui, ui.id("mini-like"), {ctrl.x + 32, mid_y - 14, 28, 28}, *track, 15);
        }

        {
            ui::Enabled live(ui, track != nullptr);
            if (ui.icon_button(ui.id("mini-prev"), {cx - 56, mid_y - 15, 30, 30}, "skip-back-fill", 16, false, lyren::tr("Previous"))) {
                playback_.skip(-1);
            }
            if (play_morph_button(ui, ui.id("mini-play"), {cx - 17, mid_y - 17, 34, 34}, playback_.playing(), 14, false, playback_.waiting())) {
                playback_.toggle();
            }
            if (ui.icon_button(ui.id("mini-next"), {cx + 26, mid_y - 15, 30, 30}, "skip-forward-fill", 16, false, lyren::tr("Next"))) {
                playback_.skip(1);
            }
        }

        const Rect vol_r{ctrl.right() - 28, mid_y - 14, 28, 28};
        const float vol = playback_.volume();
        const bool silent = vol == 0;
        if (ui.icon_button(ui.id("mini-mute"), vol_r, silent ? "volume-x" : vol < 0.5f ? "volume-1" : "volume-2", 16, false, lyren::tr(silent ? "Unmute" : "Mute"))) {
            playback_.toggle_mute();
        }
        if (auto &wheel = ui.input().scroll_y; wheel != 0 && ui.hovering(vol_r)) {
            playback_.set_volume(playback_.volume() - wheel / 48 * 0.05f);
            wheel = 0;
            ui.redraw();
        }
        const Rect lyr_r{vol_r.x - 32, mid_y - 14, 28, 28};
        if (ui.icon_button(ui.id("mini-lyrics"), lyr_r, "captions", 16, shell_.desktop.enabled(), lyren::tr("Desktop lyrics"))) {
            shell_.desktop.set_enabled(!shell_.desktop.enabled());
        }
    }

} // namespace lyren
