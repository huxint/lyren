#include "app/view/side_panel.hpp"

#include <algorithm>
#include <cmath>
#include <span>

#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"

// The panel beside the page and the stage: the play queue, or the comments.
namespace lyren {

    using ui::Rect;
    namespace type = ui::type;
    namespace pace = ui::pace;

    namespace {
        uint64_t queue_signature(std::span<const Track> songs) {
            uint64_t h = 0xcbf29ce484222325ull ^ songs.size();
            auto mix = [&](const Track &track) {
                h = (h ^ static_cast<uint64_t>(track.source)) * 0x100000001b3ull;
                for (unsigned char c : track.id) {
                    h = (h ^ c) * 0x100000001b3ull;
                }
                h = (h ^ 0xffu) * 0x100000001b3ull;
            };
            if (!songs.empty()) {
                mix(songs.front());
                mix(songs[songs.size() / 2]);
                mix(songs.back());
            }
            return h;
        }
    } // namespace

    float SidePanel::width(Kind kind, float window_w) {
        const float base = kind == Kind::queue ? 336.f : kind == Kind::comments ? 408.f : 0.f;
        return base > 0.f ? std::min(base, std::max(260.f, std::round(window_w * 0.44f))) : 0.f;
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
        if (slot.w <= 8.5f) {
            return;
        }
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const float edge_a = smooth01((slot.w - 8.f) / 36.f);
        Fade edge(p, edge_a);
        ui::Enabled reachable(ui, panel_ != Kind::none && edge_a >= 0.5f, 1.f);
        // On the stage the panel is a pane of glass over the cover, standing clear of the player below it.
        const Rect frame{slot.x + 8, slot.y, slot.w - 8, slot.h - std::round(4 * stage)};
        p.rect(frame, t.surface, std::min(t.radius_l(), frame.w * 0.5f), t.surface_edge(1.1f), 1);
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
            content(panel_from_, {frame.x, frame.y, width(panel_from_, ui.width) - 8, frame.h});
        }
        {
            Fade fade(p, in);
            content(panel_last_, {frame.x + (1 - in) * 16, frame.y, width(panel_last_, ui.width) - 8, frame.h});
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
        const ui::Id scroll = ui.id("queue-scroll");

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
                const auto smode = playback_.sleep_mode();
                std::string sleep_label;
                if (smode == Playback::SleepMode::after_track) {
                    sleep_label = std::string(lyren::tr("Sleep timer: after current song"));
                } else if (smode == Playback::SleepMode::timed) {
                    sleep_label = lyren::trf("Sleep timer: {}", std::string_view(mmss(playback_.sleep_remaining_seconds())));
                } else {
                    sleep_label = std::string(lyren::tr("Sleep timer"));
                }
                menu.push_back({"clock", std::move(sleep_label), [this, &ui] {
                                    shell_.dialogs.sleep_timer(ui);
                                }});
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
            drag_from_ = drag_slot_ = settle_idx_ = -1;
            dragging_ = false;
            drag_lift_ = {};
            drag_vel_ = 0;
            row_motion_.clear();
            queue_sig_ = 0;
            last_current_ = -1;
            current_gliding_ = false;
            return empty(ui, view, "list-music", lyren::tr("Nothing queued"), lyren::tr("Songs you play line up here"));
        }
        const int count = static_cast<int>(songs.size());
        const double prev_frame = std::exchange(queue_last_frame_, ui.now);
        const bool first_frame = prev_frame <= 0;
        const float dt = first_frame ? 0.f : std::clamp(static_cast<float>(ui.now - prev_frame), 0.f, 0.05f);
        const uint64_t sig = queue_signature(songs);
        const bool reset_motion = queue_sig_ != sig;
        if (reset_motion) {
            drag_from_ = drag_slot_ = settle_idx_ = -1;
            dragging_ = false;
            drag_lift_ = {};
            drag_vel_ = 0;
            row_motion_.clear();
            queue_sig_ = sig;
        }
        if (drag_from_ >= count) {
            drag_from_ = drag_slot_ = -1;
            dragging_ = false;
        }

        float off = ui.begin_scroll(scroll, view, static_cast<float>(songs.size()) * row_h);
        int remove = -1, jump = -1;
        bool just_moved = false;

        auto visual_slot = [&](int i) {
            if (!dragging_ || drag_from_ < 0 || drag_slot_ < 0) {
                return i;
            }
            if (i == drag_from_) {
                return drag_slot_;
            }
            if (drag_from_ < drag_slot_ && i > drag_from_ && i <= drag_slot_) {
                return i - 1;
            }
            if (drag_slot_ < drag_from_ && i >= drag_slot_ && i < drag_from_) {
                return i + 1;
            }
            return i;
        };
        auto motion = [&](int i) -> RowMotion & {
            auto pos = std::ranges::lower_bound(row_motion_, i, {}, &RowMotion::index);
            if (pos == row_motion_.end() || pos->index != i) {
                const float y = static_cast<float>(visual_slot(i)) * row_h;
                pos = row_motion_.insert(pos, {.y = {y, 0}, .held_y = y, .index = i});
            }
            return *pos;
        };

        if (drag_from_ >= 0) {
            if (ui.input().left_down) {
                if (!dragging_ && std::abs(ui.input().y - drag_press_y_) > 5.f) {
                    dragging_ = true;
                    settle_idx_ = -1;
                    drag_slot_ = drag_from_;
                    drag_y_ = motion(drag_from_).y.value;
                    drag_last_y_ = drag_y_;
                    drag_vel_ = 0;
                }
                if (dragging_) {
                    ui.cursor = wl::Cursor::grabbing;
                    const float max_off = std::max(0.f, static_cast<float>(count) * row_h - view.h);
                    constexpr float edge = 44.f;
                    float scroll_delta = 0;
                    if (ui.input().y < view.y + edge && off > 0.f) {
                        const float k = std::clamp((view.y + edge - ui.input().y) / edge, 0.f, 1.f);
                        scroll_delta = -(160.f + 560.f * k * k) * dt;
                    } else if (ui.input().y > view.bottom() - edge && off < max_off) {
                        const float k = std::clamp((ui.input().y - (view.bottom() - edge)) / edge, 0.f, 1.f);
                        scroll_delta = (160.f + 560.f * k * k) * dt;
                    }
                    if (scroll_delta != 0) {
                        const float next_off = std::clamp(off + scroll_delta, 0.f, max_off);
                        if (std::abs(next_off - off) > 0.01f) {
                            ui.scroll_to(scroll, next_off, false);
                            off = next_off;
                            ui.keep_animating();
                        }
                    }
                    const float min_y = std::max(0.f, off);
                    const float max_y = std::max(min_y, std::min(off + view.h - row_h, static_cast<float>(count - 1) * row_h));
                    const float raw_y = ui.input().y - view.y + off - drag_grab_y_;
                    drag_y_ = std::clamp(raw_y, min_y, max_y);
                    if (dt > 1e-4f) {
                        const float inst_vel = std::clamp((drag_y_ - drag_last_y_) / dt, -1800.f, 1800.f);
                        drag_vel_ = std::lerp(drag_vel_, inst_vel, 1.f - std::exp(-14.f * dt));
                    }
                    drag_last_y_ = drag_y_;

                    const int prev_slot = drag_slot_;
                    drag_slot_ = std::clamp(static_cast<int>(std::floor((drag_y_ + row_h * 0.5f) / row_h)), 0, count - 1);
                    if (drag_slot_ != prev_slot && t.motion > 0) {
                        const int lo = std::min(prev_slot, drag_slot_);
                        const int hi = std::max(prev_slot, drag_slot_);
                        for (auto &rm : row_motion_) {
                            if (rm.index == drag_from_) {
                                continue;
                            }
                            const int s = visual_slot(rm.index);
                            if (s >= lo && s <= hi) {
                                const int dist = std::abs(s - drag_slot_);
                                rm.delay_until = ui.now + 0.016 * std::min(dist, 4) * t.motion;
                            }
                        }
                    }
                }
            } else {
                if (dragging_ && drag_slot_ >= 0 && drag_slot_ < count) {
                    const int from = drag_from_, to = drag_slot_;
                    motion(from) = {.y = {drag_y_, std::clamp(drag_vel_ * 0.2f, -360.f, 360.f)}, .held_y = drag_y_, .index = from};
                    if (from != to) {
                        for (auto &rm : row_motion_) {
                            rm.index = visual_slot(rm.index);
                        }
                        std::ranges::sort(row_motion_, {}, &RowMotion::index);
                        playback_.move(from, to);
                        queue_sig_ = queue_signature(playback_.queue());
                        just_moved = true;
                    }
                    settle_idx_ = to;
                }
                drag_from_ = drag_slot_ = -1;
                dragging_ = false;
                drag_vel_ = 0;
            }
        }

        const auto &live_songs = playback_.queue();
        const int live_current = playback_.active_index();
        const int live_count = static_cast<int>(live_songs.size());
        const int first = std::max(0, static_cast<int>(off / row_h) - 1);
        const int last = std::min(live_count - 1, static_cast<int>((off + view.h) / row_h) + 1);

        bool animating = false;
        const float lift_target = dragging_ ? 1.f : 0.f;
        if (t.motion == 0 || first_frame) {
            drag_lift_ = {lift_target, 0};
        } else {
            if (dt > 0) {
                drag_lift_.advance(lift_target, dt, (dragging_ ? 0.16f : 0.22f) * t.motion);
            }
            if (std::abs(drag_lift_.value - lift_target) < 0.005f && std::abs(drag_lift_.velocity) < 0.05f) {
                drag_lift_ = {lift_target, 0};
            } else {
                animating = true;
            }
        }
        const float lift = std::clamp(static_cast<float>(drag_lift_.value), 0.f, 1.f);
        const float speed_k = dragging_ ? std::clamp(std::abs(drag_vel_) / 900.f, 0.f, 1.f) : 0.f;

        const int sim_first = std::max(0, first - 6);
        const int sim_last = std::min(live_count - 1, last + 6);
        auto sync_rows = [&] {
            std::erase_if(row_motion_, [&](const RowMotion &rm) {
                return (rm.index < sim_first || rm.index > sim_last) && rm.index != drag_from_ && rm.index != settle_idx_ && rm.index != live_current;
            });
            if (row_motion_.empty()) {
                row_motion_.reserve(static_cast<size_t>(std::max(0, sim_last - sim_first + 1)));
            }
            for (int i = sim_first; i <= sim_last; ++i) {
                motion(i);
            }
            if (live_current >= 0) {
                motion(live_current);
            }
        };
        if (!row_motion_.empty()) {
            sync_rows();
        }
        for (auto &rm : row_motion_) {
            const int i = rm.index;
            const float ty = static_cast<float>(visual_slot(i)) * row_h;
            if (dragging_ && i == drag_from_) {
                rm.y = {drag_y_, 0};
                rm.x = {0, 0};
                rm.held_y = drag_y_;
                rm.delay_until = 0;
                continue;
            }
            if (t.motion == 0 || first_frame) {
                rm.y = {ty, 0};
                rm.x = {0, 0};
                rm.held_y = ty;
                rm.delay_until = 0;
                continue;
            }
            const float dist = dragging_ ? (rm.y.value - drag_y_) / row_h : 0.f;
            const float abs_d = std::abs(dist);
            const float y_resp = (dragging_ ? std::clamp(0.17f + 0.022f * abs_d, 0.17f, 0.28f) : 0.22f) * t.motion;
            if (dt > 0) {
                if (ui.now < rm.delay_until) {
                    rm.y.advance(rm.held_y, dt, y_resp);
                    animating = true;
                } else {
                    rm.y.advance(ty, dt, y_resp);
                    rm.held_y = ty;
                }
            }
            if (ui.now >= rm.delay_until) {
                if (std::abs(rm.y.value - ty) < 0.25f && std::abs(rm.y.velocity) < 4.f) {
                    rm.y = {ty, 0};
                } else {
                    animating = true;
                }
            }
            // Subtle Gaussian wave sweeps alongside the dragged row as it moves up and down the queue.
            const float bell = dragging_ ? std::exp(-0.22f * dist * dist) : 0.f;
            const float tx = dragging_ ? (4.f + 4.5f * speed_k) * bell * lift : 0.f;
            const float x_resp = (dragging_ ? 0.16f : 0.22f) * t.motion;
            if (dt > 0) {
                rm.x.advance(tx, dt, x_resp);
            }
            if (std::abs(rm.x.value - tx) < 0.05f && std::abs(rm.x.velocity) < 1.f) {
                rm.x = {tx, 0};
            } else {
                animating = true;
            }
        }
        if (settle_idx_ >= live_count ||
            (!dragging_ && lift <= 0.001f && settle_idx_ >= 0 && std::abs(motion(settle_idx_).y.value - static_cast<float>(settle_idx_) * row_h) < 0.5f)) {
            settle_idx_ = -1;
        }
        if (drag_from_ < 0 && settle_idx_ < 0 && !animating) {
            row_motion_.clear();
        }
        if (dragging_) {
            if (std::abs(drag_vel_) > 8.f) {
                animating = true;
            } else {
                drag_vel_ = 0;
            }
        }

        // At rest the row index gives its exact position without keeping any per-song state.
        auto position = [&](int i) {
            if (row_motion_.empty()) {
                return std::pair{0.f, static_cast<float>(i) * row_h};
            }
            const auto &rm = motion(i);
            return std::pair{static_cast<float>(rm.x.value), static_cast<float>(rm.y.value)};
        };
        // One highlight glides on song changes and rides directly with its row while reordering.
        const float lit = ui.anim(ui.id("queue-lit"), live_current >= 0 ? 1 : 0, pace::steady);
        if (live_current >= 0 && live_current < live_count) {
            const float cur_ty = position(live_current).second;
            if (last_current_ < 0 || last_current_ >= live_count || t.motion == 0 || first_frame || reset_motion) {
                current_y_ = {cur_ty, 0};
                current_gliding_ = false;
            } else if (live_current != last_current_ && !just_moved) {
                current_gliding_ = true;
            }
            if (current_gliding_) {
                if (dt > 0) {
                    current_y_.advance(cur_ty, dt, 0.26f * t.motion);
                }
                if (std::abs(current_y_.value - cur_ty) < 0.25f && std::abs(current_y_.velocity) < 4.f) {
                    current_y_ = {cur_ty, 0};
                    current_gliding_ = false;
                } else {
                    animating = true;
                }
            } else {
                current_y_ = {cur_ty, 0};
            }
        } else {
            current_gliding_ = false;
        }
        last_current_ = live_current;

        const int elevated = dragging_ ? drag_from_ : (settle_idx_ >= 0 && lift > 0.001f ? settle_idx_ : -1);
        if (lit > 0 && live_current >= 0 && live_current < live_count && live_current != elevated) {
            const float cur_x = position(live_current).first;
            p.rect({view.x + cur_x + 2, view.y + static_cast<float>(current_y_.value) - off + 2, view.w - cur_x - 4, row_h - 4}, t.accent.with_alpha(0.12f * lit), t.radius_s());
        }

        auto draw_row = [&](int i, float row_lift, bool interactive) {
            const Track &track = live_songs[static_cast<size_t>(i)];
            const auto [x, y] = position(i);
            const float x_off = row_lift > 0.001f ? 0.f : x;
            const Rect row{view.x + x_off, view.y + y - off, view.w - x_off, row_h};
            if (row.bottom() < view.y - row_h || row.y > view.bottom() + row_h) {
                return;
            }
            ui.push_id(ui.id(static_cast<uint64_t>(i)));
            const ui::Id row_id = ui.id("row"), remove_id = ui.id("remove");
            const bool on = i == live_current;
            // Held, the row stops counting as hovered, so the button has to keep itself alive until its release lands.
            const bool pointed = interactive && !dragging_ && (ui.hovering(row) || ui.is_active(row_id) || ui.is_active(remove_id));
            const float hot = ui.anim_zero(row_id, pointed ? 1 : 0, pace::quick);
            const float on_k = ui.anim_zero(ui::sub_id(row_id, 1), on ? 1.f : 0.f, pace::steady);
            if (row_lift > 0.001f) {
                p.shadow({row.x + 2, row.y + 2 + 4 * row_lift, row.w - 4, row.h - 4}, t.radius_s(), 14 * row_lift, t.shadow.with_alpha(0.32f * row_lift));
                p.rect(row.inset(2), t.elevated.with_alpha(0.96f * row_lift), t.radius_s(), t.line(0.6f * row_lift), 1);
                if (on && lit > 0) {
                    p.rect(row.inset(2), t.accent.with_alpha(0.11f * lit), t.radius_s());
                }
            } else if (hot > 0 && on_k < 1.f) {
                p.rect(row.inset(2), t.fill(hot * (1.f - on_k)), t.radius_s());
            }
            const Rect thumb{row.x + 10, row.y + 9, 36, 36};
            cover(ui, thumb, track.cover, t.radius_s());
            const float text_w = std::max(0.f, row.w - 58 - (pointed || hot > 0.01f || on || on_k > 0.01f ? 44 : 12));
            p.text(row.x + 58, row.y + 23, track.title, t.style(type::label, t.text.mix(t.accent, on_k), on ? text::medium : 0), text_w);
            p.text(row.x + 58, row.y + 41, track.artist, t.style(type::caption, t.text_dim), text_w);
            if (hot > 0.01f) {
                Fade fade(p, hot);
                ui::Enabled reachable(ui, pointed, 1.f);
                if (ui.icon_button(remove_id, {row.right() - 38, row.y + 13, 28, 28}, "x", 14, false, lyren::tr("Remove"))) {
                    remove = i;
                }
            }
            if (on_k > 0.01f && hot < 0.99f) {
                Fade fade(p, on_k * (1.f - hot));
                live_equalizer(ui, ui.id("playing"), {row.right() - 31, row.y + 20, 14, 14}, t.accent);
            }
            if (interactive) {
                const auto row_it = ui.interact(row_id, row);
                if (row_it.hovered && !dragging_) {
                    ui.cursor = wl::Cursor::pointer;
                }
                if (row_it.pressed && !row_it.double_clicked && live_count > 1) {
                    drag_from_ = i;
                    drag_press_y_ = ui.input().y;
                    drag_grab_y_ = std::clamp(ui.input().y - row.y, 0.f, row_h);
                    dragging_ = false;
                }
                if (row_it.double_clicked) {
                    drag_from_ = drag_slot_ = -1;
                    dragging_ = false;
                    jump = i;
                } else if (row_it.right_clicked) {
                    drag_from_ = drag_slot_ = -1;
                    dragging_ = false;
                    shell_.tracks.menu(ui, row_it.px, row_it.py, live_songs, i, true);
                }
            }
            ui.pop_id();
        };

        ui.push_id(ui.id("queue-rows"));
        for (int i = sim_first; i <= sim_last; ++i) {
            if (i != elevated) {
                draw_row(i, 0.f, true);
            }
        }
        if (elevated >= 0 && elevated < live_count) {
            draw_row(elevated, lift, !dragging_);
        }
        ui.pop_id();

        if (animating) {
            ui.keep_animating();
        }
        if (off > 0.5f && t.surface.a > 0.9f) {
            const float g = std::clamp(off / 16.f, 0.f, 1.f);
            p.gradient({view.x, view.y, view.w, 12}, t.surface.with_alpha(0.9f * g), t.surface.with_alpha(0));
        }
        ui.end_scroll();
        if (row_motion_.empty() && (drag_from_ >= 0 || remove >= 0)) {
            sync_rows();
        }
        if (remove >= 0) {
            std::erase_if(row_motion_, [&](const RowMotion &rm) {
                return rm.index == remove;
            });
            for (auto &rm : row_motion_) {
                if (rm.index > remove) {
                    --rm.index;
                }
            }
            if (settle_idx_ == remove) {
                settle_idx_ = -1;
            } else if (settle_idx_ > remove) {
                --settle_idx_;
            }
            auto snap = playback_.snapshot();
            playback_.remove(remove);
            queue_sig_ = queue_signature(playback_.queue());
            ui.toast(std::string(lyren::tr("Removed from queue")), "list-minus", false, std::string(lyren::tr("Undo")), [this, snap = std::move(snap)]() mutable {
                playback_.restore(std::move(snap));
            });
        } else if (jump >= 0) {
            playback_.jump(jump);
        }
    }

} // namespace lyren
