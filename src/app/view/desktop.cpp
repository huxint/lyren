#include "app/view/desktop.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"

namespace lyren {

    using ui::Rect;
    using ui::TextStyle;
    namespace ease = ui::ease;

    namespace {
        constexpr float toolbar_height = 40, tau = 2 * std::numbers::pi_v<float>;

        Rect desktop_bounds(Rect panel, float width, float height, DesktopSnap &snap, bool dragging) {
            panel.x = desktop_axis(panel.x, panel.w, width, snap.x, dragging);
            panel.y = desktop_axis(panel.y, panel.h, height, snap.y, dragging);
            return panel;
        }

        void desktop_guides(ui::Ui &ui, Rect panel, DesktopSnap snap, bool dragging) {
            const float visible = ui.anim(ui.id("desktop-snap-guides"), dragging && (snap.x != DesktopAnchor::none || snap.y != DesktopAnchor::none) ? 1 : 0, 140);
            if (visible <= 0) {
                return;
            }
            auto &p = ui.painter();
            const auto color = ui.theme().accent.with_alpha(visible * 0.45f);
            auto coordinate = [](DesktopAnchor anchor, float extent) {
                return anchor == DesktopAnchor::start ? desktop_edge : anchor == DesktopAnchor::center ? extent / 2 : extent - desktop_edge;
            };
            if (snap.x != DesktopAnchor::none) {
                p.rect({coordinate(snap.x, ui.width) - 0.5f, desktop_edge, 1, ui.height - 2 * desktop_edge}, color);
            }
            if (snap.y != DesktopAnchor::none) {
                p.rect({desktop_edge, coordinate(snap.y, ui.height) - 0.5f, ui.width - 2 * desktop_edge, 1}, color);
            }
            p.rect(panel.inset(-3), {}, 16, color.with_alpha(visible * 0.3f), 1);
        }

        float reveal(float value, float from, float to) {
            return smooth01((value - from) / (to - from));
        }

        // Circular icon button drawn on the dark overlay (island card and floating toolbar).
        bool overlay_button(ui::Ui &ui, std::string_view name, Rect rect, std::string_view icon, float icon_size, bool primary = false, bool on = false, float scale = 1.f) {
            auto &p = ui.painter();
            const auto id = ui.id(name);
            const auto it = ui.interact(id, rect);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const auto [hot, down] = ui.feel(id, it);
            const float on_k = ui.anim(ui::sub_id(id, 0x5a), on ? 1.f : 0.f, ui::pace::steady);
            const Rect face = rect.inset(down * 1.5f * scale);
            const ui::Color bg = primary ? white.with_alpha(0.95f) : white.with_alpha(0.16f * on_k + (scale < 1.f ? 0.10f : 0.12f) * hot);
            p.rect(face, bg, face.h / 2);
            if (scale != 1.f) {
                p.set_zoom(scale, face.x + face.w / 2, face.y + face.h / 2);
            }
            p.icon(icon, ui::center(face, icon_size, icon_size), primary ? ink : white.with_alpha(std::lerp(0.72f + 0.28f * hot, 1.f, on_k)));
            if (scale != 1.f) {
                p.set_zoom(1);
            }
            return it.clicked;
        }
    } // namespace

    DesktopLyrics::DesktopLyrics(Shell &shell, const SavedState &saved)
    : Part(shell),
      enabled_(saved.lyrics_enabled),
      is_island_(saved.lyrics_island),
      floating_{.x = saved.lyrics_x, .bottom = saved.lyrics_bottom, .snap = saved.lyrics_snap, .locked = saved.lyrics_locked},
      island_{.x = saved.island_x, .y = saved.island_y, .snap = saved.island_snap} {}

    void DesktopLyrics::save(SavedStateView &to) const {
        to.lyrics_x = floating_.x, to.lyrics_bottom = floating_.bottom;
        to.island_x = island_.x, to.island_y = island_.y;
        to.lyrics_snap = floating_.snap, to.island_snap = island_.snap;
        to.lyrics_locked = floating_.locked;
        to.lyrics_enabled = enabled_, to.lyrics_island = is_island_;
    }

    bool DesktopLyrics::visible() const {
        if (!enabled_) {
            return false;
        }
        if (is_island_ || !env_.config.desktop_lyrics.auto_hide) {
            return true;
        }
        if (floating_.visible) {
            return true;
        }
        return playback_.playing() && !playback_.lyrics().empty();
    }

    void DesktopLyrics::set_enabled(bool enabled) {
        const bool was = enabled_;
        enabled_ = enabled;
        if (enabled_) {
            overlay_closing_ = false;
        } else {
            overlay_closing_ = was && overlay_alpha_ > 0.005f;
            floating_.visible = false;
            floating_.dragging = false;
            island_.moving = false;
        }
        shell_.changed();
        shell_.desktop_changed();
    }

    void DesktopLyrics::set_island(bool island) {
        if (is_island_ != island) {
            is_island_ = island;
            floating_.locked = floating_.dragging = island_.moving = false;
            shell_.changed();
            shell_.desktop_changed();
        }
    }

    float DesktopLyrics::show_line(ui::Ui &ui, LineChange &c, std::string_view text, bool timed, std::string_view trans) {
        if (text != c.shown.text || timed != c.shown.timed || trans != c.shown.trans) {
            c.prev = std::exchange(c.shown, {std::string(text), {}, std::string(trans), timed});
            c.prev_since = c.since, c.since = ui.now;
        }
        return ui.progress(c.since, 360, ease::standard);
    }

    void DesktopLyrics::handle_scroll_volume(ui::Ui &ui, Rect panel, bool enabled) {
        if (!enabled || !ui.pointing(panel)) {
            return;
        }
        float &dy = ui.input().scroll_y;
        if (dy == 0) {
            return;
        }
        const float step = ui.input().wheel ? (dy < 0 ? 0.05f : -0.05f) : (-dy * 0.002f);
        playback_.set_volume(playback_.volume() + step);
        dy = 0;
        if (volume_shown_at_ < 0 || ui.now - volume_shown_at_ >= 1.25) {
            volume_first_at_ = ui.now;
        }
        volume_shown_at_ = ui.now;
        ui.redraw();
    }

    void DesktopLyrics::draw_volume_pill(ui::Ui &ui, float center, float y) {
        const double age = ui.now - volume_shown_at_;
        if (age < 0 || age >= 1.25) {
            return;
        }
        const float fade_in = ui.progress(volume_first_at_, 120.f, ease::standard);
        const float fade_out = age < 0.85 ? 1.f : smooth01(static_cast<float>((1.25 - age) / 0.40));
        const float alpha = fade_in * fade_out;
        if (alpha <= 0.01f) {
            return;
        }
        auto &p = ui.painter();
        const float vol = playback_.volume();
        const auto pct = small_format<12>("{}%", static_cast<int>(std::lround(vol * 100.f)));
        const TextStyle st{.size = 12, .color = white.with_alpha(0.95f), .features = text::medium | text::tabular_nums};
        const float w = std::ceil(p.measure(pct, st)) + 38;
        const float px = std::clamp(std::round(center - w / 2), 4.f, std::max(4.f, ui.width - w - 4.f));
        const float py = std::clamp(std::round(y), 4.f, std::max(4.f, ui.height - 30.f));
        const Rect pill{px, py, w, 26};
        Fade fade(p, alpha);
        p.rect(pill, ink.with_alpha(0.86f), 13, white.with_alpha(0.08f), 1);
        const std::string_view icon = vol <= 0.001f ? "volume-x" : vol < 0.5f ? "volume-1" : "volume-2";
        p.icon(icon, {pill.x + 10, pill.y + 6, 14, 14}, white.with_alpha(0.85f));
        ui.label({pill.x + 28, pill.y, pill.w - 36, pill.h}, pct, st);
        if (age < 0.85) {
            ui.wake(volume_shown_at_ + 0.85);
        } else {
            ui.keep_animating();
        }
    }

    void DesktopLyrics::lyric_frames(ui::Ui &ui, int line, bool timed) {
        if (!playback_.playing()) {
            return;
        }
        if (timed) {
            ui.keep_animating();
        } else if (const auto next = static_cast<size_t>(line + 1); next < playback_.lyrics().size()) {
            ui.wake(ui.now + playback_.wall_seconds(playback_.lyrics()[next].time - lyric_lead - playback_.song_time()));
        }
    }

    Rect DesktopLyrics::draw(ui::Ui &ui, float width, float height) {
        const bool closing = overlay_closing_;
        const float alpha = ui.anim_zero(ui.id("desktop-overlay"), closing ? 0.f : 1.f, closing ? 150.f : 200.f, closing ? ease::exit : ease::standard);
        overlay_alpha_ = alpha;
        if (closing && alpha <= 0.005f) {
            overlay_closing_ = false;
            return {};
        }
        if (alpha <= 0.005f) {
            return {};
        }
        Fade fade(ui.painter(), alpha);
        ui::Enabled reachable(ui, !closing, 1.f);
        if (!is_island_) {
            const Rect input = floating(ui, {0, 0, width, height}, true);
            return closing ? Rect{} : input;
        }
        // Move inside a fixed surface so dragging never changes the pointer's coordinate origin.
        if (island_.moving) {
            const float dx = ui.input().x - island_.grab_x, dy = ui.input().y - island_.grab_y;
            island_.dragged = island_.dragged || std::abs(dx) > 3 || std::abs(dy) > 3;
            island_.x = island_.from_x + dx;
            island_.y = island_.from_y + dy;
        }
        const Rect input = island(ui, width / 2 + island_.x, desktop_edge + island_.y, true);
        if (closing) {
            return {};
        }
        // Being dragged, the whole surface takes the pointer, so the island cannot slip out from under it.
        return island_.moving ? Rect{0, 0, width, height} : input;
    }

    Rect DesktopLyrics::island(ui::Ui &ui, float center, float top, bool movable) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        Fade opacity_fade(p, t.lyric_opacity);
        const auto &options = env_.config.desktop_lyrics.island;
        const bool art = options.cover, ring = art && options.progress;
        const Track *track = playback_.current();
        const auto clock = playback_.timeline();
        const double elapsed = playback_.position(), now = clock.to_song(elapsed);
        const int at = lyric_at(playback_.lyrics(), now + lyric_lead);
        const LyricLine *line = at >= 0 ? &playback_.lyrics()[static_cast<size_t>(at)] : nullptr;
        const std::string_view text = line ? std::string_view(line->text) : track ? std::string_view(track->title) : lyren::tr("Nothing playing");
        const std::string_view trans = options.translation && line ? std::string_view(line->translation) : std::string_view{};
        const bool timed = line && !line->words.empty();
        const float change = show_line(ui, island_.line, text, timed, trans);
        const double duration = clock.duration();
        const float done = clock.progress(elapsed);

        // Closed it is a pill: the cover in its progress ring, the line being sung and a level meter. While the pointer
        // rests on it, it opens into a card with the track, the whole line, progress and controls.
        constexpr float pill_h = 40, line_size = 14, open_w = 400, pad = 18;
        const float left = art ? 46.f : 20.f, right = 42;
        const bool lyric_text = line || !track;
        const uint8_t lyric_feat = line ? text::lyrics : 0;
        const float text_w = p.measure(text, {.size = line_size, .features = lyric_feat});
        const float pill_w = ui.spring(ui.id("island-w"), std::clamp(left + text_w + right, 230.f, 460.f), 420, 0.2f);
        const float was = std::clamp(ui.spring_value(ui.id("island-open"), 0), 0.f, 1.f);
        auto &lines = island_.wrapped;
        lines.clear();
        if (lyric_text && (was > 0.001f || t.motion == 0 || ui.pointing({center - pill_w / 2 - 2, top - 2, pill_w + 4, pill_h + 4}))) {
            p.wrap_into(lines, text, 16, open_w - 2 * pad, lyric_feat, true);
        }
        const size_t shown_lines = std::max<size_t>(1, std::min(lines.size(), size_t{2}));
        const bool has_trans = lyric_text && options.translation && (playback_.has_translation() || !trans.empty());
        const float head_h = art ? 52.f : 40.f;
        // Reserve a steady 2-line lyric band when expanded so controls never shift vertically under the pointer.
        const float raw_lines_h = (lyric_text ? 46.f : 23.f) + (has_trans ? 22.f : 0.f);
        const float lines_h = ui.spring(ui.id("island-lines-h"), raw_lines_h, was > 0.01f ? 240.f : 0.f);
        const float open_h = pad + head_h + 14 + lines_h + 16 + 14 + 12 + 40 + 16;
        auto place = [&](float open, bool dragging) {
            if (movable) {
                const float w = std::lerp(pill_w, open_w, open), h = std::lerp(pill_h, open_h, open);
                const Rect bounds = desktop_bounds({center - w / 2, top, w, h}, ui.width, ui.height, island_.snap, dragging);
                center = bounds.x + w / 2, top = bounds.y;
                island_.x = center - ui.width / 2, island_.y = top - desktop_edge;
            }
        };
        place(was, island_.moving);
        const Rect hit{center - std::lerp(pill_w, open_w, was) / 2, top, std::lerp(pill_w, open_w, was), std::lerp(pill_h, open_h, was)};
        // Pressing one of its buttons still counts as pointing at it, so it stays open for the click; a drag does not
        // open the island, it leaves it as it was when the drag started.
        const bool pointed = island_.moving ? was > 0.5f : (ui.pointing(hit.inset(-2)) || island_.seeking);
        // It opens once the pointer rests on it, so passing over it on the way to something else leaves it be, and
        // closes a moment after the pointer leaves, so slipping past its edge does not.
        const float rest = ui.anim(ui.id("island-rest"), pointed ? 1 : 0, pointed ? 220 : 180, ease::linear);
        const bool opened = rest >= 1 || (rest > 0 && was > 0.5f);
        const float k = ui.spring(ui.id("island-open"), opened ? 1 : 0, 480, 0.08f);
        const float open = std::clamp(k, 0.f, 1.f);
        place(k, false);
        const Rect pill{center - pill_w / 2, top, pill_w, pill_h};
        const Rect card{center - open_w / 2, top, open_w, open_h};
        const Rect panel = mix(pill, card, k);
        const float radius = std::lerp(pill_h / 2, 28.f, open);
        if (movable) {
            desktop_guides(ui, panel, island_.snap, island_.moving);
        }
        p.shadow({panel.x, panel.y + 6, panel.w, panel.h}, radius, 22, {0, 0, 0, 0.28f + 0.1f * open});
        p.rect(panel, ink.with_alpha(0.97f), radius);
        p.rect(panel.inset(0.5f), {}, radius, white.with_alpha(0.05f), 1);

        // A press on the cover drags too; it stays a click only while the pointer holds still.
        auto drag_island = [&](const ui::Interaction &it) {
            if (!movable) {
                return;
            }
            const float x = ui.input().x, y = ui.input().y;
            if (it.pressed) {
                island_.moving = true, island_.dragged = false;
                island_.grab_x = x, island_.grab_y = y;
                island_.from_x = island_.x, island_.from_y = island_.y;
            }
            if (!island_.moving) {
                return;
            }
            if (it.held) {
                ui.cursor = wl::Cursor::grabbing;
            } else if (!ui.input().left_down) {
                island_.moving = false;
                if (island_.dragged) {
                    shell_.changed();
                }
            }
        };

        const float closed_a = 1 - reveal(open, 0.08f, 0.68f), open_a = reveal(open, 0.3f, 0.9f);
        const float head_x = art ? card.x + pad + 52 + 14 : card.x + pad, head_w = card.right() - pad - 30 - head_x;
        const float head_y = card.y + pad + (art ? 6.f : 0.f);
        // Details grow out of the pill with the same motion as its frame; their hit areas follow their drawn bounds.
        auto unfold = [&](Rect end) {
            return mix(Rect{center, pill.y + pill_h / 2, 0, 0}, end, open);
        };
        ui.push_clip(panel.inset(1));
        const bool motion_on = t.motion > 0;
        const float live = ui.anim(ui.id("island-live"), playback_.playing() && motion_on ? 1 : 0, 420);
        auto meter = [&](float cx, float cy, float alpha) {
            std::array<float, 4> bands{};
            if (live > 0.f) {
                const auto &lv = playback_.levels(ui.now);
                bands = {
                    lv.band(0),
                    0.38f * lv.band(0) + 0.62f * lv.band(1),
                    0.62f * lv.band(1) + 0.38f * lv.band(2),
                    lv.band(2),
                };
            }
            constexpr std::array<float, 4> rate{1.3f, 1.75f, 1.55f, 1.95f}, phase{0.f, 0.29f, 0.61f, 0.83f}, arch{0.88f, 1.f, 0.96f, 0.84f};
            for (size_t i = 0; i < 4; ++i) {
                float drive = 0.f;
                if (live > 0.f) {
                    const float breath = 0.14f + 0.10f * (0.5f + 0.5f * std::sin(tau * (static_cast<float>(std::fmod(ui.now * rate[i], 1.0)) + phase[i])));
                    const float energy = bands[i];
                    drive = std::clamp(breath * (1.f - 0.65f * energy) + energy * arch[i], 0.f, 1.f);
                }
                const float h = 3.f + 11.5f * live * drive;
                p.rect({cx - 8.75f + 5.f * static_cast<float>(i), cy - h / 2.f, 2.5f, h}, t.accent.with_alpha(alpha), 1.25f);
            }
        };
        if (live >= 1.f && playback_.playing() && motion_on) {
            ui.wake(ui.now + 0.033);
        }

        // The cover travels from the pill into the card's corner, a disc becoming a rounded square.
        if (art) {
            const Rect small = ring ? Rect{pill.x + 8, top + 8, 24, 24} : Rect{pill.x + 7, top + 7, 26, 26};
            const Rect big{card.x + pad, card.y + pad, 52, 52};
            const Rect a = mix(small, big, open);
            const float r = std::lerp(a.w / 2, 12.f, open);
            if (track) {
                cover(ui, a, track->cover, r, "music");
            } else {
                p.rect(a, white.with_alpha(0.08f), r);
                p.icon("music", ui::center(a, a.w * 0.5f, a.w * 0.5f), white.with_alpha(0.6f));
            }
            if (ring && closed_a > 0) {
                Fade fade(p, closed_a);
                const float shown = ui.spring(ui.id("island-progress"), done, 260);
                p.arc(a.inset(-4), 2, 0, tau, white.with_alpha(0.14f));
                p.arc(a.inset(-4), 2, 0, tau * shown, t.accent);
            }
            const ui::Id art_id = ui.id("island-artwork");
            const auto press = ui.interact(art_id, a.inset(-4));
            if (press.hovered && track && open < 0.5f) {
                ui.cursor = wl::Cursor::pointer;
            }
            if (const float ahot = ui.anim_zero(art_id, press.hovered && track && open < 0.5f ? 1.f : 0.f, ui::pace::quick); ahot > 0.01f) {
                p.rect(a, {0, 0, 0, 0.35f * ahot}, r);
                p.icon(playback_.playing() ? "pause-fill" : "play-fill", ui::center(a, 12, 12), white.with_alpha(ahot));
            }
            drag_island(press);
            if (press.clicked && track && open < 0.5f && !island_.dragged) {
                playback_.toggle();
            }
        }

        // The line, sung words bright: in the pill it slides along under the voice when it is too long to fit.
        auto sung = [&](std::string_view value, float x, float baseline, float size, float limit) {
            if (line && timed) {
                const float soft = size * 0.7f;
                p.set_wipe(x + lyric_sung_x(p, *line, value, size, soft, now, lyric_feat), soft, white.with_alpha(0.42f));
            }
            p.text(x, baseline, value, {.size = size, .color = white.with_alpha(0.96f), .features = lyric_feat}, limit);
            p.clear_wipe();
        };
        {
            // The line itself travels into the card. With no lyrics, the track title becomes the heading instead.
            const float avail = pill.w - left - right, size = lyric_text ? 16.f : 15.f;
            const float end_x = lyric_text ? card.x + pad : head_x, end_y = lyric_text ? card.y + pad + head_h + 14 + 17 : head_y + 15;
            const float end_w = lyric_text ? card.w - 2 * pad : head_w;
            // A lyric first drops below the travelling cover, then moves left into the wider line.
            const float across = lyric_text && art ? reveal(open, 0.25f, 1) : open;
            const float x = std::lerp(pill.x + left, end_x, across), baseline = std::lerp(pill.y + 25, end_y, open);
            const float zoom = std::lerp(line_size, size, open) / size;
            const Rect area{x, std::lerp(pill.y, end_y - 20, open), std::lerp(avail, end_w, open), std::lerp(pill_h, lyric_text ? lines_h + 10 : 28.f, open)};
            ui.push_clip(area);
            auto slide = [&](std::string_view value, double since, bool current) {
                const float overflow = p.measure(value, {.size = line_size, .features = lyric_feat}) - avail;
                if (overflow <= 0) {
                    return 0.f;
                }
                float target = 0;
                if (current && line && timed) {
                    target = std::clamp(lyric_sung_x(p, *line, value, line_size, 8, now, lyric_feat) - avail * 0.6f, 0.f, overflow);
                } else if (current && line) {
                    const double from = line->time, to = static_cast<size_t>(at + 1) < playback_.lyrics().size() ? playback_.lyrics()[static_cast<size_t>(at + 1)].time : from + 5;
                    target = overflow * smooth01((static_cast<float>((now + lyric_lead - from) / std::max(to - from, 0.5)) - 0.15f) / 0.6f);
                }
                return ui.spring(ui::sub_id(ui.id("island-slide"), std::bit_cast<uint64_t>(since)), target, 700);
            };
            if (change < 1) {
                Fade old(p, 1 - change);
                const float ox = x - slide(island_.line.prev.text, island_.line.prev_since, false) * (1 - open), oy = baseline - 7 * change;
                p.set_zoom(zoom, ox, oy);
                p.text(ox, oy, island_.line.prev.text, {.size = size, .color = white.with_alpha(0.96f), .features = lyric_feat});
                p.set_zoom(1);
            }
            {
                Fade incoming(p, change);
                const float shift = slide(text, island_.line.since, true) * (1 - open), tx = x - shift, ty = baseline + 7 * (1 - change);
                const float folded = lyric_text && lines.size() > 1 ? reveal(open, 0.2f, 0.85f) : 0;
                if (folded < 1) {
                    Fade single(p, 1 - folded);
                    const float limit = lyric_text ? 1e9f : std::lerp(p.measure(text, {.size = size, .features = lyric_feat}), end_w / zoom, open);
                    p.set_zoom(zoom, tx, ty);
                    sung(text, tx, ty, size, limit);
                    p.set_zoom(1);
                }
                if (folded > 0) {
                    Fade wrapped(p, folded);
                    for (size_t i = 0; i < shown_lines; ++i) {
                        std::string_view value = lines[i];
                        if (i == 1 && lines.size() > 2) {
                            value = text.substr(static_cast<size_t>(value.data() - text.data()));
                        }
                        const float ly = ty + static_cast<float>(i) * 23 * open;
                        p.set_zoom(zoom, tx, ly);
                        sung(value, tx, ly, size, end_w / zoom);
                        p.set_zoom(1);
                    }
                }
                // Soft edges where the line runs on past the pill.
                if (closed_a > 0) {
                    Fade edge(p, closed_a);
                    if (shift > 0.5f) {
                        p.hgradient({area.x, area.y, 16, area.h}, ink, ink.with_alpha(0));
                    }
                    if (text_w - shift > avail + 0.5f) {
                        p.hgradient({area.right() - 16, area.y, 16, area.h}, ink.with_alpha(0), ink);
                    }
                }
            }
            ui.pop_clip();
        }
        meter(std::lerp(pill.right() - 22, card.right() - pad - 9, open), std::lerp(pill.y + pill_h / 2, head_y + 12, open), 1);

        if (open_a > 0) {
            Fade fade(p, open_a);
            ui::Enabled interactive(ui, open_a >= 0.6f, 1);
            auto detail = [&](Rect end, std::string_view value, ui::TextStyle style) {
                const Rect at = unfold(end);
                p.set_zoom(open, at.x, at.y);
                p.text(at.x, at.y, value, style, end.w);
                p.set_zoom(1);
            };
            if (lyric_text) {
                detail({head_x, head_y + 15, head_w, 0}, track ? std::string_view(track->title) : std::string_view("Lyren"), {.size = 15, .color = white.with_alpha(0.95f)});
            }
            detail({head_x, head_y + 35, head_w, 0}, track ? std::string_view(track->artist) : lyren::tr("Nothing playing"), {.size = 12.5f, .color = white.with_alpha(0.55f)});
            if (lyric_text && options.translation) {
                const float trans_y = card.y + pad + head_h + 14 + static_cast<float>(shown_lines) * 23 + 15;
                const ui::TextStyle trans_style{.size = 13, .color = white.with_alpha(0.62f), .features = text::lyrics};
                if (change < 1 && !island_.line.prev.trans.empty()) {
                    Fade old(p, 1 - change);
                    detail({card.x + pad, trans_y - 5 * change, card.w - 2 * pad, 0}, island_.line.prev.trans, trans_style);
                }
                if (!trans.empty()) {
                    Fade incoming(p, change);
                    detail({card.x + pad, trans_y + 5 * (1 - change), card.w - 2 * pad, 0}, trans, trans_style);
                }
            }

            // Progress: drag to preview, release to seek.
            const float py = card.y + pad + head_h + 14 + lines_h + 16;
            const ui::TextStyle times{.size = 11, .color = white.with_alpha(0.5f), .features = text::tabular_nums};
            const Rect bar = unfold({card.x + pad + 42, py, card.w - 2 * pad - 84, 14});
            auto button = [&](std::string_view name, Rect end, std::string_view icon, bool primary = false) {
                return overlay_button(ui, name, unfold(end), icon, primary ? 16.f : 17.f, primary, false, open);
            };
            const float cy = py + 14 + 12 + 20;
            {
                ui::Enabled has_track(ui, track != nullptr, 1);
                float v = island_.seeking ? island_.seek_v : done;
                if (ui.slider(ui.id("island-seek"), bar, v) || ui.is_active(ui.id("island-seek"))) {
                    island_.seeking = true, island_.seek_v = v;
                }
                if (island_.seeking && !ui.is_active(ui.id("island-seek"))) {
                    island_.seeking = false;
                    playback_.seek(island_.seek_v * duration);
                }
                detail({card.x + pad, py + 11, 38, 0}, mmss(island_.seeking ? island_.seek_v * duration : now), times);
                const auto total = mmss(duration);
                detail({card.right() - pad - p.measure(total, times), py + 11, 38, 0}, total, times);

                // Controls: floating switch and optional like on the left, transport in the middle, hide on the right.
                if (button("island-previous", {center - 64, cy - 16, 32, 32}, "skip-back")) {
                    playback_.skip(-1);
                }
                if (button("island-play", {center - 20, cy - 20, 40, 40}, playback_.playing() ? "pause-fill" : "play-fill", true)) {
                    playback_.toggle();
                }
                if (button("island-next", {center + 32, cy - 16, 32, 32}, "skip-forward")) {
                    playback_.skip(1);
                }
                if (track && provider(*track).capabilities.likes) {
                    const bool liked = library_.liked(*track);
                    const Rect hr = unfold({card.x + pad + 34, cy - 16, 32, 32});
                    const auto id = ui.id("island-like");
                    const auto it = ui.interact(id, hr);
                    if (it.hovered) {
                        ui.cursor = wl::Cursor::pointer;
                    }
                    const auto [hot, down] = ui.feel(id, it);
                    const Rect face = hr.inset(down * 1.5f * open);
                    if (hot > 0.005f) {
                        p.rect(face, white.with_alpha((open < 1.f ? 0.10f : 0.12f) * hot), face.h / 2);
                    }
                    const float icon_sz = heart_size(ui, *track, 17.f);
                    p.set_zoom(open * icon_sz / 17.f, face.x + face.w / 2, face.y + face.h / 2);
                    p.icon(liked ? "heart-fill" : "heart", ui::center(face, 17.f, 17.f), liked ? t.accent : white.with_alpha(0.72f + 0.28f * hot));
                    p.set_zoom(1);
                    if (it.clicked) {
                        library_.toggle_like(*track);
                    }
                }
            }
            if (button("island-floating", {card.x + pad - 6, cy - 16, 32, 32}, "panel-bottom")) {
                set_island(false);
            }
            if (button("island-hide", {card.right() - pad - 26, cy - 16, 32, 32}, "x")) {
                set_enabled(false);
            }
        }
        drag_island(ui.interact(ui.id("island-move"), panel));
        ui.pop_clip();
        handle_scroll_volume(ui, panel, movable);
        if (movable) {
            const float pill_y = panel.bottom() + 34 <= ui.height ? panel.bottom() + 8 : panel.y - 34;
            draw_volume_pill(ui, center, pill_y);
        }
        lyric_frames(ui, at, timed);
        return panel;
    }

    void DesktopLyrics::floating_text(ui::Ui &ui, float anchor, float baseline, std::string_view text, const LyricLine *live, float size, float max_width, ui::Color color,
                                      ui::Color rest, float focus, LyricAlign align, uint8_t features, float outline_scale) {
        if (text.empty() || max_width <= 0.f) {
            return;
        }
        auto &p = ui.painter();
        const auto &t = ui.theme();
        // Long lines shrink to fit, down to 70%, before they are cut short.
        const float em_width = p.shape(text, {.size = size, .features = features}).width;
        const float font = std::max(size * 0.7f, std::min(size, size * max_width / std::max(em_width * size, 1.f)));
        const float raw_w = em_width * font;
        const float text_w = std::min(raw_w, max_width);
        const float x = align == LyricAlign::left ? anchor : anchor - text_w / 2;
        // Soft 4-direction halo keeps words readable over bright wallpapers without thick cartoon strokes.
        const float outline = std::max(1.f, font / 24), soft = font * 0.7f;
        const bool sung = live && !live->words.empty();
        float front = 0;
        lyric_lifts_.clear();
        if (sung) {
            const double now = playback_.song_time();
            front = lyric_sung_x(p, *live, text, font, soft, now, features);
            if (t.motion > 0) {
                fill_lyric_wave(lyric_lifts_, p.shape(live->text, {.size = font, .features = features}), *live, text, font, now, focus);
            }
        }
        // Pre-warm ellipsis before borrowing shaped so text_shaped cannot rehash Shaper's map mid-loop.
        if (raw_w > max_width) {
            p.shape("…", {.size = font, .features = static_cast<uint8_t>(features & (text::medium | text::semibold | text::lyrics))});
        }
        const auto &shaped = p.shape(text, {.size = font, .features = features});
        p.set_lifts(lyric_lifts_);
        if (const ui::Color stroke = t.lyric_outline.with_alpha(0.65f * outline_scale); stroke.a > 0.01f) {
            static constexpr std::array<std::pair<float, float>, 4> dirs{{{-0.707f, -0.707f}, {0.707f, -0.707f}, {-0.707f, 0.707f}, {0.707f, 0.707f}}};
            for (const auto &[dx, dy] : dirs) {
                p.text_shaped(x + outline * dx, baseline + outline * dy, text, shaped, {.size = font, .color = stroke, .features = features, .silhouette = true}, max_width);
            }
        }
        if (sung) {
            p.set_wipe(x + front, soft, rest.with_alpha(0.64f));
        }
        p.text_shaped(x, baseline, text, shaped, {.size = font, .color = color, .features = features}, max_width);
        p.set_lifts({});
        p.clear_wipe();
    }

    Rect DesktopLyrics::floating(ui::Ui &ui, Rect area, bool movable) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto &opts = env_.config.desktop_lyrics;
        const bool auto_hide = movable && opts.auto_hide;
        const bool has_lyrics = !playback_.lyrics().empty();
        const bool active_lyrics = playback_.playing() && (has_lyrics || (playback_.lyrics_loading() && floating_.visible));
        // Skip shaping, layout and animations entirely while already auto-hidden with nothing to show.
        if (auto_hide && !floating_.visible && !active_lyrics) {
            if (const float vis = ui.anim(ui.id("floating-vis"), 0.f, 320); vis <= 0.01f) {
                floating_.dragging = false;
                return {};
            }
            floating_.visible = true;
        }

        Fade opacity_fade(p, t.lyric_opacity);
        const Track *track = playback_.current();
        const double now = playback_.song_time();
        const LyricAux aux = shell_.stage.aux();
        const bool show_roma = wants_romanization(aux);
        const bool show_trans = wants_translation(aux);
        // The waiting row anticipates the cue; promotion follows the actual start of the line.
        const int at = lyric_at(playback_.lyrics(), now);
        const LyricLine *line = at >= 0 ? &playback_.lyrics()[static_cast<size_t>(at)] : nullptr;
        const std::string_view text = line ? std::string_view(line->text) : track ? std::string_view(track->title) : lyren::tr("Nothing playing");
        const std::string_view roma0 = line && show_roma ? std::string_view(line->romanization) : std::string_view{};
        const std::string_view trans0 = line && show_trans ? std::string_view(line->translation) : std::string_view{};
        const size_t next = static_cast<size_t>(at + 1);
        const LyricLine *following = next < playback_.lyrics().size() ? &playback_.lyrics()[next] : nullptr;
        const std::array<std::string_view, 2> texts{text, following ? std::string_view(following->text) : !line && track ? std::string_view(track->artist) : std::string_view{}};
        const std::array<std::string_view, 2> romas{roma0, following && show_roma ? std::string_view(following->romanization) : std::string_view{}};
        const std::array<std::string_view, 2> trans{trans0, following && show_trans ? std::string_view(following->translation) : std::string_view{}};
        const bool timed = line && !line->words.empty();
        const uint64_t serial = playback_.lyrics_serial();
        auto &c = floating_.lines;
        if (serial != c.serial || at != c.line || texts[0] != c.shown[0].text || texts[1] != c.shown[1].text || romas[0] != c.shown[0].roma || romas[1] != c.shown[1].roma ||
            trans[0] != c.shown[0].trans || trans[1] != c.shown[1].trans || timed != c.shown[0].timed) {
            // Sequential lines carry the preview into the current row; jumps and replacements cross-fade.
            c.advance = serial == c.serial && at >= 0 && at == c.line + 1 && c.shown[1].text == text;
            c.from = c.pose;
            c.prev = std::move(c.shown);
            c.shown = {ShownLine{std::string(texts[0]), std::string(romas[0]), std::string(trans[0]), timed},
                       ShownLine{std::string(texts[1]), std::string(romas[1]), std::string(trans[1])}};
            c.line = at, c.serial = serial, c.since = ui.now;
            // A fast passage settles before the following cue, including with slower motion enabled.
            c.duration = following && t.motion > 0 ? std::clamp(static_cast<float>((following->time - now) * 800 / t.motion), 120.f, 620.f) : 620.f;
        }
        const float change = ui.progress(c.since, c.duration, ease::linear);
        const bool has_trans = playback_.has_translation();
        const bool has_roma = playback_.has_romanization();
        const bool has_aux = has_trans || has_roma;

        const bool two_lines = opts.lines != 1;
        const LyricAlign align = opts.align;

        const float size = t.lyric_size, roma_sz = std::round(size * 0.50f), sub = std::round(size * 0.58f);
        const float line_height = std::round(size * 1.35f), pad = std::round(size * 0.24f);
        const float extra_h = (show_roma && has_roma ? std::round(roma_sz * 1.3f) : 0) + (show_trans && has_trans ? std::round(sub * 1.35f) : 0);
        const float target_row_h = line_height + extra_h + 10;
        const float target_rows = two_lines ? 2.f : 1.f;
        const float row_height = movable ? ui.spring(ui.id("floating-row-height"), target_row_h, 320) : target_row_h;
        const float visible_rows = movable ? ui.spring(ui.id("floating-rows"), target_rows, 280) : target_rows;
        const float max_width = area.w - (movable ? 64 + 2 * desktop_edge : align == LyricAlign::left ? 48 : 32);
        float panel_width = area.w;
        if (movable) {
            float desktop_w = 0;
            if (align == LyricAlign::left) {
                // Left-aligned desktop lyrics keep a steady panel width so their left margin never shifts between lines.
                desktop_w = std::min(std::max(560.f, max_width * 0.65f), area.w - 2 * desktop_edge);
            } else {
                const size_t active_rows = two_lines ? 2 : 1;
                float text_width = 0;
                for (size_t i = 0; i < active_rows; ++i) {
                    auto width = [&](const ShownLine &row) {
                        const uint8_t features = text::lyrics | (i == 0 ? text::semibold : 0);
                        return std::max({p.measure(row.text, {.size = size, .features = features}), p.measure(row.roma, {.size = roma_sz, .features = text::lyrics}),
                                         p.measure(row.trans, {.size = sub, .features = text::lyrics})});
                    };
                    text_width = std::max(text_width, width(c.shown[i]));
                    if (change < 1) {
                        text_width = std::max(text_width, width(c.prev[i]));
                    }
                }
                desktop_w = std::min(std::max(text_width + 64, 360.f), area.w - 2 * desktop_edge);
            }
            panel_width = ui.spring(ui.id("floating-width"), desktop_w, 320);
        }
        const float tools_height = movable ? toolbar_height : 0;
        const float panel_height = tools_height + visible_rows * row_height + 2 * pad;
        Rect panel{area.x, area.y + (area.h - panel_height) / 2, panel_width, panel_height};
        if (movable) {
            if (floating_.dragging) {
                floating_.x = ui.input().x - floating_.grab_x - area.w / 2;
                floating_.bottom = area.h - (ui.input().y - floating_.grab_y) - panel_height;
            }
            panel = desktop_bounds({area.w / 2 + floating_.x - panel_width / 2, area.h - floating_.bottom - panel_height, panel_width, panel_height}, area.w, area.h,
                                   floating_.snap, floating_.dragging);
            floating_.x = panel.x + panel.w / 2 - area.w / 2, floating_.bottom = area.h - panel.bottom();
        }
        float vis = 1.f;
        if (movable) {
            const bool keep_for_pointer = floating_.visible && (floating_.dragging || (!floating_.locked && ui.pointing(panel)));
            const bool want_visible = !auto_hide || active_lyrics || keep_for_pointer;
            vis = ui.anim(ui.id("floating-vis"), want_visible ? 1.f : 0.f, 320);
            floating_.visible = vis > 0.01f;
            if (!floating_.visible) {
                floating_.dragging = false;
                return {};
            }
        }
        Fade vis_fade(p, vis);
        if (movable) {
            desktop_guides(ui, panel, floating_.snap, floating_.dragging);
        }
        const float center = panel.x + panel.w / 2;
        const float anchor = align == LyricAlign::left ? panel.x + 24.f : center;
        const float text_max_w = align == LyricAlign::left ? std::max(120.f, panel.w - 48.f) : max_width;
        const ui::Color sung = t.lyric_sung.value_or(t.accent);
        using Pose = FloatingLines::Pose;
        // Let the last syllable settle, then leave the next line waiting through an instrumental gap.
        float finished = 0;
        if (timed && following) {
            const double end = line->words.back().time() + line->words.back().duration();
            finished = t.motion > 0 ? smooth01(static_cast<float>((now - end - 0.16) / (0.42 * t.motion))) : static_cast<float>(now >= end);
        }
        const double prepare = 0.65 * t.motion;
        const float ready = following && prepare > 0 ? smooth01(1 - static_cast<float>((following->time - now) / prepare)) : 0;
        const Pose singing{-0.16f * finished, 1 - finished, 1 - 0.04f * finished, 1 - finished};
        const Pose waiting{1 - 0.3f * finished - 0.045f * ready, 0.42f + 0.2f * ready, 0.74f + 0.04f * ready, 0.14f * ready};
        auto draw = [&](const ShownLine &shown, const LyricLine *live, Pose pose, bool active) {
            if (pose.alpha <= 0) {
                return;
            }
            Fade fade(p, pose.alpha);
            const float top = panel.y + tools_height + pad + row_height * pose.y;
            const float baseline = top + line_height * 0.76f;
            p.set_zoom(pose.scale, anchor, baseline);
            // Active line leads in semibold + highlight; waiting line stays regular, smaller and quieter.
            const uint8_t weight = static_cast<uint8_t>((active ? text::semibold : 0) | text::lyrics);
            const ui::Color lead_color = active ? (shown.timed || line ? sung : t.lyric_text) : t.lyric_text;
            const float halo = active ? 1.f : 0.45f;
            floating_text(ui, anchor, baseline, live ? std::string_view(live->text) : std::string_view(shown.text), active ? live : nullptr, size, text_max_w, lead_color,
                          t.lyric_text, pose.focus, align, weight, halo);
            float sub_y = top + line_height;
            if (!shown.roma.empty()) {
                floating_text(ui, anchor, sub_y + roma_sz * 1.05f, shown.roma, nullptr, roma_sz, text_max_w, t.lyric_text.with_alpha(active ? 0.72f : 0.56f), t.lyric_text, 0,
                              align, text::lyrics, halo * 0.6f);
                sub_y += std::round(roma_sz * 1.3f);
            }
            if (!shown.trans.empty()) {
                floating_text(ui, anchor, sub_y + sub * 1.05f, shown.trans, nullptr, sub, text_max_w, t.lyric_text.with_alpha(active ? 0.82f : 0.65f), t.lyric_text, 0, align,
                              text::lyrics, halo * 0.7f);
            }
            p.set_zoom(1);
        };
        // Separate clocks give the departing line a head start and let the new preview arrive after it.
        const float leave = ease::standard(std::min(change / 0.44f, 1.f));
        const float enter = ease::standard(std::clamp((change - 0.06f) / 0.94f, 0.f, 1.f));
        const float queued = ease::standard(std::clamp((change - 0.32f) / 0.68f, 0.f, 1.f));
        auto depart = [&](Pose from) {
            return from.mix({std::max(from.y, 0.f) - 0.16f, 0, from.scale * 0.96f, 0}, leave);
        };
        // Keep glyph sizing independent of the panel's width animation, especially for long lines.
        ui.push_clip({area.x, panel.y + tools_height, area.w, panel.h - tools_height});
        if (!two_lines) {
            if (change < 1) {
                draw(c.prev[0], c.advance && at > 0 ? &playback_.lyrics()[static_cast<size_t>(at - 1)] : nullptr, depart(c.from[0]), true);
            }
            c.pose[0] = Pose{0.22f, 0, 0.96f, 0}.mix(singing, enter);
            c.pose[1] = waiting;
        } else if (c.advance) {
            if (change < 1) {
                draw(c.prev[0], at > 0 ? &playback_.lyrics()[static_cast<size_t>(at - 1)] : nullptr, depart(c.from[0]), true);
            }
            c.pose[0] = c.from[1].mix(singing, enter);
            c.pose[1] = Pose{1.16f, 0, 0.70f, 0}.mix(waiting, queued);
        } else {
            for (size_t i = 0; i < c.shown.size(); ++i) {
                if (change < 1) {
                    draw(c.prev[i], nullptr, depart(c.from[i]), i == 0);
                }
                const Pose to = i == 0 ? singing : waiting;
                c.pose[i] = Pose{to.y + 0.12f, 0, to.scale * 0.97f, 0}.mix(to, i == 0 ? enter : queued);
            }
        }
        draw(c.shown[0], line, c.pose[0], true);
        if (two_lines) {
            draw(c.shown[1], following, c.pose[1], false);
        }
        ui.pop_clip();
        if (playback_.playing()) {
            if ((timed && finished < 1) || (two_lines && following && now >= following->time - prepare)) {
                ui.keep_animating();
            } else if (following) {
                ui.wake(ui.now + playback_.wall_seconds(following->time - (two_lines ? prepare : 0.0) - now));
            }
        }

        // Handle controls after drawing: skipping a track replaces the lyrics used above.
        auto button = [&](std::string_view name, Rect rect, std::string_view icon, bool on = false) {
            return overlay_button(ui, name, rect, icon, 16.f, false, on);
        };

        Rect input = panel;
        const Rect lock{align == LyricAlign::left ? panel.x + 24.f : center - 16.f, panel.y + 2, 32, 32};
        if (movable) {
            const float unlock_vis = ui.anim_zero(ui.id("floating-unlock"), floating_.locked && ui.pointing(lock) ? 1.f : 0.f, 150);
            const float tools_vis = ui.anim_zero(ui.id("floating-tools"), !floating_.locked && (ui.pointing(panel) || floating_.dragging) ? 1.f : 0.f, 180);
            if (floating_.locked) {
                // Locked, clicks fall through everywhere but the unlock button, which shows when pointed at.
                input = lock;
            } else {
                handle_scroll_volume(ui, panel, true);
            }
            if (unlock_vis > 0.01f) {
                Fade visible(p, unlock_vis);
                ui::Enabled live(ui, floating_.locked, 1.f);
                p.rect(lock, ink.with_alpha(0.8f), 16);
                if (button("floating-unlock-button", lock, "lock-open")) {
                    floating_.locked = false;
                    shell_.changed();
                }
            }
            const float n = has_aux ? 7 : 6, bar_w = n * 34 + 26;
            const float bar_x = align == LyricAlign::left ? std::min(panel.x + 24.f, panel.right() - bar_w) : center - bar_w / 2;
            if (tools_vis > 0.01f) {
                // The toolbar: the transport, then secondary lyric track, the island, locking and hiding.
                Fade tools(p, tools_vis);
                ui::Enabled live(ui, !floating_.locked, 1.f);
                const Rect bar{bar_x, panel.y, bar_w, 36};
                p.rect(bar, ink.with_alpha(0.82f), 18);
                float x = bar.x + 8;
                auto next_slot = [&](float gap = 0) {
                    const Rect r{x + gap, panel.y + 2, 32, 32};
                    x += 34 + gap;
                    return r;
                };
                {
                    ui::Enabled has_track(ui, track != nullptr, 0.4f);
                    if (button("floating-previous", next_slot(), "skip-back")) {
                        playback_.skip(-1);
                    }
                    if (button("floating-play", next_slot(), playback_.playing() ? "pause-fill" : "play-fill")) {
                        playback_.toggle();
                    }
                    if (button("floating-next", next_slot(), "skip-forward")) {
                        playback_.skip(1);
                    }
                }
                p.rect({x + 4, panel.y + 10, 1, 16}, white.with_alpha(0.16f));
                x += 10;
                const bool aux_active = (show_trans && has_trans) || (show_roma && has_roma);
                if (has_aux && button("floating-translation", next_slot(), "languages", aux_active)) {
                    shell_.stage.cycle_aux();
                }
                if (button("floating-island", next_slot(), "panel-top")) {
                    set_island(true);
                }
                if (button("floating-lock", next_slot(), "lock")) {
                    floating_.locked = true;
                    shell_.changed();
                }
                if (button("floating-close", next_slot(), "x")) {
                    set_enabled(false);
                }
            }
            if (!floating_.locked) {
                const float pill_y = panel.y - 32 >= 4.f ? panel.y - 32 : panel.bottom() + 8;
                draw_volume_pill(ui, bar_x + bar_w / 2, pill_y);
                const auto drag = ui.interact(ui.id("floating-drag"), panel);
                const float x = ui.input().x, y = ui.input().y;
                if (drag.pressed) {
                    floating_.dragging = true;
                    floating_.grab_x = x - center;
                    floating_.grab_y = y - panel.y;
                }
                if (floating_.dragging && drag.held) {
                    ui.cursor = wl::Cursor::grabbing;
                } else if (floating_.dragging) {
                    floating_.dragging = false;
                    shell_.changed();
                }
            }
        }

        return movable && floating_.dragging ? area : input;
    }

} // namespace lyren
