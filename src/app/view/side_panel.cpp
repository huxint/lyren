#include "app/view/side_panel.hpp"

#include <algorithm>
#include <cmath>

#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"

// The panel beside the page and the stage: the play queue, or the comments.
namespace lyren {

    using ui::Rect;
    namespace type = ui::type;
    namespace pace = ui::pace;

    float SidePanel::width(Kind kind) {
        return kind == Kind::queue ? 336 : kind == Kind::comments ? 408 : 0;
    }

    void SidePanel::show(Kind kind) {
        if (kind == panel_) {
            return;
        }
        if (panel_ != Kind::none && kind != Kind::none) {
            panel_from_ = panel_, panel_time_ = env_.now();
        }
        panel_ = kind;
        if (kind != Kind::none) {
            panel_last_ = kind;
        }
        env_.redraw();
    }

    void SidePanel::draw(ui::Ui &ui, Rect slot, float stage) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        // On the stage the panel is a pane of glass over the cover, standing clear of the player below it.
        const Rect frame{slot.x + 8, slot.y, slot.w - 8, slot.h - std::round(4 * stage)};
        p.rect(frame, t.surface, t.radius_l());
        ui.push_clip(frame);
        auto content = [&](Kind kind, Rect r) {
            if (kind == Kind::queue) {
                queue(ui, r);
            } else {
                shell_.comments_view.draw(ui, r);
            }
        };
        // Switching between the two: the old one fades out as the new one comes in from the right.
        const float in = ui.progress(panel_time_, pace::glide);
        if (in < 1 && panel_from_ != Kind::none && panel_from_ != panel_last_) {
            Fade out(p, std::max(0.f, 1 - in * 2.5f));
            ui::Enabled inert(ui, false, 1);
            content(panel_from_, {frame.x, frame.y, width(panel_from_) - 8, frame.h});
        }
        {
            Fade fade(p, in);
            content(panel_last_, {frame.x + (1 - in) * 16, frame.y, width(panel_last_) - 8, frame.h});
        }
        ui.pop_clip();
    }

    void SidePanel::queue(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto &songs = playback_.queue();
        const int current = playback_.index();

        const auto title = t.style(type::heading, t.text, text::semibold);
        const float title_w = p.measure(lyren::tr("Queue"), title);
        ui.label({r.x + 20, r.y + 16, title_w + 1, 28}, lyren::tr("Queue"), title);
        constexpr float row_h = 54;
        const Rect view{r.x + 8, r.y + 58, r.w - 16, r.h - 66};
        const ui::Id scroll = ui.id("queue");

        float right = r.right() - 14;
        if (ui.icon_button(ui.id("queue-close"), {right - 30, r.y + 15, 30, 30}, "x", 16, false, lyren::tr("Close"))) {
            shell_.panel.show(Kind::none);
            return;
        }
        right -= 34;

        if (!songs.empty()) {
            ui.label({r.x + 28 + title_w, r.y + 17, 48, 28}, int_text(songs.size()), t.style(type::label, t.faint(), text::tabular_nums));
            const Rect more_r{right - 30, r.y + 15, 30, 30};
            if (ui.icon_button(ui.id("queue-more"), more_r, "ellipsis", 16, false, lyren::tr("More"))) {
                std::vector<ui::MenuItem> menu;
                menu.push_back({"folder-plus", std::string(lyren::tr("Save queue as playlist")), [this, &ui] {
                                    const auto &queued = playback_.queue();
                                    if (queued.empty()) {
                                        return;
                                    }
                                    shell_.dialogs.pick_playlist(ui, queued);
                                }});
                if (current >= 0 && songs.size() > 1) {
                    menu.push_back({"list-minus", std::string(lyren::tr("Keep only current")), [this, &ui] {
                                        auto snap = playback_.snapshot();
                                        playback_.keep_only_current();
                                        ui.toast(std::string(lyren::tr("Kept current song")), "list-minus", false, std::string(lyren::tr("Undo")),
                                                 [this, snap = std::move(snap)]() mutable {
                                                     playback_.restore(std::move(snap));
                                                 });
                                    }});
                }
                menu.push_back({});
                menu.push_back({"trash", std::string(lyren::tr("Clear")),
                                [this, &ui] {
                                    auto snap = playback_.snapshot();
                                    playback_.clear();
                                    ui.toast(std::string(lyren::tr("Queue cleared")), "trash", false, std::string(lyren::tr("Undo")), [this, snap = std::move(snap)]() mutable {
                                        playback_.restore(std::move(snap));
                                    });
                                },
                                true});
                ui.open_menu(more_r.x, more_r.bottom() + 6, std::move(menu));
            }
            right -= 34;

            // Surface the locate action only when the playing track has scrolled out of view.
            const float cur_off = ui.scroll_offset(scroll);
            const float cur_top = static_cast<float>(current) * row_h;
            const bool offscreen = current >= 0 && view.h > row_h && (cur_top + row_h * 0.5f < cur_off || cur_top + row_h * 0.5f > cur_off + view.h);
            if (const float loc_a = ui.anim(ui.id("queue-loc-a"), offscreen ? 1.f : 0.f, pace::steady); loc_a > 0.01f) {
                Fade fade(p, loc_a);
                ui::Enabled reachable(ui, offscreen, 1);
                if (ui.icon_button(ui.id("queue-locate"), {right - 30, r.y + 15, 30, 30}, "locate", 15, false, lyren::tr("Locate current song"))) {
                    ui.scroll_to(scroll, std::max(0.f, cur_top - (view.h - row_h) / 2), true);
                }
            }
        }
        p.rect({r.x + 20, r.y + 52, r.w - 40, 1}, t.line());
        if (songs.empty()) {
            drag_from_ = drag_target_ = -1;
            dragging_ = false;
            return empty(ui, view, "list-music", lyren::tr("Nothing queued"), lyren::tr("Songs you play line up here"));
        }
        const int count = static_cast<int>(songs.size());
        if (drag_from_ >= count) {
            drag_from_ = drag_target_ = -1;
            dragging_ = false;
        }
        const float off = ui.begin_scroll(scroll, view, static_cast<float>(songs.size()) * row_h);
        int remove = -1, jump = -1;
        std::optional<std::pair<int, int>> move_op;

        if (drag_from_ >= 0) {
            if (ui.input().left_down) {
                if (!dragging_ && std::abs(ui.input().y - drag_press_y_) > 5.f) {
                    dragging_ = true;
                }
                if (dragging_) {
                    ui.cursor = wl::Cursor::grabbing;
                    const float rel_y = ui.input().y - view.y + off;
                    drag_target_ = std::clamp(static_cast<int>(std::floor(rel_y / row_h + 0.5f)), 0, count);
                    if (ui.input().y < view.y + 28.f) {
                        ui.scroll_to(scroll, std::max(0.f, off - 6.f));
                        ui.keep_animating();
                    } else if (ui.input().y > view.bottom() - 28.f) {
                        ui.scroll_to(scroll, off + 6.f);
                        ui.keep_animating();
                    }
                }
            } else {
                if (dragging_ && drag_target_ >= 0) {
                    const int to = drag_target_ > drag_from_ ? drag_target_ - 1 : drag_target_;
                    if (to != drag_from_ && to >= 0 && to < count) {
                        move_op = {drag_from_, to};
                    }
                }
                drag_from_ = drag_target_ = -1;
                dragging_ = false;
            }
        }

        // One highlight glides to the playing row.
        const float lit = ui.anim(ui.id("queue-lit"), current >= 0 ? 1 : 0, pace::steady);
        if (lit > 0) {
            const float y = ui.spring(ui.id("queue-current"), static_cast<float>(std::max(current, 0)) * row_h, 260);
            p.rect({view.x + 2, view.y + y - off + 2, view.w - 4, row_h - 4}, t.accent.with_alpha(0.12f * lit), t.radius_s());
        }
        ui.push_id(ui.id("queue-rows"));
        const int first = static_cast<int>(off / row_h), last = static_cast<int>((off + view.h) / row_h) + 1;
        for (int i = first; i <= last && i < count; ++i) {
            const Track &track = songs[static_cast<size_t>(i)];
            const Rect row{view.x, view.y + static_cast<float>(i) * row_h - off, view.w, row_h};
            ui.push_id(ui.id(static_cast<uint64_t>(i)));
            const ui::Id row_id = ui.id("row"), remove_id = ui.id("remove");
            const bool is_source = dragging_ && i == drag_from_;
            // Held, the row stops counting as hovered, so the button has to keep itself alive until its release lands.
            const bool pointed = !dragging_ && (ui.hovering(row) || ui.is_active(row_id) || ui.is_active(remove_id)), on = i == current;
            const float hot = ui.anim(row_id, pointed ? 1 : 0, pace::quick);
            Fade row_fade(p, is_source ? 0.35f : 1.f);
            if (!on && hot > 0) {
                p.rect(row.inset(2), t.fill(hot), t.radius_s());
            }
            const Rect thumb{row.x + 10, row.y + 9, 36, 36};
            cover(ui, thumb, track.cover, t.radius_s());
            const float text_w = row.w - 58 - (pointed || on ? 44 : 12);
            p.text(row.x + 58, row.y + 23, track.title, t.style(type::label, on ? t.accent : t.text, on ? text::medium : 0), text_w);
            p.text(row.x + 58, row.y + 41, track.artist, t.style(type::caption, t.text_dim), text_w);
            if (pointed) {
                if (ui.icon_button(remove_id, {row.right() - 38, row.y + 13, 28, 28}, "x", 14, false, lyren::tr("Remove"))) {
                    remove = i;
                }
            } else if (on) {
                ui.equalizer(ui.id("playing"), {row.right() - 31, row.y + 20, 14, 14}, t.accent, playback_.playing());
            }
            const auto row_it = ui.interact(row_id, row);
            if (row_it.hovered && !dragging_) {
                ui.cursor = wl::Cursor::pointer;
            }
            if (row_it.pressed && !row_it.double_clicked && count > 1) {
                drag_from_ = i;
                drag_press_y_ = ui.input().y;
                dragging_ = false;
            }
            if (row_it.double_clicked) {
                drag_from_ = drag_target_ = -1;
                dragging_ = false;
                jump = i;
            } else if (row_it.right_clicked) {
                drag_from_ = drag_target_ = -1;
                dragging_ = false;
                shell_.tracks.menu(ui, row_it.px, row_it.py, songs, i, true);
            }
            ui.pop_id();
        }
        ui.pop_id();

        if (dragging_ && drag_from_ >= 0 && drag_from_ < count && drag_target_ >= 0) {
            const float iy = view.y + static_cast<float>(drag_target_) * row_h - off;
            if (iy >= view.y - 2 && iy <= view.bottom() + 2) {
                p.rect({view.x + 8, iy - 1, view.w - 16, 2}, t.accent, 1);
                p.rect({view.x + 6, iy - 3.5f, 7, 7}, t.accent, 3.5f);
            }
            const Track &ghost = songs[static_cast<size_t>(drag_from_)];
            const Rect gr{view.x + 4, std::clamp(ui.input().y - row_h / 2, view.y, view.bottom() - row_h), view.w - 8, row_h};
            p.shadow({gr.x, gr.y + 4, gr.w, gr.h}, t.radius_s(), 14, t.shadow.with_alpha(0.55f));
            p.rect(gr, t.elevated.with_alpha(0.95f), t.radius_s(), t.accent.with_alpha(0.45f), 1);
            cover(ui, {gr.x + 8, gr.y + 9, 36, 36}, ghost.cover, t.radius_s());
            p.text(gr.x + 54, gr.y + 23, ghost.title, t.style(type::label, t.text, text::medium), gr.w - 66);
            p.text(gr.x + 54, gr.y + 41, ghost.artist, t.style(type::caption, t.text_dim), gr.w - 66);
        }

        if (off > 0.5f && t.surface.a > 0.9f) {
            p.gradient({view.x, view.y, view.w, 12}, t.surface.with_alpha(0.9f), t.surface.with_alpha(0));
        }
        ui.end_scroll();
        if (move_op) {
            playback_.move(move_op->first, move_op->second);
        } else if (remove >= 0) {
            playback_.remove(remove);
        } else if (jump >= 0) {
            playback_.jump(jump);
        }
    }

} // namespace lyren
