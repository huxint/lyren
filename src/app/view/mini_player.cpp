#include "app/view/mini_player.hpp"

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

    void MiniPlayer::draw(ui::Ui &ui, Rect area) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Track *track = playback_.current();

        constexpr float pad_x = 14.f, pad_y = 12.f, art_sz = 54.f;
        const Rect inner = area.inset(pad_x, pad_y);

        // Top row: cover, title/artist/current lyric, and compact window buttons.
        const Rect art{inner.x, inner.y, art_sz, art_sz};
        if (track) {
            const ui::Id art_id = ui.id("mini-cover");
            const auto it = ui.interact(art_id, art);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
                if (!it.held) {
                    ui.tooltip(art_id, art, lyren::tr("Now playing"));
                }
            }
            cover(ui, art, track->cover, t.radius, "music");
            if (it.clicked) {
                shell_.set_mini(false);
                shell_.stage.show(true);
            }
        } else {
            p.rect(art, t.fill(1.4f), t.radius);
            p.icon("music", ui::center(art, 20, 20), t.faint());
        }

        float right = inner.right();
        if (shell_.window.close) {
            const Rect close_r{right - 26, inner.y - 2, 26, 26};
            if (ui.icon_button(ui.id("mini-close"), close_r, "x", 15, false, lyren::tr("Close"))) {
                shell_.window.close();
            }
            right = close_r.x - 4;
        }
        {
            const Rect exp_r{right - 26, inner.y - 2, 26, 26};
            if (ui.icon_button(ui.id("mini-expand"), exp_r, "maximize", 14, false, lyren::tr("Exit mini player"))) {
                shell_.set_mini(false);
            }
            right = exp_r.x - 8;
        }

        const float tx = art.right() + 12;
        const float tw = std::max(0.f, right - tx);
        if (track) {
            ui.label({tx, art.y + 1, tw, 21}, track->title, t.style(type::lead, t.text, text::semibold));
            const float sub_w = std::max(0.f, inner.right() - tx);
            ui.label({tx, art.y + 22, sub_w, 17}, track->artist, t.style(type::caption, t.text_dim));
            if (const LyricLine *line = playback_.line_at(*track, playback_.song_time()); line && !line->text.empty()) {
                ui.label({tx, art.y + 39, sub_w, 16}, line->text, t.style(type::micro, t.faint()));
            }
        } else {
            ui.label({tx, art.y, tw, art.h}, lyren::tr("Nothing playing"), t.style(type::label, t.text_dim));
        }

        // Middle progress strip with inline elapsed/total timestamps and drag-to-seek.
        const Rect prog_row{inner.x, art.bottom() + 8, inner.w, 16};
        const auto clock = playback_.timeline();
        const double duration = clock.duration(), position = playback_.position();
        const bool seekable = track != nullptr && duration > 0;
        const auto whole = mmss(duration);
        const auto time_st = t.style(type::micro, t.faint(), text::tabular_nums);
        const float clock_w = std::ceil(std::max(p.measure(whole, time_st), p.measure("0:00", time_st))) + 2;
        Rect bar = prog_row;
        const Rect elapsed_r = ui::cut_left(bar, clock_w);
        const Rect total_r = ui::cut_right(bar, clock_w);
        bar = bar.inset(8, 0);

        const auto [from, to] = clock.playable_span();
        const ui::Id prog_id = ui.id("mini-progress");
        ui::Interaction pit;
        {
            ui::Enabled possible(ui, seekable, 1);
            pit = ui.interact(prog_id, bar);
        }
        const float pointer = bar.w > 0 ? (ui.input().x - bar.x) / bar.w : 0.f;
        if (pit.pressed && pointer >= from && pointer <= to) {
            dragging_ = true;
        }
        if (dragging_ && (pit.pressed || pit.held)) {
            drag_v_ = std::clamp(pointer, from, to);
        }
        const bool released = dragging_ && !ui.is_active(prog_id);
        if (released) {
            dragging_ = false;
            playback_.seek(drag_v_ * duration);
        }
        const bool reaching = pit.hovered || pit.held;
        if (reaching) {
            ui.cursor = wl::Cursor::pointer;
        }
        const float hot = ui.anim(ui.id("mini-prog-hot"), reaching ? 1.f : 0.f, pace::quick);
        const bool held = dragging_ || released;
        const float value = held ? drag_v_ : clock.progress(position);
        const float track_h = 2.5f + 1.f * hot;
        const float cy = bar.y + bar.h / 2;
        p.rect({bar.x, cy - track_h / 2, bar.w, track_h}, t.text.with_alpha(0.15f), track_h / 2);
        const float fill_x = bar.x + bar.w * from;
        const float fill_w = std::clamp(bar.w * (value - from), 0.f, bar.w * (to - from));
        if (fill_w > 0) {
            p.rect({fill_x, cy - track_h / 2, fill_w, track_h}, t.accent, track_h / 2);
        }
        if (seekable && hot > 0.01f) {
            const float dot = 6.f + 2.f * hot;
            p.rect({fill_x + fill_w - dot / 2, cy - dot / 2, dot, dot}, t.accent.mix(white, 0.5f * hot), dot / 2);
        }
        const double song = held ? drag_v_ * duration : clock.to_song(position);
        ui.label(elapsed_r, mmss(song), time_st);
        ui.label(total_r, whole, time_st, Align::right);
        if (playback_.playing() && duration > 0) {
            double next_wake = std::min(duration / std::max(bar.w, 1.f), 1 - std::fmod(song, 1.0));
            if (const auto &lines = playback_.lyrics(); !lines.empty()) {
                const int cur = lyric_at(lines, song);
                if (cur + 1 < static_cast<int>(lines.size())) {
                    const double until_line = lines[static_cast<size_t>(cur + 1)].time - song;
                    if (until_line > 0.01) {
                        next_wake = std::min(next_wake, until_line);
                    }
                }
            }
            ui.wake(ui.now + std::max(playback_.wall_seconds(next_wake), 0.05));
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
