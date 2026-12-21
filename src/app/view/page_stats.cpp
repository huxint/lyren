#include "app/view/pages.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "app/view/pages_internal.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"

namespace lyren {

    using namespace pages_detail;

    void Pages::stats_page(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);

        auto load_stats = [&] {
            if (!env_.store) {
                return;
            }
            const uint64_t serial = env_.store->stats_serial();
            if (stats_.cached_range == stats_.range && stats_.serial == serial) {
                return;
            }
            const auto range = stats_.range == 0 ? Store::StatsRange::week : stats_.range == 1 ? Store::StatsRange::month : Store::StatsRange::all;
            stats_.cache = env_.store->listening_stats(range);
            stats_.tracks.clear();
            stats_.tracks.reserve(stats_.cache.top_tracks.size());
            for (const auto &ts : stats_.cache.top_tracks) {
                stats_.tracks.push_back(ts.track);
            }
            stats_.cached_range = stats_.range;
            stats_.serial = serial;
        };
        load_stats();

        constexpr float row_h = 56.f, col_gap = 32.f, hero_wide_h = 252.f, hero_stack_h = 460.f, dock_h = 56.f;
        const std::array<std::string_view, 3> range_labels{lyren::tr("7 days"), lyren::tr("30 days"), lyren::tr("All time")};
        float widest = 0.f;
        for (const auto l : range_labels) {
            widest = std::max(widest, p.measure(l, t.style(type::label, {}, text::medium)));
        }
        const float seg_w = std::min(std::max(204.f, (std::ceil(widest) + 26.f) * 3.f), body.w);
        const auto recent_lbl = lyren::tr("Recently played");
        const float recent_full_w = ui.button_width(recent_lbl, true);

        const uint64_t visit = browser_.route().serial;
        const bool new_visit = stats_.visit != visit;
        const bool two_col = stats_.two_col.update(body.w, 720.f, 12.f, false, new_visit);
        const bool compact_recent = stats_.compact_recent.update(body.w, seg_w + 380.f, 12.f, true, new_visit);
        const bool stacked_hdr = stats_.stacked_hdr.update(body.w, (compact_recent ? control::medium : recent_full_w) + 10.f + seg_w + 220.f, 12.f, true, new_visit);
        if (new_visit) {
            stats_.visit = visit;
            stats_.seg_slot.reset();
            stats_.recent_slot.reset();
        }

        const float recent_w = ui.spring(ui.id("stats-recent-w"), compact_recent ? control::medium : recent_full_w, 260.f);
        const float hdr_stack_k = ui.spring(ui.id("stats-hdr-stack"), stacked_hdr ? 1.f : 0.f, 300.f);
        const float wide_k = ui.spring(ui.id("stats-wide-k"), two_col ? 1.f : 0.f, 320.f);
        const float hdr_h = std::lerp(76.f, 114.f, hdr_stack_k);
        const float hero_h = std::lerp(hero_stack_h, hero_wide_h, smooth01((wide_k - 0.15f) / 0.85f));

        size_t n_tracks = std::min<size_t>(stats_.cache.top_tracks.size(), 15);
        size_t n_artists = std::min<size_t>(stats_.cache.top_artists.size(), 10);
        float split_k = n_tracks > 0 && n_artists > 0 ? wide_k : 0.f;
        float tracks_block_h = n_tracks > 0 ? 36.f + static_cast<float>(n_tracks) * row_h : 0.f;
        const float artists_block_h = n_artists > 0 ? 36.f + static_cast<float>(n_artists) * row_h : 0.f;
        float content_h = 28.f + hdr_h + (stats_.cache.total_plays == 0 ? 280.f : hero_h + 28.f);
        if (stats_.cache.total_plays > 0) {
            const float stacked_h = (tracks_block_h > 0 ? tracks_block_h + (artists_block_h > 0 ? 26.f : 28.f) : 0.f) + (artists_block_h > 0 ? artists_block_h + 28.f : 0.f);
            content_h += std::lerp(stacked_h, std::max(tracks_block_h, artists_block_h) + 28.f, split_k);
        }

        const float off = ui.begin_scroll(ui.id("stats-scroll"), r, content_h, 0.f, 14.f);
        const Rect scroll_clip = ui.clip();
        const float corner = t.radius_l();
        if (const float wash_a = (1.f - smooth01(off / 180.f)) * ui.progress(browser_.entered, pace::glide); wash_a > 0.01f) {
            p.gradient({scroll_clip.x, scroll_clip.y, scroll_clip.w, 240.f}, t.accent.with_alpha((t.dark ? 0.10f : 0.055f) * wash_a), t.accent.with_alpha(0), corner);
        }

        // Scroll-latched sticky header bar raised above body content so range switching stays reachable while scrolling.
        const float pinned = (1.f - hdr_stack_k) * smooth01((off - 22.f) / 34.f);
        const size_t hdr_mark = p.mark();
        if (pinned > 0.01f) {
            ui.push_clip({scroll_clip.x, scroll_clip.y, scroll_clip.w, dock_h});
            p.rect({scroll_clip.x, scroll_clip.y, scroll_clip.w, std::max(dock_h, corner * 2)}, t.surface.with_alpha(pinned), {corner, corner, 0, 0});
            ui.pop_clip();
            const float x0 = std::lerp(body.x, scroll_clip.x, pinned), x1 = std::lerp(body.right(), scroll_clip.right(), pinned);
            p.rect({x0, r.y + dock_h - 1.f, std::max(0.f, x1 - x0), 1.f}, t.line(pinned));
        }

        float y = r.y + 28.f - off;
        if (const float title_a = 1.f - (1.f - hdr_stack_k) * smooth01((off - 8.f) / 36.f); title_a > 0.01f) {
            Fade tf(p, title_a);
            const float title_w = std::lerp(std::max(140.f, body.w - recent_w - 10.f - seg_w - 16.f), body.w, hdr_stack_k);
            page_title(ui, {body.x, y, title_w, 66.f}, y, lyren::tr("Listening stats"), lyren::tr("Local listening across all platforms"));
        }

        const int hdr_mode = stacked_hdr ? 1 : 0;
        const Rect seg_target =
            stacked_hdr ? Rect{body.x, r.y + 100.f, std::min(seg_w, body.w - recent_w - 10.f), control::medium} : Rect{body.right() - seg_w, r.y + 32.f, seg_w, control::medium};
        const Rect recent_target =
            stacked_hdr ? Rect{seg_target.right() + 10.f, r.y + 100.f, recent_w, control::medium} : Rect{seg_target.x - 10.f - recent_w, r.y + 32.f, recent_w, control::medium};
        Rect seg_r = stats_.seg_slot.resolve(ui, seg_target, hdr_mode, 320.f);
        Rect recent_r = stats_.recent_slot.resolve(ui, recent_target, hdr_mode, 320.f);
        const float dock_ctrl_y = r.y + (dock_h - control::medium) * 0.5f;
        seg_r.y = std::lerp(std::max(dock_ctrl_y, seg_r.y - off), seg_r.y - off, hdr_stack_k);
        recent_r.y = std::lerp(std::max(dock_ctrl_y, recent_r.y - off), recent_r.y - off, hdr_stack_k);
        const bool show_recent_label = !compact_recent && recent_r.w >= recent_full_w - 12.f;
        const bool go_recent = ui.button(ui.id("stats-to-recent"), recent_r, show_recent_label ? recent_lbl : std::string_view{}, ui::ButtonKind::secondary, "history",
                                         show_recent_label ? std::string_view{} : recent_lbl);
        const int prev_range = stats_.range;
        if (ui.segmented(ui.id("stats-range"), seg_r, range_labels, stats_.range)) {
            browser_.tab_direction = stats_.range > prev_range ? 1 : -1;
            browser_.tab_since = ui.now;
            stats_.inspect_kind = 0;
            load_stats();
            n_tracks = std::min<size_t>(stats_.cache.top_tracks.size(), 15);
            n_artists = std::min<size_t>(stats_.cache.top_artists.size(), 10);
            split_k = n_tracks > 0 && n_artists > 0 ? wide_k : 0.f;
            tracks_block_h = n_tracks > 0 ? 36.f + static_cast<float>(n_tracks) * row_h : 0.f;
            ui.redraw();
        }

        const auto &stats = stats_.cache;
        if (pinned > 0.01f) {
            Fade pf(p, pinned);
            const auto dock_title = lyren::tr("Listening stats");
            const auto dock_st = t.style(type::heading, t.text, text::semibold);
            const float dtw = std::ceil(p.measure(dock_title, dock_st)) + 2.f;
            const float dock_avail = std::max(0.f, recent_r.x - body.x - 16.f);
            ui.label({body.x, r.y, std::min(dtw, dock_avail), dock_h}, dock_title, dock_st);
            if (stats.total_plays > 0 && dock_avail > dtw + 90.f) {
                const auto plays_t = small_trf<32>("{} plays", stats.total_plays);
                const auto sum = small_format<64>("{}, {}", std::string_view(format_listen_time(stats.total_seconds)), std::string_view(plays_t));
                ui.label({body.x + dtw + 12.f, r.y, dock_avail - dtw - 12.f, dock_h}, sum, t.style(type::caption, t.text_dim, text::tabular_nums));
            }
        }
        const size_t hdr_end = p.mark();
        y += hdr_h;

        const float cut_y = pinned > 0.01f ? (r.y + dock_h) : scroll_clip.y;
        ui.push_clip({scroll_clip.x, cut_y, scroll_clip.w, std::max(0.f, scroll_clip.bottom() - cut_y)});

        std::optional<Track> toggled_like;
        std::optional<Card> open_artist;
        if (stats.total_plays == 0) {
            empty(ui, {body.x, y, body.w, std::max(240.f, r.bottom() - y)}, "bar-chart", lyren::tr("No listening stats yet"),
                  lyren::tr("Play songs on any platform to build your listening overview"));
        } else {
            ui.push_id(ui.id(browser_.route().serial));

            auto source_by_id = [&](std::string_view source_id) -> std::string_view {
                if (const auto sk = parse_source_key(source_id)) {
                    return source_short_label(env_.providers, sk->source, sk->instance);
                }
                return source_id;
            };
            constexpr std::array<std::string_view, 4> period_keys{"Dawn", "Morning", "Afternoon", "Night"};
            const std::array<ui::Color, 4> seg_colors{t.accent, t.accent.mix(t.text, 0.42f).with_alpha(0.72f), t.text_dim.with_alpha(0.72f), t.faint()};

            const size_t n_sources = stats.by_source.size();
            const bool multi_source = n_sources > 1;
            const int64_t total_sec = std::max<int64_t>(1, stats.total_seconds);
            size_t peak_hour = 0;
            int64_t peak_sec = 0;
            std::array<int64_t, 4> period_sec{};
            std::array<int, 4> period_plays{};
            for (size_t h = 0; h < 24; ++h) {
                const int64_t s = stats.by_hour[h];
                period_sec[h / 6] += s;
                period_plays[h / 6] += stats.plays_by_hour[h];
                if (s > peak_sec) {
                    peak_sec = s;
                    peak_hour = h;
                }
            }

            const float roll_in = ui.progress(browser_.entered, 540.f, ease::emphasized);
            const float tab_wave = ui.progress(browser_.tab_since, 520.f, ease::standard);
            const auto shown_secs = static_cast<int64_t>(std::llround(std::max(0.0, ui.spring_d(ui.id("roll-sec"), static_cast<double>(stats.total_seconds), 340.f) * roll_in)));
            const int shown_plays = static_cast<int>(std::lround(std::max(0.0, ui.spring_d(ui.id("roll-plays"), static_cast<double>(stats.total_plays), 320.f) * roll_in)));
            const int shown_songs = static_cast<int>(std::lround(std::max(0.0, ui.spring_d(ui.id("roll-songs"), static_cast<double>(stats.unique_tracks), 320.f) * roll_in)));
            const int shown_artists = static_cast<int>(std::lround(std::max(0.0, ui.spring_d(ui.id("roll-artists"), static_cast<double>(stats.unique_artists), 320.f) * roll_in)));

            // Acoustic Chronometer hero card: canonical tonal surface + two-phase L-curve wide <-> narrow morph.
            const float hero_in = ui.cascade(browser_.entered, 0, pace::arrive);
            const Rect hero_card{body.x, y + (1.f - hero_in) * 10.f, body.w, hero_h};
            {
                Fade hero_fade(p, hero_in);
                p.rect(hero_card, t.card_bg(), t.radius_l(), t.surface_edge(1.f), 1.f);
                ui.push_clip(hero_card);

                const Rect dial_area =
                    mix(Rect{hero_card.x, hero_card.y, hero_card.w, 228.f}, Rect{hero_card.x, hero_card.y, 256.f, hero_wide_h}, smooth01((wide_k - 0.25f) / 0.75f));
                const float info_x = std::lerp(hero_card.x, hero_card.x + 257.f, smooth01(wide_k / 0.55f));
                const float info_y = std::lerp(hero_card.y + 229.f, hero_card.y, smooth01((wide_k - 0.45f) / 0.55f));
                const Rect info_area{info_x, info_y, std::max(0.f, hero_card.right() - info_x), std::max(0.f, hero_card.bottom() - info_y)};

                if (wide_k > 0.01f) {
                    p.rect({dial_area.right(), hero_card.y + 22.f, 1.f, std::max(0.f, hero_card.h - 44.f)}, t.line(0.55f * smooth01((wide_k - 0.5f) / 0.5f)));
                }
                if (const float hdiv_a = smooth01((0.5f - wide_k) / 0.5f); hdiv_a > 0.01f) {
                    p.rect({hero_card.x + 20.f, dial_area.bottom(), std::max(0.f, hero_card.w - 40.f), 1.f}, t.line(0.55f * hdiv_a));
                }

                const float ix = info_area.x + 24.f, iw = std::max(0.f, info_area.w - 48.f);
                const float band3_y = info_area.y + std::lerp(148.f, 168.f, wide_k), strip_y = band3_y + 20.f;
                const size_t shown_segs = multi_source ? std::min<size_t>(n_sources, 4) : 4;
                constexpr float tile_gap = 20.f, strip_h = 44.f;
                const float tile_w = std::max(0.f, (iw - tile_gap * static_cast<float>(shown_segs - 1)) / static_cast<float>(shown_segs));

                constexpr float tau = 2.f * std::numbers::pi_v<float>, slot = tau / 24.f;
                constexpr float r_track_in = 70.f, r_plat_out = 61.f, plat_base_th = 4.5f;
                const float cx = dial_area.x + dial_area.w * 0.5f, cy = dial_area.y + dial_area.h * 0.5f;
                const float plat_gap_rad = (plat_base_th + 5.5f) / (r_plat_out - plat_base_th * 0.5f);
                const float plat_usable = std::max(0.1f, tau - static_cast<float>(shown_segs) * plat_gap_rad);

                std::array<float, 4> src_starts{}, src_sweeps{};
                if (multi_source) {
                    float cur = 0.f;
                    for (size_t i = 0; i < shown_segs; ++i) {
                        const float sw = std::max(0.04f, plat_usable * std::clamp(static_cast<float>(stats.by_source[i].seconds) / static_cast<float>(total_sec), 0.f, 1.f));
                        src_starts[i] = cur;
                        src_sweeps[i] = sw;
                        cur += sw + plat_gap_rad;
                    }
                }

                int hovered_hour = -1, hovered_source = -1, hovered_period = -1;
                if (const auto dial_it = ui.interact(ui.id("stats-dial"), {cx - 102.f, cy - 102.f, 204.f, 204.f}); dial_it.hovered) {
                    const float dx = dial_it.px - cx, dy = dial_it.py - cy, dist = std::hypot(dx, dy);
                    float angle = std::atan2(dx, -dy);
                    if (angle < 0.f) {
                        angle += tau;
                    }
                    if (dist >= r_track_in - 4.f && dist <= r_track_in + 24.f) {
                        hovered_hour = static_cast<int>(std::floor(angle / slot)) % 24;
                        ui.cursor = wl::Cursor::pointer;
                    } else if (multi_source && dist >= r_plat_out - 10.f && dist < r_track_in - 4.f) {
                        for (size_t i = 0; i < shown_segs; ++i) {
                            if (angle >= src_starts[i] && angle <= src_starts[i] + src_sweeps[i] + plat_gap_rad) {
                                hovered_source = static_cast<int>(i);
                                ui.cursor = wl::Cursor::pointer;
                                break;
                            }
                        }
                    }
                }
                for (size_t i = 0; i < shown_segs; ++i) {
                    if (ui.hovering({ix + static_cast<float>(i) * (tile_w + tile_gap), strip_y, tile_w, strip_h})) {
                        (multi_source ? hovered_source : hovered_period) = static_cast<int>(i);
                        ui.cursor = wl::Cursor::pointer;
                    }
                }
                if (hovered_hour >= 0) {
                    stats_.inspect_kind = 1, stats_.inspect_idx = hovered_hour;
                } else if (hovered_source >= 0) {
                    stats_.inspect_kind = 2, stats_.inspect_idx = hovered_source;
                } else if (hovered_period >= 0) {
                    stats_.inspect_kind = 3, stats_.inspect_idx = hovered_period;
                }

                // Concentric vinyl grooves + 24-hour radial spectrogram petals.
                p.rect({cx - r_track_in, cy - r_track_in, r_track_in * 2.f, r_track_in * 2.f}, {}, r_track_in, t.line(0.42f), 1.f);
                p.rect({cx - 54.f, cy - 54.f, 108.f, 108.f}, {}, 54.f, t.line(0.32f), 1.f);

                const bool any_hour_focus = hovered_hour >= 0 || hovered_period >= 0;
                ui.push_id(ui.id("stats-dial-hours"));
                for (size_t h = 0; h < 24; ++h) {
                    const ui::Id bid = ui.id(static_cast<uint64_t>(h));
                    const float h_in = ui.progress(browser_.entered + static_cast<double>(h) * 0.015, 360.f, ease::emphasized);
                    const float wave_pulse =
                        tab_wave < 1.f && t.motion > 0.f
                            ? std::sin(std::clamp(tab_wave * 1.45f - static_cast<float>(h) / 24.f * 0.45f, 0.f, 1.f) * std::numbers::pi_v<float>) * (1.f - tab_wave)
                            : 0.f;
                    const bool hour_focus = (hovered_hour == static_cast<int>(h)) || (hovered_period >= 0 && static_cast<int>(h) / 6 == hovered_period);
                    const float hot = std::max(0.f, ui.spring(ui::sub_id(bid, 3), hour_focus ? 1.f : 0.f, 180.f, 0.18f));
                    const int64_t sec = stats.by_hour[h];
                    const float ratio = peak_sec > 0 && sec > 0 ? static_cast<float>(sec) / static_cast<float>(peak_sec) : 0.f;
                    const float th_spring = ui.spring(ui::sub_id(bid, 1), sec > 0 ? (4.2f + 6.4f * std::pow(ratio, 0.85f)) : 2.2f, 320.f, 0.14f);
                    const float th = std::max(2.0f, th_spring * h_in + 3.6f * hot + 2.6f * wave_pulse);
                    const float r_out = r_track_in + th;
                    const float sweep = std::max(0.025f, slot - (th + 3.8f) / (r_track_in + th * 0.5f));
                    const float active_a = ui.anim(ui::sub_id(bid, 2), sec > 0 ? (h == peak_hour ? 1.f : (0.34f + 0.58f * ratio)) : 0.f, pace::steady);
                    const float dim_k = ui.anim(ui::sub_id(bid, 4), any_hour_focus && !hour_focus ? 0.34f : 1.f, pace::quick);
                    const ui::Color quiet_col = (t.dark ? t.fill(1.75f) : t.border.with_alpha(0.92f)).mix(t.accent, 0.45f * hot).with_alpha(dim_k);
                    const ui::Color col = active_a > 0.01f ? t.accent.with_alpha(std::clamp((active_a + 0.28f * hot + 0.18f * wave_pulse) * dim_k, 0.08f, 1.f)) : quiet_col;
                    p.arc({cx - r_out, cy - r_out, r_out * 2.f, r_out * 2.f}, th, (static_cast<float>(h) + 0.5f) * slot - sweep * 0.5f, sweep, col);
                }
                ui.pop_id();

                if (multi_source) {
                    const float plat_in = ui.progress(browser_.entered + 0.08, 480.f, ease::emphasized);
                    const ui::Id plat_id = ui.id("stats-dial-plat");
                    for (size_t i = 0; i < shown_segs; ++i) {
                        const float s_start = ui.spring(ui::sub_id(plat_id, i * 4), src_starts[i], 320.f);
                        const float s_sweep = ui.spring(ui::sub_id(plat_id, i * 4 + 1), src_sweeps[i], 320.f) * plat_in;
                        const float shot = std::max(0.f, ui.spring(ui::sub_id(plat_id, i * 4 + 2), hovered_source == static_cast<int>(i) ? 1.f : 0.f, 180.f, 0.16f));
                        const float sdim = ui.anim(ui::sub_id(plat_id, i * 4 + 3), hovered_source >= 0 && hovered_source != static_cast<int>(i) ? 0.28f : 1.f, pace::quick);
                        const float sr = r_plat_out + 1.4f * shot;
                        if (s_sweep > 0.01f) {
                            p.arc({cx - sr, cy - sr, sr * 2.f, sr * 2.f}, plat_base_th + 2.8f * shot, s_start + plat_gap_rad * 0.5f, s_sweep, seg_colors[i].with_alpha(sdim));
                        }
                    }
                }

                struct Cardinal {
                    float dx, dy;
                    int quad;
                    std::string_view lbl;
                };
                constexpr std::array<Cardinal, 4> cardinals{{{0.f, -97.f, 0, "00"}, {97.f, 0.f, 1, "06"}, {0.f, 97.f, 2, "12"}, {-97.f, 0.f, 3, "18"}}};
                for (const auto &[dx, dy, quad, lbl] : cardinals) {
                    const bool lit = (hovered_hour >= 0 && hovered_hour / 6 == quad) || hovered_period == quad;
                    const float lit_k = ui.anim(ui::sub_id(ui.id("stats-cardinal"), static_cast<uint64_t>(quad)), lit ? 1.f : 0.f, pace::quick);
                    ui.label({cx + dx - 12.f, cy + dy - 8.f, 24.f, 16.f}, lbl, t.style(type::micro, t.faint().mix(t.text, lit_k), text::tabular_nums), Align::center);
                }

                // Split-phase center readout so resting and hovered labels never ghost over each other.
                const float inspect_k = ui.anim(ui.id("stats-dial-inspect"), (hovered_hour >= 0 || hovered_source >= 0 || hovered_period >= 0) ? 1.f : 0.f, pace::quick);
                const Rect ctr{cx - 50.f, cy - 34.f, 100.f, 68.f};
                auto draw_ctr = [&](float alpha, float dy, std::string_view top, ui::Color top_col, uint8_t top_f, std::string_view mid, std::string_view bot, ui::Color bot_col,
                                    uint8_t bot_f) {
                    Fade f(p, alpha);
                    ui.label({ctr.x, ctr.y + 2.f + dy, ctr.w, 15.f}, top, t.style(type::micro, top_col, top_f), Align::center);
                    ui.label({ctr.x, ctr.y + 18.f + dy, ctr.w, 30.f}, mid, t.style(22.f, t.text, text::semibold | text::tabular_nums), Align::center);
                    if (!bot.empty()) {
                        ui.label({ctr.x, ctr.y + 50.f + dy, ctr.w, 15.f}, bot, t.style(type::micro, bot_col, bot_f), Align::center);
                    }
                };
                if (const float rest_a = std::clamp(1.f - inspect_k * 2.f, 0.f, 1.f); rest_a > 0.01f) {
                    const auto peak_lbl = peak_sec > 0 ? small_trf<32>("Peak {:02}:00", peak_hour) : SmallText<32>{};
                    draw_ctr(rest_a, -(1.f - rest_a) * 3.f, lyren::tr("Listening time"), t.text_dim, 0, format_listen_time(shown_secs), peak_lbl, t.accent,
                             text::medium | text::tabular_nums);
                }
                if (const float insp_a = std::clamp(inspect_k * 2.f - 1.f, 0.f, 1.f); insp_a > 0.01f && stats_.inspect_kind > 0) {
                    const float dy = (1.f - insp_a) * 3.f;
                    if (stats_.inspect_kind == 1 && stats_.inspect_idx >= 0 && stats_.inspect_idx < 24) {
                        const auto h = static_cast<size_t>(stats_.inspect_idx);
                        draw_ctr(insp_a, dy, small_format<24>("{:02}:00–{:02}:00", h, (h + 1) % 24), t.accent, text::semibold | text::tabular_nums,
                                 format_listen_time(stats.by_hour[h]), small_trf<32>("{} plays", stats.plays_by_hour[h]), t.text_dim, text::tabular_nums);
                    } else if (stats_.inspect_kind == 2 && stats_.inspect_idx >= 0 && static_cast<size_t>(stats_.inspect_idx) < n_sources) {
                        const auto &src = stats.by_source[static_cast<size_t>(stats_.inspect_idx)];
                        const int pct = static_cast<int>(std::lround(static_cast<double>(src.seconds) * 100.0 / static_cast<double>(total_sec)));
                        draw_ctr(insp_a, dy, source_by_id(src.source_id), t.accent, text::semibold | text::tabular_nums, small_format<16>("{}%", pct),
                                 format_listen_time(src.seconds), t.text_dim, text::tabular_nums);
                    } else if (stats_.inspect_kind == 3 && stats_.inspect_idx >= 0 && stats_.inspect_idx < 4) {
                        const auto pi = static_cast<size_t>(stats_.inspect_idx);
                        const int pct = static_cast<int>(std::lround(static_cast<double>(period_sec[pi]) * 100.0 / static_cast<double>(total_sec)));
                        const auto plays_t = small_trf<32>("{} plays", period_plays[pi]);
                        draw_ctr(insp_a, dy, lyren::tr(period_keys[pi]), t.accent, text::semibold | text::tabular_nums, format_listen_time(period_sec[pi]),
                                 small_format<48>("{}% ({})", pct, std::string_view(plays_t)), t.text_dim, text::tabular_nums);
                    }
                }

                // Right side: editorial habit identity + spring counters + cross-brushed breakdown strip.
                {
                    ui.push_clip(info_area);
                    Rect info_slide = info_area;
                    Fade info_fade(p, tab_enter(ui, info_slide));
                    const float sx = info_slide.x + 24.f, top_y = info_slide.y + std::lerp(14.f, 20.f, wide_k);

                    const std::string_view habit_key = peak_hour < 6    ? "Midnight listener"
                                                       : peak_hour < 12 ? "Morning rhythm"
                                                       : peak_hour < 18 ? "Afternoon flow"
                                                       : peak_hour < 22 ? "Evening unwind"
                                                                        : "Late-night repeat";
                    ui.label({sx, top_y, iw * 0.58f, 26.f}, lyren::tr(habit_key), t.style(type::title, t.text, text::semibold));
                    if (peak_sec > 0) {
                        const int peak_pct = static_cast<int>(std::lround(static_cast<double>(peak_sec) * 100.0 / static_cast<double>(total_sec)));
                        ui.label({sx + iw * 0.42f, top_y + 4.f, iw * 0.58f, 20.f}, small_format<32>("{:02}:00-{:02}:00 ({}%)", peak_hour, (peak_hour + 1) % 24, peak_pct),
                                 t.style(type::caption, t.accent, text::medium | text::tabular_nums), Align::right);
                    }
                    if (stats.active_days > 0) {
                        const auto active_t = small_trf<32>("Active {}d", stats.active_days);
                        const auto avg_t = small_trf<32>("Avg {}/d", std::string_view(format_listen_time(stats.total_seconds / stats.active_days)));
                        const auto pace = small_format<64>("{}, {}", std::string_view(active_t), std::string_view(avg_t));
                        ui.label({sx, top_y + 29.f, iw, 18.f}, pace, t.style(type::caption, t.text_dim, text::tabular_nums));
                    }

                    const float div1_y = info_area.y + std::lerp(68.f, 78.f, wide_k);
                    p.rect({ix, div1_y, iw, 1.f}, t.line(0.55f));
                    const auto plays_text = grouped(shown_plays), songs_text = grouped(shown_songs), artists_text = grouped(shown_artists);
                    const std::array<std::pair<std::string_view, std::string_view>, 3> pillars{
                        {{lyren::tr("Plays"), plays_text}, {lyren::tr("Songs played"), songs_text}, {lyren::tr("Artists"), artists_text}}};
                    const float cell_w = iw / 3.f;
                    for (size_t i = 0; i < 3; ++i) {
                        const float px = sx + static_cast<float>(i) * cell_w;
                        ui.label({px, div1_y + 12.f, cell_w - 8.f, 16.f}, pillars[i].first, t.style(type::micro, t.text_dim));
                        ui.label({px, div1_y + 30.f, cell_w - 8.f, 26.f}, pillars[i].second, t.style(type::title, t.text, text::semibold | text::tabular_nums));
                    }

                    p.rect({ix, info_area.y + std::lerp(138.f, 154.f, wide_k), iw, 1.f}, t.line(0.55f));
                    ui.label({sx, band3_y, iw, 16.f}, lyren::tr(multi_source ? "By platform" : "Time of day"), t.style(type::micro, t.faint(), text::semibold));

                    const float tile_in = ui.progress(browser_.entered + 0.12, 420.f, ease::emphasized);
                    ui.push_id(ui.id("stats-tiles"));
                    for (size_t i = 0; i < shown_segs; ++i) {
                        const Rect tile{sx + static_cast<float>(i) * (tile_w + tile_gap), strip_y, tile_w, strip_h};
                        const ui::Id tid = ui.id(static_cast<uint64_t>(i));
                        const bool focused = (multi_source ? hovered_source : hovered_period) == static_cast<int>(i);
                        const float hot = ui.anim(tid, focused ? 1.f : 0.f, pace::quick);
                        if (hot > 0.01f) {
                            p.rect(tile.inset(-4.f, -2.f), t.fill(hot * 0.9f), t.radius_s());
                        }
                        const int64_t item_sec = multi_source ? stats.by_source[i].seconds : period_sec[i];
                        const float ratio = std::clamp(static_cast<float>(item_sec) / static_cast<float>(total_sec), 0.f, 1.f);
                        const int pct = static_cast<int>(std::lround(static_cast<double>(item_sec) * 100.0 / static_cast<double>(total_sec)));
                        const std::string_view name = multi_source ? source_by_id(stats.by_source[i].source_id) : lyren::tr(period_keys[i]);
                        const ui::Color dot_col = multi_source ? seg_colors[i] : t.accent.with_alpha(item_sec > 0 ? (0.42f + 0.58f * ratio) : 0.25f);

                        p.rect({tile.x, tile.y + 8.f, 6.f, 6.f}, dot_col, 3.f);
                        const auto pct_txt = small_format<16>("{}%", pct);
                        const auto pct_st = t.style(type::caption, t.text_dim.mix(t.accent, hot), (focused ? text::medium : 0) | text::tabular_nums);
                        const float pw = std::ceil(p.measure(pct_txt, pct_st)) + 2.f;
                        ui.label({tile.x + 11.f, tile.y + 1.f, std::max(0.f, tile.w - 11.f - pw - 4.f), 20.f}, name,
                                 t.style(type::caption, i == 0 ? t.text : t.text_dim.mix(t.text, hot), focused ? text::medium : 0));
                        ui.label({tile.right() - pw, tile.y + 1.f, pw, 20.f}, pct_txt, pct_st, Align::right);

                        const Rect bar_track{tile.x, tile.y + 27.f, tile.w, 3.5f};
                        p.rect(bar_track, t.fill(1.45f), 1.75f);
                        if (const float bw = std::max(item_sec > 0 ? 4.f : 0.f, ui.spring(ui::sub_id(tid, 1), tile.w * ratio, 320.f) * tile_in); bw > 0.5f) {
                            p.rect({bar_track.x, bar_track.y, std::min(bw, bar_track.w), bar_track.h}, dot_col.mix(t.accent, 0.35f * hot), 1.75f);
                        }
                    }
                    ui.pop_id();
                    ui.pop_clip();
                }
                ui.pop_clip();
            }

            y += hero_h + 28.f;
            const double since = std::max(browser_.entered, browser_.tab_since);
            const float rank_x_k = smooth01(split_k / 0.55f), rank_y_k = smooth01((split_k - 0.35f) / 0.65f);
            const float wide_left_w = std::round((body.w - col_gap) * 0.60f);
            const float left_w = std::lerp(body.w, wide_left_w, rank_x_k);
            const float right_x = std::lerp(body.x, body.x + wide_left_w + col_gap, rank_x_k);
            const float right_w = std::lerp(body.w, body.w - col_gap - wide_left_w, rank_x_k);
            const float tab_k = ui.progress(browser_.tab_since, pace::arrive, ease::emphasized);
            const float rank_dx = (1.f - tab_k) * 20.f * static_cast<float>(browser_.tab_direction);
            Fade rank_fade(p, tab_k);
            const Rect clip = ui.clip();

            if (n_tracks > 0) {
                section_heading(ui, body.x + rank_dx, y, left_w, lyren::tr("Most played"), int_text(n_tracks));
                const float list_y = y + 36.f;
                const auto plays_st = t.style(type::label, t.text, text::medium | text::tabular_nums);
                const auto dur_st = t.style(type::caption, t.faint(), text::tabular_nums);
                const auto src_st = t.style(type::caption, t.faint());
                struct RowMeta {
                    SmallText<32> plays;
                    SmallText<24> dur;
                    float pw = 0.f, dw = 0.f;
                    std::string_view src;
                };
                std::array<RowMeta, 15> rows;
                float metric_col_w = 0.f, source_col_w = 0.f;
                const bool show_src = multi_source && left_w >= 430.f;
                for (size_t i = 0; i < n_tracks; ++i) {
                    const auto &item = stats.top_tracks[i];
                    auto &m = rows[i];
                    m.plays = small_trf<32>("{} plays", item.plays);
                    m.dur = format_listen_time(item.seconds);
                    m.pw = p.measure(m.plays, plays_st);
                    m.dw = p.measure(m.dur, dur_st);
                    metric_col_w = std::max({metric_col_w, std::ceil(m.pw), std::ceil(m.dw)});
                    if (show_src) {
                        m.src = source_short_label(env_.providers, item.track.source, item.track.instance);
                        source_col_w = std::max(source_col_w, std::ceil(p.measure(m.src, src_st)) + 22.f);
                    }
                }
                metric_col_w = std::min(metric_col_w + 4.f, 92.f);
                source_col_w = std::min(source_col_w, 90.f);

                ui.push_id(ui.id("stats-tracks"));
                for (size_t i = 0; i < n_tracks; ++i) {
                    const float in = ui.cascade(since, static_cast<int>(i));
                    const Rect row{body.x + rank_dx - 4.f, list_y + static_cast<float>(i) * row_h + (1 - in) * 12.f, left_w + 8.f, row_h};
                    if (row.bottom() < clip.y || row.y > clip.bottom()) {
                        continue;
                    }
                    Fade row_fade(p, in);
                    const Track &track = stats.top_tracks[i].track;
                    const auto &m = rows[i];
                    const ui::Id tid = ui.id(static_cast<uint64_t>(i));
                    const ui::Id play_id = ui::sub_id(tid, 1), like_id = ui::sub_id(tid, 3);
                    const bool on = playback_.is_active(track), pointed = ui.hovering(row) || ui.is_active(tid) || ui.is_active(play_id) || ui.is_active(like_id);
                    const float hot = ui.anim_zero(tid, pointed ? 1.f : 0.f, pace::quick);
                    const float on_k = ui.anim_zero(ui::sub_id(tid, 4), on ? 1.f : 0.f, pace::steady);
                    if (hot > 0 || on_k > 0.01f) {
                        p.rect(row.inset(0, 2), t.fill(hot).mix(t.accent.with_alpha(0.065f + 0.045f * hot), on_k), t.radius_s());
                    }
                    const Rect idx_r{row.x + 4, row.y, 32, row.h};
                    if (hot > 0.01f) {
                        Fade fade(p, hot);
                        ui::Enabled live(ui, pointed, 1.f);
                        if (ui.icon_button(play_id, ui::center(idx_r, 30, 30), on && playback_.playing() ? "pause-fill" : "play-fill", 14)) {
                            playback_.is_current(track) ? playback_.toggle() : playback_.play(stats_.tracks, static_cast<int>(i));
                        }
                    }
                    if (const float rest_a = 1.f - hot; rest_a > 0.01f) {
                        if (on_k > 0.01f) {
                            Fade fade(p, rest_a * on_k);
                            live_equalizer(ui, ui::sub_id(tid, 2), ui::center(idx_r, 14, 14), t.accent);
                        }
                        if (on_k < 0.99f) {
                            Fade fade(p, rest_a * (1.f - on_k));
                            ui.label(idx_r, int_text(i + 1), t.style(type::label, i < 3 ? t.accent : t.faint(), (i < 3 ? text::semibold : 0) | text::tabular_nums), Align::center);
                        }
                    }
                    const Rect art{idx_r.right() + 4, row.y + (row.h - 40) / 2, 40, 40};
                    cover(ui, art, track.cover, t.radius_s());

                    const float metric_right = row.right() - 10.f;
                    p.text(metric_right - std::min(m.pw, metric_col_w), row.y + 25.f, m.plays, plays_st, metric_col_w);
                    p.text(metric_right - std::min(m.dw, metric_col_w), row.y + 43.f, m.dur, dur_st, metric_col_w);

                    float right_edge = metric_right - metric_col_w - 8.f;
                    const bool liked = library_.liked(track);
                    if (const float heart_a = liked ? 1.f : hot; heart_a > 0.01f) {
                        Fade fade(p, heart_a);
                        ui::Enabled live(ui, liked || pointed, 1.f);
                        heart(ui, like_id, {right_edge - 32.f, row.y + (row.h - 32.f) / 2, 32.f, 32.f}, track, 16, &toggled_like);
                    }
                    right_edge -= 36.f;
                    if (source_col_w > 0.f) {
                        const float sx0 = right_edge - source_col_w;
                        p.icon(platform(track.source).logo, {sx0, row.y + (row.h - 14.f) / 2, 14.f, 14.f}, src_st.color);
                        ui.label({sx0 + 18.f, row.y, source_col_w - 18.f, row.h}, m.src, src_st);
                        right_edge -= source_col_w + 12.f;
                    }
                    const float tx = art.right() + 12.f, tw = std::max(0.f, right_edge - tx);
                    p.text(tx, row.y + 25.f, track.title, t.style(type::body, t.text.mix(t.accent, on_k), on ? text::medium : 0), tw);
                    p.text(tx, row.y + 43.f, track.artist, t.style(type::caption, t.text_dim), tw);

                    const auto it = ui.interact(tid, row);
                    if (it.double_clicked) {
                        playback_.play(stats_.tracks, static_cast<int>(i));
                    } else if (it.right_clicked) {
                        shell_.tracks.menu(ui, it.px, it.py, stats_.tracks, static_cast<int>(i));
                    }
                }
                ui.pop_id();
            }

            if (n_artists > 0) {
                const float artists_y = std::lerp(tracks_block_h > 0 ? y + tracks_block_h + 26.f : y, y, rank_y_k);
                section_heading(ui, right_x + rank_dx, artists_y, right_w, lyren::tr("Top artists"), int_text(n_artists));
                const float list_y = artists_y + 36.f;
                const auto dur_st = t.style(type::label, t.text, text::medium | text::tabular_nums);
                const auto sub_st = t.style(type::caption, t.text_dim, text::tabular_nums);
                std::array<std::pair<SmallText<24>, float>, 10> durs;
                float dur_col_w = 0.f;
                for (size_t i = 0; i < n_artists; ++i) {
                    durs[i].first = format_listen_time(stats.top_artists[i].seconds);
                    durs[i].second = p.measure(durs[i].first, dur_st);
                    dur_col_w = std::max(dur_col_w, std::ceil(durs[i].second));
                }
                dur_col_w = std::min(dur_col_w + 4.f, 88.f);

                const int64_t top_artist_sec = std::max<int64_t>(1, stats.top_artists.front().seconds);
                ui.push_id(ui.id("stats-artists"));
                for (size_t i = 0; i < n_artists; ++i) {
                    const float in = ui.cascade(since, static_cast<int>(i));
                    const Rect row{right_x + rank_dx - 4.f, list_y + static_cast<float>(i) * row_h + (1 - in) * 12.f, right_w + 8.f, row_h};
                    if (row.bottom() < clip.y || row.y > clip.bottom()) {
                        continue;
                    }
                    Fade row_fade(p, in);
                    const auto &art = stats.top_artists[i];
                    const ui::Id aid = ui.id(static_cast<uint64_t>(i));
                    const bool clickable = !art.artist_id.empty();
                    const auto it = clickable ? ui.interact(aid, row) : ui::Interaction{};
                    if (clickable && it.hovered) {
                        ui.cursor = wl::Cursor::pointer;
                    }
                    const auto [hot, down] = clickable ? ui.feel(aid, it, pace::quick) : ui::Feel{};
                    if (hot > 0) {
                        p.rect(row.inset(down, 2 + down), t.fill(hot), t.radius_s());
                    }
                    ui.label({row.x + 4, row.y, 24, row.h}, int_text(i + 1), t.style(type::label, i < 3 ? t.accent : t.faint(), (i < 3 ? text::semibold : 0) | text::tabular_nums),
                             Align::center);
                    const Rect disc = Rect{row.x + 32.f, row.y + (row.h - 36.f) / 2 - hot, 36.f, 36.f}.inset(down * 0.8f);
                    cover(ui, disc, art.cover, disc.w * 0.5f, "user");

                    const float dur_right = row.right() - 10.f, nx = row.x + 80.f;
                    p.text(dur_right - std::min(durs[i].second, dur_col_w), row.y + 25.f, durs[i].first, dur_st, dur_col_w);
                    p.text(nx, row.y + 25.f, art.name, t.style(type::body, t.text, text::medium), std::max(0.f, dur_right - dur_col_w - nx - 10.f));
                    const auto plays_t = small_trf<32>("{} plays", art.plays);
                    const auto songs_t = art.tracks > 1 ? small_trf<32>("{} songs", art.tracks) : SmallText<32>{};
                    const auto sub =
                        art.tracks > 1 ? small_format<64>("{}, {}", std::string_view(plays_t), std::string_view(songs_t)) : small_format<64>("{}", std::string_view(plays_t));
                    const float sub_w = p.text(nx, row.y + 43.f, sub, sub_st, std::max(0.f, dur_right - nx));

                    if (const float bar_max_w = std::min(96.f, dur_right - (nx + sub_w + 14.f)); bar_max_w >= 28.f) {
                        const float share = std::clamp(static_cast<float>(art.seconds) / static_cast<float>(top_artist_sec), 0.f, 1.f);
                        const float bw = std::max(3.f, ui.spring(ui::sub_id(aid, 1), bar_max_w * share, 300.f) * in);
                        const Rect meter{dur_right - bar_max_w, row.y + 38.f, bar_max_w, 3.f};
                        p.rect(meter, t.fill(1.4f), 1.5f);
                        p.rect({meter.x, meter.y, std::min(bw, meter.w), meter.h}, t.accent.with_alpha(i < 3 ? 0.80f : 0.48f), 1.5f);
                    }
                    if (clickable && it.clicked) {
                        open_artist = Card{.kind = CardKind::artist, .source = art.source, .instance = art.instance, .id = art.artist_id, .title = art.name, .cover = art.cover};
                        last_card_cov_ = disc;
                        last_card_round_ = true;
                    }
                }
                ui.pop_id();
            }
            ui.pop_id();
        }

        ui.pop_clip();
        if (pinned > 0.01f) {
            p.raise(hdr_mark, hdr_end);
        }
        ui.end_scroll();

        if (toggled_like) {
            library_.toggle_like(std::move(*toggled_like));
        }
        if (go_recent) {
            browser_.open(Page::recent);
        } else if (open_artist) {
            open_captured_card(*open_artist);
        }
    }

} // namespace lyren
