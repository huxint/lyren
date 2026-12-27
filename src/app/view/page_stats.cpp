#include "app/view/pages.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <ranges>

#include "app/view/pages_internal.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"

namespace lyren {

    using namespace pages_detail;

    void Pages::stats_page(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);

        const auto &stats = stats_.cache;
        if (env_.store && (stats_.cached_range != stats_.range || stats_.serial != env_.store->stats_serial())) {
            const auto range = stats_.range == 0 ? Store::StatsRange::week : stats_.range == 1 ? Store::StatsRange::month : Store::StatsRange::all;
            stats_.cache = env_.store->listening_stats(range);
            stats_.tracks.clear();
            stats_.tracks.reserve(stats.top_tracks.size());
            for (const auto &ts : stats.top_tracks) {
                stats_.tracks.push_back(ts.track);
            }
            stats_.cached_range = stats_.range;
            stats_.serial = env_.store->stats_serial();
        }

        constexpr size_t ranks = 15;
        constexpr float row_h = 56.f, col_gap = 32.f, dock_h = 56.f;
        constexpr float block_h = 164.f, source_step = 48.f;
        const float hero_pad = std::clamp(body.w * 0.05f, 16.f, 24.f), inner_w = body.w - 2.f * hero_pad, figures_w = std::min(t.fs(264.f), inner_w);
        const std::array<std::string_view, 3> range_labels{lyren::tr("7 days"), lyren::tr("30 days"), lyren::tr("All time")};
        const size_t range_cur = static_cast<size_t>(std::clamp(stats_.range, 0, 2));
        const auto range_st = t.style(type::label, t.text, text::medium);
        const float seg_w = std::clamp(std::ceil(p.measure(range_labels[range_cur], range_st)) + 46.f, std::min(76.f, body.w), std::min(168.f, body.w));
        const auto recent_lbl = lyren::tr("Recently played");
        const float recent_full_w = ui.button_width(recent_lbl, true);

        const uint64_t visit = browser_.route().serial;
        const bool new_visit = stats_.visit != visit;
        const bool two_col = stats_.two_col.update(body.w, t.fs(840.f), 12.f, false, new_visit);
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
        // Going wide, the chart first clears the figures' column and then moves up beside them.
        const float hero_x = smooth01(wide_k / 0.55f), hero_y = smooth01((wide_k - 0.35f) / 0.65f);
        // At intermediate widths the three counts fit beside the duration, above the chart.
        const float beside = (1.f - hero_x) * ui.spring(ui.id("stats-counts-beside"), inner_w >= t.fs(492.f) ? 1.f : 0.f, 300.f);
        const float chart_dy = (1.f - hero_y) * (block_h + 28.f - 70.f * beside);
        const float chart_w = inner_w - (figures_w + 40.f) * hero_x, gap = std::clamp(chart_w * 0.05f, 12.f, 20.f);
        const size_t n_sources = stats.by_source.size();
        const size_t capacity = static_cast<size_t>(std::clamp((chart_w + gap) / (t.fs(98.f) + gap), 1.f, 4.f));
        const size_t source_rows = std::max(1uz, (n_sources + capacity - 1) / capacity);
        const float platforms_k = ui.anim(ui.id("stats-platforms"), n_sources > 1 ? 1.f : 0.f, pace::glide);
        const float platform_h = std::lerp(94.f, 70.f, hero_y) + source_step * static_cast<float>(source_rows - 1);
        const float hero_h = 2.f * hero_pad + chart_dy + block_h + platforms_k * platform_h;

        const size_t n_tracks = std::min(stats.top_tracks.size(), ranks), n_artists = std::min(stats.top_artists.size(), ranks);
        const float split_k = n_tracks && n_artists ? wide_k : 0.f;
        const float tracks_block_h = n_tracks ? 36.f + static_cast<float>(n_tracks) * row_h : 0.f;
        const float artists_block_h = n_artists ? 36.f + static_cast<float>(n_artists) * row_h : 0.f;
        const float stacked_h = tracks_block_h + artists_block_h + (n_tracks && n_artists ? 26.f : 0.f);
        const float lists_h = std::lerp(stacked_h, std::max(tracks_block_h, artists_block_h), split_k);
        const float content_h = 28.f + hdr_h + (stats.total_plays == 0 ? 280.f : hero_h + 28.f + lists_h + 28.f);

        const float off = ui.begin_scroll(ui.id("stats-scroll"), r, content_h);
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
        {
            const ui::Id rid = ui.id("stats-range");
            const auto it = ui.interact(rid, seg_r);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const auto [hot, down] = ui.feel(rid, it, pace::quick);
            const Rect box = seg_r.inset(down);
            p.rect(box, t.fill(1 + 0.75f * hot), t.round(box.h));
            ui.label({box.x + 14, box.y, std::max(0.f, box.w - 44), box.h}, range_labels[range_cur], range_st);
            p.icon("chevron-down", {box.right() - 24, box.y + (box.h - 12) / 2, 12, 12}, t.text_dim.mix(t.text, hot));
            if (it.clicked) {
                std::vector<ui::MenuItem> menu;
                menu.reserve(range_labels.size());
                for (size_t i = 0; i < range_labels.size(); ++i) {
                    menu.push_back({.label = std::string(range_labels[i]),
                                    .action =
                                        [this, idx = static_cast<int>(i)] {
                                            if (stats_.range != idx) {
                                                browser_.tab_direction = idx > stats_.range ? 1 : -1;
                                                browser_.tab_since = env_.now();
                                                stats_.range = idx;
                                                env_.redraw();
                                            }
                                        },
                                    .checked = i == range_cur});
                }
                ui.open_menu(stacked_hdr ? seg_r.x : seg_r.right(), seg_r.bottom() + 6, std::move(menu), !stacked_hdr);
            }
        }

        auto play_count = [](int n) {
            return small_trf<32>(n == 1 ? "{} play" : "{} plays", n);
        };
        if (pinned > 0.01f) {
            Fade pf(p, pinned);
            const auto dock_title = lyren::tr("Listening stats");
            const auto dock_st = t.style(type::heading, t.text, text::semibold);
            const float dtw = std::ceil(p.measure(dock_title, dock_st)) + 2.f;
            const float dock_avail = std::max(0.f, recent_r.x - body.x - 16.f);
            ui.label({body.x, r.y, std::min(dtw, dock_avail), dock_h}, dock_title, dock_st);
            if (stats.total_plays > 0 && dock_avail > dtw + 90.f) {
                const auto plays_t = play_count(stats.total_plays);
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

            const auto note = t.style(type::caption, t.text_dim, text::tabular_nums);
            const int64_t total_sec = std::max<int64_t>(1, stats.total_seconds);
            auto percent = [&](int64_t seconds) {
                return small_format<8>("{}%", std::lround(static_cast<double>(seconds) * 100.0 / static_cast<double>(total_sec)));
            };
            // Figures count up when the page opens and glide to their next value when the range changes.
            const float roll_in = ui.progress(browser_.entered, 540.f);
            auto roll = [&](std::string_view id, int64_t value) {
                return std::llround(std::max(0.0, ui.spring_d(ui.id(id), static_cast<double>(value), 320.f) * roll_in));
            };

            const float hero_in = ui.cascade(browser_.entered, 0);
            const Rect hero{body.x, y + (1.f - hero_in) * 10.f, body.w, hero_h};
            const Rect clip = ui.clip();
            if (hero.bottom() >= clip.y && hero.y <= clip.bottom()) {
                Fade hero_fade(p, hero_in);
                p.rect(hero, t.card_bg(), t.radius_l());
                ui.push_clip(hero);
                const float x = hero.x + hero_pad, right = hero.right() - hero_pad, top = hero.y + hero_pad;

                // How much: the time as the one large figure, with quiet units.
                ui.label({x, top, figures_w, 18.f}, lyren::tr("Listening time"), note);
                float pen = x;
                const auto total = format_listen_time(roll("roll-sec", stats.total_seconds));
                auto is_digit = [](char c) {
                    return c >= '0' && c <= '9';
                };
                for (auto part : std::string_view(total) | std::views::chunk_by([&](char l, char r) {
                                     return is_digit(l) == is_digit(r);
                                 })) {
                    const std::string_view run(part);
                    pen += p.text(pen, top + 62.f, run,
                                  is_digit(run.front()) ? t.style(type::numeral, t.text, text::semibold | text::tabular_nums) : t.style(type::title, t.text_dim, text::medium),
                                  std::max(0.f, right - pen));
                }
                if (stats.active_days > 0) {
                    const auto active_t = small_trf<32>("Active {}d", stats.active_days);
                    const auto avg_t = small_trf<32>("Avg {}/d", std::string_view(format_listen_time(stats.total_seconds / stats.active_days)));
                    ui.label({x, top + 76.f, figures_w, 18.f}, small_format<64>("{}, {}", std::string_view(active_t), std::string_view(avg_t)), note);
                }
                const std::array<std::pair<std::string_view, SmallText<16>>, 3> counts{{
                    {lyren::tr("Plays"), grouped(static_cast<int>(roll("roll-plays", stats.total_plays)))},
                    {lyren::tr("Songs"), grouped(static_cast<int>(roll("roll-songs", stats.unique_tracks)))},
                    {lyren::tr("Artists"), grouped(static_cast<int>(roll("roll-artists", stats.unique_artists)))},
                }};
                const float count_x = x + figures_w * beside, count_y = top + block_h - 46.f - 94.f * beside;
                const float count_w = (std::lerp(inner_w, figures_w, hero_x) - figures_w * beside) / static_cast<float>(counts.size());
                for (const auto &[i, count] : std::views::enumerate(counts)) {
                    const float cx = count_x + static_cast<float>(i) * count_w;
                    ui.label({cx, count_y, count_w - 8.f, 18.f}, count.first, note);
                    ui.label({cx, count_y + 20.f, count_w - 8.f, 26.f}, count.second, t.style(type::title, t.text, text::semibold | text::tabular_nums));
                }

                // When: the day in 24 bars, grouped into the quarters named under them.
                const std::array quarter_names{lyren::tr("Dawn"), lyren::tr("Morning"), lyren::tr("Afternoon"), lyren::tr("Night")};
                const auto name_st = t.style(type::caption, t.text);
                const float chart_x = right - chart_w, chart_y = top + chart_dy;
                const float quarter_w = (chart_w - 3.f * gap) / 4.f, bar_gap = std::min(4.f, quarter_w * 0.05f), slot = (quarter_w + bar_gap) / 6.f, bar_w = slot - bar_gap;
                std::array<float, 4> name_widths;
                std::ranges::transform(quarter_names, name_widths.begin(), [&](std::string_view name) {
                    return p.measure(name, name_st);
                });
                const float widest_name = std::ranges::max(name_widths);
                const bool stacked_legend = widest_name + 7.f + p.measure("100%", note) > quarter_w;
                const float bars_y = chart_y + 34.f, base = chart_y + block_h - (stacked_legend ? 46.f : 28.f);
                std::array<int64_t, 4> quarter_sec{};
                std::array<int, 4> quarter_plays{};
                for (size_t h = 0; h < 24; ++h) {
                    quarter_sec[h / 6] += stats.by_hour[h];
                    quarter_plays[h / 6] += stats.plays_by_hour[h];
                }
                const auto peak = static_cast<size_t>(std::ranges::max_element(stats.by_hour) - stats.by_hour.begin());
                const int64_t peak_sec = std::max<int64_t>(1, stats.by_hour[peak]);

                std::optional<size_t> hour, quarter;
                if (ui.hovering({chart_x, bars_y, chart_w, chart_y + block_h - bars_y})) {
                    const float at = ui.input().x - chart_x;
                    const auto q = static_cast<size_t>(at / (quarter_w + gap));
                    if (const float within = at - static_cast<float>(q) * (quarter_w + gap); within < quarter_w) {
                        if (ui.input().y < base) {
                            hour = q * 6 + static_cast<size_t>(within / slot);
                        } else {
                            quarter = q;
                        }
                    }
                }
                auto readout = [&](std::string_view when, int64_t seconds, std::string_view aside) {
                    const auto detail = small_format<48>("{} ({})", std::string_view(format_listen_time(seconds)), aside);
                    ui.label({chart_x, chart_y, chart_w, 18.f}, detail, note, Align::right);
                    const auto when_st = t.style(type::caption, t.text, text::medium | text::tabular_nums);
                    const float when_w = chart_w - p.measure(detail, note) - 10.f;
                    ui.label({chart_x, chart_y, when_w, 18.f}, when, when_st, Align::right);
                    const auto title = lyren::tr("Time of day");
                    if (p.measure(title, note) + 12.f + p.measure(when, when_st) <= when_w) {
                        ui.label({chart_x, chart_y, chart_w, 18.f}, title, note);
                    }
                };
                if (hour) {
                    readout(small_format<16>("{:02}:00-{:02}:00", *hour, (*hour + 1) % 24), stats.by_hour[*hour], play_count(stats.plays_by_hour[*hour]));
                } else if (quarter) {
                    readout(quarter_names[*quarter], quarter_sec[*quarter], play_count(quarter_plays[*quarter]));
                } else {
                    readout(small_trf<32>("Peak {:02}:00", peak), stats.by_hour[peak], percent(stats.by_hour[peak]));
                }
                ui.push_id(ui.id("stats-hours"));
                for (size_t h = 0; h < 24; ++h) {
                    const ui::Id bar = ui.id(static_cast<uint64_t>(h));
                    const float grow = ui.progress(browser_.entered + 0.01 * static_cast<double>(h), 420.f);
                    const float height = std::max(3.f, ui.spring(bar, (base - bars_y) * static_cast<float>(stats.by_hour[h]) / static_cast<float>(peak_sec), 320.f) * grow);
                    const float lit = ui.anim(ui::sub_id(bar, 1), hour ? h == *hour : quarter ? h / 6 == *quarter : h == peak, pace::quick);
                    const float round = std::min(4.f, bar_w * 0.3f);
                    p.rect({chart_x + static_cast<float>(h / 6) * (quarter_w + gap) + static_cast<float>(h % 6) * slot, base - height, bar_w, height},
                           stats.by_hour[h] > 0 ? t.accent.with_alpha(std::lerp(0.42f, 1.f, lit)) : t.fill(1.5f).mix(t.accent, lit), {round, round, 1.f, 1.f});
                }
                ui.pop_id();
                for (size_t q = 0; q < 4; ++q) {
                    const Rect cell{chart_x + static_cast<float>(q) * (quarter_w + gap), base + 10.f, quarter_w, 18.f};
                    if (widest_name > quarter_w) {
                        ui.label(cell, small_format<8>("{:02}:00", q * 6), t.style(type::caption, t.text, text::tabular_nums));
                    } else {
                        ui.label(cell, quarter_names[q], name_st);
                    }
                    const float dx = stacked_legend ? 0.f : name_widths[q] + 7.f;
                    ui.label({cell.x + dx, cell.y + (stacked_legend ? cell.h : 0.f), cell.w - dx, cell.h}, percent(quarter_sec[q]), note);
                }

                // Balance the sources across rows so the last few platforms keep their names and shares.
                if (platforms_k > 0.01f && n_sources > 1) {
                    Fade fade(p, platforms_k);
                    const float band = chart_y + block_h + 20.f, tiles_y = band + std::lerp(44.f, 20.f, hero_y);
                    const size_t columns = (n_sources + source_rows - 1) / source_rows;
                    const float step = (chart_w + gap) / static_cast<float>(columns), tile_w = step - gap;
                    p.rect({x, band, right - x, 1.f}, t.line(0.65f));
                    ui.label({x, band + 20.f, figures_w, 18.f}, lyren::tr("By platform"), note);
                    ui.push_id(ui.id("stats-platforms"));
                    for (size_t i = 0; i < n_sources; ++i) {
                        const auto &source = stats.by_source[i];
                        const Rect tile{chart_x + static_cast<float>(i % columns) * step, tiles_y + static_cast<float>(i / columns) * source_step, tile_w, 30.f};
                        const ui::Id tid = ui.id(source.source_id);
                        const auto share = percent(source.seconds);
                        const float share_w = p.measure(share, note);
                        float name_x = tile.x;
                        std::string_view name = source.source_id;
                        const auto key = parse_source_key(source.source_id);
                        if (key) {
                            name = source_short_label(env_.providers, key->source, key->instance);
                            p.icon(platform(key->source).logo, {tile.x, tile.y + 2.f, 14.f, 14.f}, t.text_dim);
                            name_x += 20.f;
                        }
                        if (ui.hovering(tile)) {
                            const auto plays = play_count(source.plays);
                            ui.tooltip(tid, tile, small_format<128>("{}: {} ({})", name, std::string_view(format_listen_time(source.seconds)), std::string_view(plays)));
                        }
                        ui.label({name_x, tile.y, tile.right() - share_w - 8.f - name_x, 18.f}, name, t.style(type::caption, t.text));
                        ui.label({tile.x, tile.y, tile.w, 18.f}, share, note, Align::right);
                        const Rect track{tile.x, tile.y + 25.f, tile.w, 4.f};
                        p.rect(track, t.fill(1.5f), 2.f);
                        p.rect({track.x, track.y, std::max(4.f, ui.spring(tid, tile.w * static_cast<float>(source.seconds) / static_cast<float>(total_sec), 320.f) * roll_in),
                                track.h},
                               t.accent.with_alpha(0.7f), 2.f);
                    }
                    ui.pop_id();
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
            if (n_tracks && y <= clip.bottom() && y + tracks_block_h + 12.f >= clip.y) {
                section_heading(ui, body.x + rank_dx, y, left_w, lyren::tr("Most played"));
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
                std::array<RowMeta, ranks> rows;
                float metric_col_w = 0.f, source_col_w = 0.f;
                const bool show_src = stats.by_source.size() > 1 && left_w >= 430.f, show_album = left_w >= 620.f;
                for (size_t i = 0; i < n_tracks; ++i) {
                    const auto &item = stats.top_tracks[i];
                    auto &m = rows[i];
                    m.plays = play_count(item.plays);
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
                            ui.label(idx_r, int_text(i + 1), t.style(type::label, i < 3 ? t.accent : t.faint(), (i < 3 ? text::semibold : 0) | text::tabular_nums));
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
                    const float tx = art.right() + 12.f;
                    if (show_album) {
                        const float album_x = tx + std::round((right_edge - tx) * 0.58f);
                        ui.label({album_x, row.y, right_edge - album_x, row.h}, track.album, t.style(type::label, t.text_dim));
                        right_edge = album_x - 16.f;
                    }
                    const float tw = std::max(0.f, right_edge - tx);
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

            const float artists_y = std::lerp(n_tracks ? y + tracks_block_h + 26.f : y, y, rank_y_k);
            if (n_artists && artists_y <= clip.bottom() && artists_y + artists_block_h + 12.f >= clip.y) {
                section_heading(ui, right_x + rank_dx, artists_y, right_w, lyren::tr("Top artists"));
                const float list_y = artists_y + 36.f;
                const auto dur_st = t.style(type::label, t.text, text::medium | text::tabular_nums);
                const auto sub_st = t.style(type::caption, t.text_dim, text::tabular_nums);
                std::array<std::pair<SmallText<24>, float>, ranks> durs;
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
                    ui.label({row.x + 4, row.y, 28, row.h}, int_text(i + 1), t.style(type::label, i < 3 ? t.accent : t.faint(), (i < 3 ? text::semibold : 0) | text::tabular_nums));
                    const Rect disc = Rect{row.x + 32.f, row.y + (row.h - 36.f) / 2 - hot, 36.f, 36.f}.inset(down * 0.8f);
                    cover(ui, disc, art.cover, disc.w * 0.5f, "user");

                    const float dur_right = row.right() - 10.f, nx = row.x + 80.f;
                    p.text(dur_right - std::min(durs[i].second, dur_col_w), row.y + 25.f, durs[i].first, dur_st, dur_col_w);
                    p.text(nx, row.y + 25.f, art.name, t.style(type::body, t.text, text::medium), std::max(0.f, dur_right - dur_col_w - nx - 10.f));
                    const auto plays_t = play_count(art.plays);
                    const auto songs_t = art.tracks > 1 ? small_trf<32>("{} songs", art.tracks) : SmallText<32>{};
                    const auto sub =
                        art.tracks > 1 ? small_format<64>("{}, {}", std::string_view(plays_t), std::string_view(songs_t)) : small_format<64>("{}", std::string_view(plays_t));
                    const float sub_w = p.text(nx, row.y + 43.f, sub, sub_st, std::max(0.f, dur_right - nx));

                    if (const float bar_max_w = std::min(96.f, dur_right - (nx + sub_w + 14.f)); bar_max_w >= 28.f) {
                        const float share = std::clamp(static_cast<float>(art.seconds) / static_cast<float>(top_artist_sec), 0.f, 1.f);
                        const float bw = std::max(3.f, ui.spring(ui::sub_id(aid, 1), bar_max_w * share, 300.f) * in);
                        const Rect meter{dur_right - bar_max_w, row.y + 38.f, bar_max_w, 3.f};
                        p.rect(meter, t.fill(1.4f), 1.5f);
                        p.rect({meter.x, meter.y, std::min(bw, meter.w), meter.h}, t.accent.with_alpha(0.7f), 1.5f);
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
