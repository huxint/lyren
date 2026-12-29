#include "app/view/pages.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <inplace_vector>
#include <ranges>

#include "app/model/browser.hpp"
#include "app/model/library.hpp"
#include "app/model/playback.hpp"
#include "app/view/dialogs.hpp"
#include "app/view/pages_internal.hpp"
#include "app/view/shell.hpp"
#include "app/view/tracks.hpp"
#include "core/i18n.hpp"
#include "local/local.hpp"

namespace lyren {

    using namespace pages_detail;

    void Pages::toplist_page(ui::Ui &ui, Rect r) {
        const Listing &res = shelf().toplists;
        const Rect body = page_frame(r);
        const CardGrid g(ui, ui.id("top-cards"), body.w);
        const float off = ui.begin_scroll(ui.id("toplists"), r, 28 + 82 + g.height(res.cards.size()) + 32);
        const float y = r.y + 28 - off;
        page_title(ui, body, y, lyren::tr("Charts"), lyren::tr("Official charts, updated daily or weekly"));
        if (!page_status(ui, {body.x, y + 82, body.w, r.bottom() - y - 82}, res.loading, res.error, false, Placeholder::cards)) {
            const Rect top_r{body.x, y + 82, body.w, 0};
            bool play = false;
            if (int i = card_grid(ui, top_r, ui.id("top-cards"), res.cards, false, std::max(browser_.entered + 0.04, res.since), &play); i >= 0) {
                open_grid_card(ui, top_r, ui.id("top-cards"), res.cards, i, false, play);
            }
        }
        ui.end_scroll();
    }

    void Pages::square_page(ui::Ui &ui, Rect r) {
        if (browser_.active() == Source::subsonic && !signed_in()) {
            const Rect body = page_frame(r);
            page_title(ui, body, r.y + 28, lyren::tr("Browse"), lyren::tr(env_.source_name(browser_.active_key())));
            page_status(ui, {r.x, r.y + 100, r.w, r.h - 100}, false, "", true);
            return;
        }
        auto &lib = shelf();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);
        const CardGrid g(ui, ui.id("square-cards"), body.w);
        constexpr float chips_y = 82, grid_y = chips_y + 52;
        const float content = 28 + grid_y + std::max(g.height(lib.square.cards.size()), 120.f) + (lib.square.more() ? 64 : 32);
        const float off = ui.begin_scroll(ui.id("square"), r, content);
        const float y = r.y + 28 - off;
        page_title(ui, body, y, lyren::tr("Browse"), lyren::tr("Explore playlists by category"));

        // The popular categories as far as they fit, the picked one among them, the rest behind More categories.
        const Category all;
        std::inplace_vector<const Category *, 32> categories;
        categories.push_back(&all);
        if (!lib.category.id.empty() && std::ranges::find(lib.categories.hot, lib.category.id, &Category::id) == lib.categories.hot.end()) {
            categories.push_back(&lib.category);
        }
        for (const auto &category : lib.categories.hot) {
            if (categories.size() < categories.capacity()) {
                categories.push_back(&category);
            }
        }
        const bool can_sort = provider().capabilities.square_sort;
        const std::array<std::string_view, 2> sort_labels{lyren::tr("Popular"), lyren::tr("Newest")};
        float sort_w = 0.f;
        if (can_sort && body.w >= 360.f) {
            const auto sst = t.style(type::label, {}, text::medium);
            sort_w = std::ceil(ui.painter().measure(sort_labels[0], sst)) + std::ceil(ui.painter().measure(sort_labels[1], sst)) + 44.f;
            int sort_idx = lib.square_newest ? 1 : 0;
            if (ui.segmented(ui.id("square-sort"), {body.right() - sort_w, y + chips_y, sort_w, 30.f}, sort_labels, sort_idx, true)) {
                library_.set_square_sort(browser_.active_key(), sort_idx == 1);
            }
        }
        const float chips_right = sort_w > 0.f ? body.right() - sort_w - 12.f : body.right();

        float x = body.x;
        const float more_w = lib.categories.groups.empty() ? 0 : ui.chip_width(lyren::tr("More categories"), true);
        const Category *picked = nullptr;
        ui.push_id(ui.id("square-chips"));
        for (const Category *category : categories) {
            const auto name = category->id.empty() ? lyren::tr("All") : std::string_view(category->name);
            const float w = ui.chip_width(name);
            if (x + w + 8 + more_w > chips_right) {
                break;
            }
            if (ui.chip(ui.id(category->id), {x, y + chips_y, w, 30}, name, category->id == lib.category.id)) {
                picked = category;
            }
            x += w + 8;
        }
        if (more_w > 0 && ui.chip(ui.id("more-categories"), {x, y + chips_y, more_w, 30}, lyren::tr("More categories"), false, "chevron-down")) {
            ui.open_modal(600, 480, [this](ui::Ui &u, Rect m) {
                categories_modal(u, m);
            });
        }
        ui.pop_id();
        if (picked) {
            library_.set_category(browser_.active_key(), *picked);
        }

        const float gy = y + grid_y;
        if (!page_status(ui, {body.x, gy, body.w, std::max(120.f, r.bottom() - gy)}, lib.square.loading && lib.square.cards.empty(),
                         lib.square.cards.empty() ? lib.square.error : std::string_view{}, false, Placeholder::cards)) {
            const double since = std::max({browser_.entered + 0.04, lib.square_since, lib.square.since});
            const Rect sq_r{body.x, gy, body.w, 0};
            bool play = false;
            if (int i = card_grid(ui, sq_r, ui.id("square-cards"), lib.square.cards, false, since, &play); i >= 0) {
                open_grid_card(ui, sq_r, ui.id("square-cards"), lib.square.cards, i, false, play);
            }
            const float end = gy + g.height(lib.square.cards.size());
            if (lib.square.loading) {
                ui.spinner(ui::center({body.x, end, body.w, 64}, 20, 20), t.text_dim, 2);
            } else if (end < r.bottom() + 400) {
                library_.load_square(browser_.active_key());
            }
        }
        ui.end_scroll();
    }

    void Pages::fm_page(ui::Ui &ui, Rect r) {
        auto &lib = shelf();
        const auto &t = ui.theme();
        const Rect frame = page_frame(r);
        page_title(ui, frame, r.y + 28, lyren::tr(provider().radio_title), lyren::tr("Tuned to what you play"));
        const auto &modes = provider().radio_modes;
        float below_y = r.y + 94;
        if (!modes.empty() && signed_in()) {
            const int cur_mode = std::clamp(lib.radio_mode, 0, static_cast<int>(modes.size()) - 1);
            float modes_w = 0;
            for (size_t i = 0; i < modes.size(); ++i) {
                modes_w += ui.chip_width(lyren::tr(modes[i].label)) + (i ? 6.f : 0.f);
            }
            const float bar_y = r.y + 96;
            if (modes_w <= frame.w) {
                float cx = frame.x;
                ui.push_id(ui.id("fm-modes"));
                for (size_t i = 0; i < modes.size(); ++i) {
                    const auto lbl = lyren::tr(modes[i].label);
                    const float cw = ui.chip_width(lbl);
                    if (ui.chip(ui.id(static_cast<uint64_t>(i)), {cx, bar_y, cw, 28}, lbl, static_cast<int>(i) == cur_mode)) {
                        library_.set_radio_mode(browser_.active_key(), static_cast<int>(i), playback_.radio(browser_.active_key()));
                    }
                    cx += cw + 6;
                }
                ui.pop_id();
            } else {
                const auto cur_lbl = lyren::tr(modes[static_cast<size_t>(cur_mode)].label);
                const float cw = std::min(ui.chip_width(cur_lbl, true), frame.w);
                const Rect pill{frame.x, bar_y, cw, 28};
                if (ui.chip(ui.id("fm-mode-menu"), pill, cur_lbl, true, "chevron-down")) {
                    std::vector<ui::MenuItem> items;
                    items.reserve(modes.size());
                    for (size_t i = 0; i < modes.size(); ++i) {
                        items.push_back({.label = std::string(lyren::tr(modes[i].label)),
                                         .action =
                                             [this, i] {
                                                 library_.set_radio_mode(browser_.active_key(), static_cast<int>(i), playback_.radio(browser_.active_key()));
                                             },
                                         .checked = static_cast<int>(i) == cur_mode});
                    }
                    ui.open_menu(pill.x, pill.bottom() + 6, std::move(items));
                }
            }
            below_y = r.y + 134;
        }
        const Rect below{r.x, below_y, r.w, std::max(0.f, r.bottom() - below_y)};
        if (page_status(ui, below, lib.radio_loading && lib.radio.empty(), lib.radio.empty() ? lib.radio_error : std::string_view{}, !signed_in())) {
            return;
        }
        if (lib.radio.empty()) {
            return;
        }
        lib.radio_pos = std::min(lib.radio_pos, static_cast<int>(lib.radio.size()) - 1);
        const Track &track = lib.radio[static_cast<size_t>(lib.radio_pos)];
        const bool on_air = playback_.radio(browser_.active_key()) && playback_.is_current(track);
        const bool active = on_air && playback_.playing();
        const bool can_dislike = provider().capabilities.radio_dislike;
        const bool can_like = provider(track).capabilities.likes;
        const bool has_upcoming = static_cast<size_t>(lib.radio_pos + 1) < lib.radio.size();

        // Hysteresis keeps resizing near the breakpoint from flipping between stacked and side-by-side layouts.
        if (below.h < 352.f && r.w >= 472.f) {
            fm_.wide = true;
        } else if (below.h > 368.f || r.w < 448.f) {
            fm_.wide = false;
        }
        const float wide_k = ui.spring(ui.id("fm-wide"), fm_.wide ? 1.f : 0.f, 380.f);
        const float compact_k = ui.spring(ui.id("fm-compact"), below.h < 360.f ? 1.f : 0.f, 320.f);

        struct FmLayout {
            Rect cov, title, sub, next_label, play, like, dislike, next;
            bool has_next = false;
        };

        auto make_wide = [&] {
            FmLayout l;
            const float art = std::clamp(std::min(below.h - 36.f, r.w * 0.34f), 96.f, 200.f);
            constexpr float gap = 28.f;
            const float info_w = std::clamp(r.w - art - gap - 64.f, 180.f, 340.f);
            l.has_next = has_upcoming && below.h >= 172.f;
            const float info_h = l.has_next ? 142.f : 114.f;
            const float group_h = std::max(art, info_h);
            const Rect group = ui::center(below, art + gap + info_w, group_h);
            l.cov = {group.x, group.y + (group_h - art) / 2, art, art};
            const float ix = l.cov.right() + gap;
            const float iy = group.y + (group_h - info_h) / 2;
            l.title = {ix, iy, info_w, 28.f};
            l.sub = {ix, iy + 30.f, info_w, 20.f};
            const float by = iy + 66.f;
            // Preserve the stacked button order (dislike, like, play, next) so buttons glide in formation without crossing.
            float bx = (can_dislike || can_like) ? ix - 10.f : ix;
            if (can_dislike) {
                l.dislike = {bx, by + 4.f, 40.f, 40.f};
                bx += 48.f;
            }
            if (can_like) {
                l.like = {bx, by + 4.f, 40.f, 40.f};
                bx += 52.f;
            } else if (can_dislike) {
                bx += 4.f;
            }
            l.play = {bx, by, 48.f, 48.f};
            l.next = {l.play.right() + 12.f, by + 4.f, 40.f, 40.f};
            l.next_label = {ix, l.play.bottom() + 10.f, info_w, 18.f};
            return l;
        };

        auto make_stacked = [&] {
            FmLayout l;
            const float t_gap = std::lerp(22.f, 10.f, compact_k);
            const float b_gap = std::lerp(88.f, 68.f, compact_k);
            const float v_pad = std::lerp(60.f, 16.f, compact_k);
            const float base_h = b_gap + 48.f;
            const float max_art = std::min(r.w * (r.w < 460.f ? 0.56f : 0.36f), below.h - base_h - v_pad);
            const float size = std::clamp(max_art, 72.f, 320.f);
            l.has_next = has_upcoming && below.h >= size + base_h + 44.f;
            const Rect col = ui::center(below, size, size + base_h + (l.has_next ? 38.f : 0.f));
            l.cov = {col.x, col.y, size, size};
            const float text_w = std::max(0.f, std::min(r.w - 48.f, size + 220.f));
            const float tx = col.x + (size - text_w) / 2;
            l.title = {tx, col.y + size + t_gap, text_w, 28.f};
            l.sub = {tx, l.title.y + 30.f, text_w, 20.f};
            const float by = col.y + size + b_gap, cx = col.x + size / 2;
            l.play = {cx - 24.f, by, 48.f, 48.f};
            l.like = {l.play.x - 52.f, by + 4.f, 40.f, 40.f};
            l.dislike = {can_like ? l.play.x - 104.f : l.play.x - 52.f, by + 4.f, 40.f, 40.f};
            l.next = {l.play.right() + 12.f, by + 4.f, 40.f, 40.f};
            l.next_label = {tx, l.play.bottom() + 20.f, text_w, 18.f};
            return l;
        };

        const FmLayout st = make_stacked();
        const FmLayout wd = make_wide();
        const Rect cov_slot = mix(st.cov, wd.cov, wide_k);
        const Rect play_r = mix(st.play, wd.play, wide_k);
        const Rect like_r = mix(st.like, wd.like, wide_k);
        const Rect dislike_r = mix(st.dislike, wd.dislike, wide_k);
        const Rect next_r = mix(st.next, wd.next, wide_k);
        const float next_a = ui.anim(ui.id("fm-next-a"), (fm_.wide ? wd.has_next : st.has_next) ? 1.f : 0.f, pace::steady);

        // Interpolates text position smoothly from centered (wide_k = 0) to left-aligned (wide_k = 1) with no mid-flight snap.
        auto draw_morphed_label = [&](Rect sr, Rect wr, std::string_view text, const ui::TextStyle &style, float dy = 0.f) {
            const float tw = std::min(ui.painter().measure(text, style), sr.w);
            const float sx = sr.x + std::max(0.f, (sr.w - tw) / 2);
            const float x = std::lerp(sx, wr.x, wide_k);
            const float y = std::lerp(sr.y, wr.y, wide_k) + dy;
            const float w = std::lerp(sr.w - (sx - sr.x), wr.w, wide_k);
            ui.label({x, y, std::max(0.f, w), std::lerp(sr.h, wr.h, wide_k)}, text, style, Align::left);
        };

        const float presence = t.motion > 0 ? ui.spring(ui.id("fm-presence"), active ? 1.f : 0.f, 480) : 1.f;
        const float resting = 0.97f + 0.03f * presence;
        const Rect cov = ui::center(cov_slot, cov_slot.w * resting, cov_slot.h * resting);

        if (fm_.cur.id != track.id || fm_.cur.source != track.source) {
            if (!fm_.cur.id.empty()) {
                fm_.prev = fm_.cur;
                fm_.since = ui.now;
            }
            fm_.cur = track;
        }
        const float change = ui.progress(fm_.since, 360.f, ease::standard);
        if (change < 1.f && !fm_.prev.cover.empty()) {
            cover(ui, cov, fm_.prev.cover, t.radius_l());
        }
        {
            Fade cov_fade(ui.painter(), change);
            cover(ui, cov, track.cover, t.radius_l());
        }
        const ui::Id cov_id = ui.id("fm-cover");
        const auto art_it = ui.interact(cov_id, cov);
        if (art_it.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        if (const float chot = ui.anim_zero(cov_id, art_it.hovered ? 1.f : 0.f, pace::quick); chot > 0.01f) {
            auto &p = ui.painter();
            p.rect(cov, ui::Color{0, 0, 0, 0.24f * chot}, t.radius_l());
            p.icon(active ? "pause-fill" : "play-fill", ui::center(cov, 34, 34), white.with_alpha(0.92f * chot));
        }
        if (art_it.right_clicked) {
            shell_.tracks.menu(ui, art_it.px, art_it.py, lib.radio, lib.radio_pos);
        }

        auto draw_fm_caption = [&](const Track &song, float alpha, float dy) {
            Fade fade(ui.painter(), alpha);
            draw_morphed_label(st.title, wd.title, song.title, t.style(type::title, t.text, text::semibold), dy);
            const auto sub = song.album.empty() ? SmallText<128>{} : small_format<128>("{} · {}", song.artist, song.album);
            draw_morphed_label(st.sub, wd.sub, song.album.empty() ? std::string_view(song.artist) : std::string_view(sub), t.style(type::label, t.text_dim), dy);
        };
        const float out = smooth01(change / 0.45f), in = smooth01((change - 0.25f) / 0.75f);
        if (out < 1.f && !fm_.prev.title.empty()) {
            draw_fm_caption(fm_.prev, 1.f - out, -8.f * out);
        }
        draw_fm_caption(track, in, 8.f * (1.f - in));

        auto next = [&] {
            const auto &key = browser_.active_key();
            if (playback_.radio(key)) {
                playback_.skip(1);
            } else {
                library_.advance_radio(key);
            }
        };
        if (can_like) {
            heart(ui, ui.id("fm-like"), like_r, track, 19);
        }
        if (can_dislike) {
            if (ui.icon_button(ui.id("fm-trash"), dislike_r, "thumbs-down", 19, false, lyren::tr("Not interested"))) {
                library_.dislike_radio(track);
                next();
                return;
            }
        }
        const bool play_clicked = play_morph_button(ui, ui.id("fm-play"), play_r, active, 18, true);
        if (lib.radio_pending && lib.radio_loading) {
            ui.spinner(ui::center(next_r, 18, 18), t.text_dim, 2);
        } else if (ui.icon_button(ui.id("fm-next"), next_r, "skip-forward", 19, false, lyren::tr("Next"))) {
            next();
            return;
        }
        if (next_a > 0.01f && has_upcoming) {
            Fade next_fade(ui.painter(), next_a);
            const Track &upcoming = lib.radio[static_cast<size_t>(lib.radio_pos + 1)];
            draw_morphed_label(st.next_label, wd.next_label, small_format<128>("{}: {} - {}", lyren::tr("Up next"), upcoming.title, upcoming.artist),
                               t.style(type::caption, t.faint()));
        }
        if (play_clicked || art_it.clicked) {
            if (on_air) {
                playback_.toggle();
            } else {
                lib.radio_pending = false;
                playback_.play_radio(browser_.active_key(), lib.radio, lib.radio_pos);
            }
        }
    }

    void Pages::releases_page(ui::Ui &ui, Rect r) {
        if (browser_.active() == Source::subsonic && !signed_in()) {
            const Rect body = page_frame(r);
            page_title(ui, body, r.y + 28, lyren::tr("New releases"), lyren::tr(env_.source_name(browser_.active_key())));
            page_status(ui, {r.x, r.y + 100, r.w, r.h - 100}, false, "", true);
            return;
        }
        auto &lib = shelf();
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);
        page_title(ui, body, r.y + 28, lyren::tr("New releases"), lyren::tr("Latest songs and albums"));

        const Rect tab_bar{body.x, r.y + 96, body.w, 38};
        p.rect({tab_bar.x, tab_bar.bottom() - 1, tab_bar.w, 1}, t.line());
        const std::array<std::string_view, 2> tabs = {lyren::tr("Songs"), lyren::tr("Albums")};
        const std::array enabled = {!provider().release_categories[0].empty(), !provider().release_categories[1].empty()};
        if (page_tabs(ui, ui.id("release-tabs"), {tab_bar.x, tab_bar.y, tab_bar.w - 44, tab_bar.h}, tabs, lib.release_tab, enabled)) {
            library_.load_releases(browser_.active_key());
        }
        const int tab = lib.release_tab;
        Listing &res = lib.releases[tab];
        const Rect refresh_r{tab_bar.right() - 30, tab_bar.y + (tab_bar.h - 30) / 2, 30, 30};
        if (res.loading) {
            ui.spinner(ui::center(refresh_r, 16, 16), t.text_dim, 2);
        } else if (ui.icon_button(ui.id("release-refresh"), refresh_r, "refresh-cw", 16, false, lyren::tr("Refresh"))) {
            library_.set_release_category(browser_.active_key(), lib.release_category[tab]);
        }

        // One calm toolbar row: play controls on the left for Songs, and region filter chips (or a capsule menu when
        // narrow) cleanly aligned beside them.
        const float bar_y = tab_bar.bottom() + 14;
        float filter_x = body.x;
        const auto songs_id = ui.id("release-songs");
        if (tab == 0) {
            const auto songs = shell_.tracks.prepare(songs_id, res.tracks, lib.release_gen[0]);
            filter_x = play_buttons(ui, body.x, bar_y, songs, control::medium, ui.spring(ui.id("rel-compact"), body.w < 540 ? 1.f : 0.f, 240.f)) + 6;
        }
        const auto &categories = provider().release_categories[tab];
        float chips_w = 0;
        for (size_t i = 0; i < categories.size(); ++i) {
            chips_w += ui.chip_width(lyren::tr(categories[i].name)) + (i ? 6.f : 0.f);
        }
        const float avail = body.right() - filter_x;
        if (chips_w <= avail) {
            float cx = tab == 0 ? body.right() - chips_w : body.x;
            ui.push_id(ui.id("release-cats"));
            for (size_t i = 0; i < categories.size(); ++i) {
                const auto name = lyren::tr(categories[i].name);
                const float w = ui.chip_width(name);
                if (ui.chip(ui.id(static_cast<uint64_t>(i)), {cx, bar_y, w, control::medium}, name, static_cast<int>(i) == lib.release_category[tab])) {
                    library_.set_release_category(browser_.active_key(), static_cast<int>(i));
                }
                cx += w + 6;
            }
            ui.pop_id();
        } else {
            const std::string_view category = lyren::tr(categories[lib.release_category[tab]].name);
            const float cw = std::min(ui.chip_width(category, true), std::max(60.f, body.right() - filter_x));
            const Rect pill{tab == 0 ? body.right() - cw : body.x, bar_y, cw, control::medium};
            if (ui.chip(ui.id("release-category"), pill, category, true, "chevron-down")) {
                std::vector<ui::MenuItem> items;
                for (size_t i = 0; i < categories.size(); ++i) {
                    items.push_back({.label = std::string(lyren::tr(categories[i].name)),
                                     .action =
                                         [this, i] {
                                             library_.set_release_category(browser_.active_key(), static_cast<int>(i));
                                         },
                                     .checked = i == static_cast<size_t>(lib.release_category[tab])});
                }
                ui.open_menu(pill.x, pill.bottom() + 6, std::move(items));
            }
        }

        const float top = bar_y + control::medium + 14;
        Rect content{body.x - 12, top, body.w + 24, r.bottom() - top};
        Fade fade(p, tab_enter(ui, content));
        if (res.size() == 0 && page_status(ui, tab ? content.inset(12, 12) : content, res.loading, res.error, false, tab ? Placeholder::cards : Placeholder::rows)) {
            return;
        }
        if (res.loaded && res.size() == 0) {
            return empty(ui, content, tab ? "disc-album" : "music", lyren::tr(tab ? "No albums found" : "No songs here yet"));
        }
        if (tab == 0) {
            const auto songs = shell_.tracks.prepare(songs_id, res.tracks, lib.release_gen[0]);
            shell_.tracks.list(ui, content, songs_id, songs, std::max({browser_.entered, browser_.tab_since, res.since}));
        } else {
            bool near_end = false, play = false;
            if (int i = grid_view(ui, content, ui.id("release-albums"), res.cards, false, std::max({browser_.entered, browser_.tab_since, res.since}), res.more(), near_end, &play);
                i >= 0) {
                if (play) {
                    play_card(res.cards[static_cast<size_t>(i)]);
                } else {
                    open_captured_card(res.cards[static_cast<size_t>(i)]);
                }
            }
            if (near_end) {
                library_.load_releases(browser_.active_key());
            }
        }
    }

    void Pages::collection_page(ui::Ui &ui, Rect r) {
        auto &lib = shelf();
        const Rect body = page_frame(r);
        page_title(ui, body, r.y + 28, lyren::tr("My collection"), lyren::tr("Saved albums and followed artists"));
        if (page_status(ui, {r.x, r.y + 100, r.w, r.h - 100}, false, "", !signed_in())) {
            return;
        }
        const Rect tab_bar{body.x, r.y + 96, body.w, 38};
        ui.painter().rect({tab_bar.x, tab_bar.bottom() - 1, tab_bar.w, 1}, ui.theme().line());
        const std::array<std::string_view, 2> tabs = {lyren::tr("Albums"), lyren::tr("Artists")};
        const std::array enabled = {provider().capabilities.collect_albums, provider().capabilities.follow_artists};
        page_tabs(ui, ui.id("collection-tabs"), {tab_bar.x, tab_bar.y, tab_bar.w - 44, tab_bar.h}, tabs, lib.collection_tab, enabled);
        const Listing &res = lib.collection[lib.collection_tab];
        const Rect refresh_r{tab_bar.right() - 30, tab_bar.y + (tab_bar.h - 30) / 2, 30, 30};
        if (res.loading) {
            ui.spinner(ui::center(refresh_r, 16, 16), ui.theme().text_dim, 2);
        } else if (ui.icon_button(ui.id("collection-refresh"), refresh_r, "refresh-cw", 16, false, lyren::tr("Refresh"))) {
            spawn(library_.load_collection(browser_.active_key()));
        }
        Rect content{body.x - 12, tab_bar.bottom() + 10, body.w + 24, r.bottom() - tab_bar.bottom() - 10};
        Fade fade(ui.painter(), tab_enter(ui, content));
        if (res.cards.empty() &&
            page_status(ui, content.inset(12, 12), res.loading && !res.loaded, res.error, false, lib.collection_tab ? Placeholder::faces : Placeholder::cards)) {
            return;
        }
        if (res.loaded && res.cards.empty()) {
            return empty(ui, content, lib.collection_tab ? "users" : "disc-album", lyren::tr(lib.collection_tab ? "No followed artists yet" : "No saved albums yet"));
        }
        bool near_end = false, play = false;
        const ui::Id id = ui.id(lib.collection_tab ? "collection-artists" : "collection-albums");
        if (int i = grid_view(ui, content, id, res.cards, lib.collection_tab == 1, std::max({browser_.entered, browser_.tab_since, res.since}), false, near_end, &play); i >= 0) {
            if (play) {
                play_card(res.cards[static_cast<size_t>(i)]);
            } else {
                open_captured_card(res.cards[static_cast<size_t>(i)]);
            }
        }
    }

    void Pages::dislikes_page(ui::Ui &ui, Rect r) {
        auto &lib = shelf();
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);
        page_title(ui, body, r.y + 28, lyren::tr("Disliked"), lyren::tr("Manage what you hear in recommendations"));
        if (page_status(ui, {r.x, r.y + 100, r.w, r.h - 100}, false, "", !signed_in())) {
            return;
        }
        const Rect tab_bar{body.x, r.y + 96, body.w, 38};
        p.rect({tab_bar.x, tab_bar.bottom() - 1, tab_bar.w, 1}, t.line());
        const std::array<std::string_view, 3> tabs = {lyren::tr("Songs"), lyren::tr("Artists"), lyren::tr("Styles")};
        const std::array icons = {"music", "mic-vocal", "audio-lines"};
        if (page_tabs(ui, ui.id("dislike-tabs"), {tab_bar.x, tab_bar.y, tab_bar.w - 44, tab_bar.h}, tabs, lib.dislike_tab)) {
            if (!lib.dislikes[lib.dislike_tab]) {
                spawn(library_.load_dislikes(browser_.active_key(), static_cast<DislikeKind>(lib.dislike_tab)));
            }
        }
        const Library::DislikeList none;
        const auto &cached = lib.dislikes[lib.dislike_tab];
        const Library::DislikeList &list = cached ? *cached : none;
        const bool loading = !cached || list.loading;
        const Rect refresh_r{tab_bar.right() - 30, tab_bar.y + (tab_bar.h - 30) / 2, 30, 30};
        if (loading) {
            ui.spinner(ui::center(refresh_r, 16, 16), t.text_dim, 2);
        } else if (ui.icon_button(ui.id("dislike-refresh"), refresh_r, "refresh-cw", 16, false, lyren::tr("Refresh"))) {
            spawn(library_.load_dislikes(browser_.active_key(), static_cast<DislikeKind>(lib.dislike_tab)));
        }
        Rect content{body.x - 12, tab_bar.bottom() + 12, body.w + 24, r.bottom() - tab_bar.bottom() - 20};
        Fade fade(p, tab_enter(ui, content));
        if (!list.error.empty()) {
            page_status(ui, content.inset(12, 0), false, list.error, false);
            return;
        }
        if (list.items.empty()) {
            if (!loading) {
                empty(ui, content.inset(12, 0), "thumbs-down", lyren::tr("Nothing disliked here"));
            } else {
                page_status(ui, content, true, "", false, Placeholder::rows);
            }
            return;
        }
        constexpr float row_h = 68;
        const float off = ui.begin_scroll(ui::sub_id(ui.id("dislikes"), static_cast<uint64_t>(lib.dislike_tab)), content, row_h * static_cast<float>(list.items.size()));
        const size_t first = static_cast<size_t>(off / row_h);
        const size_t last = std::min(list.items.size(), static_cast<size_t>((off + content.h) / row_h) + 1);
        const float restore_w = ui.button_width(lyren::tr("Restore"), true);
        for (size_t i = first; i < last; ++i) {
            const Dislike &item = list.items[i];
            ui.push_id(ui.id(item.id));
            Rect row{content.x, content.y - off + row_h * static_cast<float>(i), content.w, row_h};
            const float k = ui.cascade(std::max({browser_.entered, browser_.tab_since, list.since}), static_cast<int>(i - first), pace::arrive);
            Fade row_fade(p, k);
            row.y += (1 - k) * 8;
            const ui::Id restore_id = ui.id("restore");
            if (const float hot = ui.anim(ui.id("row"), ui.hovering(row) || ui.is_active(restore_id) ? 1 : 0, pace::quick); hot > 0) {
                p.rect(row.inset(0, 2), t.fill(hot), t.radius_s());
            }
            const Rect art{row.x + 12, row.y + 12, 44, 44};
            const float art_r = lib.dislike_tab == 1 ? 22.f : t.radius_s();
            cover(ui, art, item.cover, art_r, icons[lib.dislike_tab]);
            const float text_x = art.right() + 14, text_w = std::max(0.f, row.right() - 12 - restore_w - 16 - text_x);
            const auto [b1, b2] = two_line_baselines(p, row, t.fs(type::body), t.fs(type::caption), 4.f);
            p.text(text_x, b1, item.name.empty() ? item.id : item.name, t.style(type::body, t.text, text::medium), text_w);
            p.text(text_x, b2, lyren::tr("Hidden from recommendations"), t.style(type::caption, t.text_dim), text_w);
            {
                ui::Enabled idle(ui, !loading && !list.pending.contains(item.id));
                if (ui.button(restore_id, {row.right() - 12 - restore_w, row.y + (row.h - control::medium) / 2, restore_w, control::medium}, lyren::tr("Restore"),
                              ui::ButtonKind::secondary, "check")) {
                    library_.set_dislike(item, false);
                }
            }
            ui.pop_id();
        }
        ui.end_scroll();
    }

    void Pages::local_page(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);
        static const std::vector<Track> no_tracks;
        static const std::vector<Card> no_cards;
        static const std::vector<std::string> no_folders;
        auto *local = env_.local;
        const bool scanning = local && local->scanning();
        const auto &tracks = local ? local->all_tracks() : no_tracks;
        const auto &albums = local ? local->all_albums() : no_cards;
        const auto &artists = local ? local->all_artists() : no_cards;
        const auto &folders = local ? local->folders() : no_folders;

        const auto sub_counts =
            (!scanning && !(folders.empty() && tracks.empty())) ? small_trf<96>("{} songs, {} albums, {} artists", tracks.size(), albums.size(), artists.size()) : SmallText<96>{};
        const std::string_view sub = scanning                            ? lyren::tr("Scanning folders...")
                                     : folders.empty() && tracks.empty() ? lyren::tr("Audio files on this device")
                                                                         : std::string_view(sub_counts);
        page_title(ui, body, r.y + 28, lyren::tr("Local library"), sub);

        const Rect tab_bar{body.x, r.y + 96, body.w, 38};
        p.rect({tab_bar.x, tab_bar.bottom() - 1, tab_bar.w, 1}, t.line());

        float right = tab_bar.right();
        constexpr float local_act_h = 30.f;
        const Rect scan_r{right - local_act_h, tab_bar.y + (tab_bar.h - local_act_h) / 2, local_act_h, local_act_h};
        if (scanning) {
            ui.spinner(ui::center(scan_r, 16, 16), t.text_dim, 2);
        } else if (local && ui.icon_button(ui.id("local-rescan"), scan_r, "refresh-cw", 16, false, lyren::tr("Rescan"))) {
            local->rescan();
        }
        right = scan_r.x - 8;

        const auto folders_lbl = lyren::tr("Folders");
        const float local_ck = ui.spring(ui.id("local-compact"), r.w < 640 ? 1.f : 0.f, 240.f);
        const float folders_full = ui.button_width(folders_lbl, true);
        const float fw = std::round(std::lerp(folders_full, local_act_h, local_ck));
        const Rect folders_r{right - fw, tab_bar.y + (tab_bar.h - local_act_h) / 2, fw, local_act_h};
        if (morph_button(ui, ui.id("local-folders"), folders_r, folders_lbl, ui::ButtonKind::secondary, "folder", local_ck, folders_full)) {
            shell_.dialogs.manage_local_folders(ui);
        }
        right = folders_r.x - 10;

        const std::array<std::string_view, 3> tabs = {lyren::tr("Songs"), lyren::tr("Albums"), lyren::tr("Artists")};
        page_tabs(ui, ui.id("local-tabs"), {tab_bar.x, tab_bar.y, std::max(0.f, right - tab_bar.x), tab_bar.h}, tabs, local_st_.tab);

        if (folders.empty() && tracks.empty()) {
            const Rect area{body.x, tab_bar.bottom() + 12, body.w, std::max(0.f, r.bottom() - tab_bar.bottom() - 24)};
            const Rect box = ui::center(area, std::min(area.w, 380.f), 172);
            empty(ui, {box.x, box.y, box.w, 118}, "folder", lyren::tr("No music folders configured"), lyren::tr("Add folders to scan your local audio library"));
            const auto add_lbl = lyren::tr("Add music folder");
            const float bw = ui.button_width(add_lbl, true);
            if (ui.button(ui.id("local-add-folder"), {box.x + (box.w - bw) / 2, box.bottom() - control::large, bw, control::large}, add_lbl, ui::ButtonKind::primary,
                          "folder-plus")) {
                shell_.dialogs.manage_local_folders(ui);
            }
            return;
        }

        if (tracks.empty() && scanning) {
            page_status(ui, {body.x, tab_bar.bottom() + 16, body.w, std::max(0.f, r.bottom() - tab_bar.bottom() - 24)}, true, "", false,
                        local_st_.tab == 0   ? Placeholder::rows
                        : local_st_.tab == 1 ? Placeholder::cards
                                             : Placeholder::faces);
            return;
        }

        Rect content{body.x - 12, tab_bar.bottom() + 10, body.w + 24, std::max(0.f, r.bottom() - tab_bar.bottom() - 10)};
        Fade fade(p, tab_enter(ui, content));
        const double since = std::max(browser_.entered, browser_.tab_since);
        if (local_st_.tab == 0) {
            if (tracks.empty()) {
                return empty(ui, content, "music", lyren::tr("No audio files found"), lyren::tr("Supported formats: MP3, FLAC, OGG, Opus, M4A, WAV"));
            }
            const Rect bar = ui::cut_top(content, control::medium + 10);
            const auto id = scroll_id(ui, "local-songs");
            const auto songs = shell_.tracks.prepare(id, tracks, local->serial());
            play_buttons(ui, bar.x + 12, bar.y + 2, songs, control::medium, local_ck);
            shell_.tracks.list(ui, content, id, songs, since);
            return;
        }
        if (local_st_.tab == 1) {
            if (!tracks.empty()) {
                struct GroupOpt {
                    LocalAlbumGroup value;
                    std::string_view toml;
                    std::string_view icon;
                    std::string_view label;
                };
                struct SortOpt {
                    LocalAlbumSort value;
                    std::string_view toml;
                    std::string_view label;
                };
                static constexpr std::array<GroupOpt, 3> group_opts{{
                    {LocalAlbumGroup::tag, "tag", "disc-album", "By tag"},
                    {LocalAlbumGroup::folder, "folder", "folder", "By folder"},
                    {LocalAlbumGroup::album, "album", "disc-3", "By album"},
                }};
                static constexpr std::array<SortOpt, 4> sort_opts{{
                    {LocalAlbumSort::title, "title", "Title"},
                    {LocalAlbumSort::artist, "artist", "Artist"},
                    {LocalAlbumSort::date, "date", "Release date"},
                    {LocalAlbumSort::modified, "modified", "Date modified"},
                }};
                const LocalAlbumGroup cur_group = local ? local->album_group() : env_.config.local.album_group;
                const LocalAlbumSort cur_sort = local ? local->album_sort() : env_.config.local.album_sort;
                const auto &gopt = group_opts[std::min(static_cast<size_t>(cur_group), group_opts.size() - 1)];
                const auto &sopt = sort_opts[std::min(static_cast<size_t>(cur_sort), sort_opts.size() - 1)];

                const Rect bar = ui::cut_top(content, control::medium + 10);
                const std::string_view glbl = lyren::tr(gopt.label);
                const std::string_view slbl = lyren::tr(sopt.label);
                constexpr float ctrl_gap = 8.f;
                float gw = ui.select_width(glbl, 84.f, 180.f, text::medium, gopt.icon);
                float sw = ui.select_width(slbl, 84.f, 180.f, text::medium, "list-ordered");
                if (gw + ctrl_gap + sw > body.w) {
                    const float half = std::max(0.f, std::floor((body.w - ctrl_gap) * 0.5f));
                    if (gw > half && sw > half) {
                        gw = sw = half;
                    } else if (gw > half) {
                        gw = std::max(0.f, body.w - ctrl_gap - sw);
                    } else {
                        sw = std::max(0.f, body.w - ctrl_gap - gw);
                    }
                }
                const ui::Id group_id = ui.id("local-album-group");
                const ui::Id sort_id = ui.id("local-album-sort");
                const Rect gr{bar.x + 12, bar.y + 2, gw, control::medium};
                const Rect sr{gr.right() + ctrl_gap, bar.y + 2, sw, control::medium};

                if (ui.select(group_id, gr, glbl, text::medium, gopt.icon)) {
                    std::vector<ui::MenuItem> menu;
                    menu.reserve(group_opts.size());
                    for (const auto &opt : group_opts) {
                        menu.push_back({.icon = std::string(opt.icon),
                                        .label = std::string(lyren::tr(opt.label)),
                                        .action =
                                            [this, local, opt] {
                                                if (local) {
                                                    local->set_album_group(opt.value);
                                                }
                                                shell_.set_setting("local", "album_group", std::format("\"{}\"", opt.toml));
                                            },
                                        .checked = opt.value == cur_group});
                    }
                    ui.open_menu(gr.x, gr.bottom() + 6, std::move(menu), false, group_id);
                }
                if (ui.select(sort_id, sr, slbl, text::medium, "list-ordered")) {
                    std::vector<ui::MenuItem> menu;
                    menu.reserve(sort_opts.size());
                    for (const auto &opt : sort_opts) {
                        menu.push_back({.label = std::string(lyren::tr(opt.label)),
                                        .action =
                                            [this, local, opt] {
                                                if (local) {
                                                    local->set_album_sort(opt.value);
                                                }
                                                shell_.set_setting("local", "album_sort", std::format("\"{}\"", opt.toml));
                                            },
                                        .checked = opt.value == cur_sort});
                    }
                    ui.open_menu(sr.x, sr.bottom() + 6, std::move(menu), false, sort_id);
                }
            }
            if (albums.empty()) {
                return empty(ui, content, "disc-album", lyren::tr("No albums found"));
            }
            const auto &sections = local->album_sections();
            const ui::Id grid_id = ui::sub_id(scroll_id(ui, "local-grid"), 1u);
            if (!sections.empty()) {
                const Rect inner = content.inset(12, 0);
                float total_h = 8.f;
                for (size_t si = 0; si < sections.size(); ++si) {
                    const ui::Id sec_id = ui::sub_id(grid_id, si + 1);
                    const CardGrid g(ui, sec_id, inner.w, CardGrid::min_w);
                    total_h += 42.f + g.height(sections[si].count) + (si + 1 < sections.size() ? 32.f : 20.f);
                }
                const float off = ui.begin_scroll(grid_id, content, total_h);
                float y = content.y + 8.f - off;
                for (size_t si = 0; si < sections.size(); ++si) {
                    const auto &sec = sections[si];
                    const ui::Id sec_id = ui::sub_id(grid_id, si + 1);
                    const CardGrid g(ui, sec_id, inner.w, CardGrid::min_w);
                    const float gh = g.height(sec.count);
                    const float block_h = 42.f + gh;
                    if (y + block_h >= content.y - 40.f && y <= content.bottom() + 40.f) {
                        const std::string_view heading = sec.label.empty() ? lyren::tr("Unknown date") : std::string_view(sec.label);
                        section_heading(ui, inner.x, y, inner.w, heading, int_text(static_cast<int64_t>(sec.count)));
                        const Rect sec_r{inner.x, y + 42.f, inner.w, 0.f};
                        const std::span<const Card> slice(albums.data() + sec.offset, sec.count);
                        bool play = false;
                        if (const int clicked = card_grid(ui, sec_r, sec_id, slice, false, since, &play); clicked >= 0) {
                            open_grid_card(ui, sec_r, sec_id, slice, clicked, false, play);
                        }
                    }
                    y += block_h + 32.f;
                }
                ui.end_scroll();
                return;
            }
            bool near_end = false, play = false;
            const int clicked = grid_view(ui, content, grid_id, albums, false, since, false, near_end, &play);
            if (clicked >= 0) {
                if (play) {
                    play_card(albums[static_cast<size_t>(clicked)]);
                } else {
                    open_captured_card(albums[static_cast<size_t>(clicked)]);
                }
            }
            return;
        }
        if (artists.empty()) {
            return empty(ui, content, "mic-vocal", lyren::tr("No artists found"));
        }
        bool near_end = false, play = false;
        const int clicked = grid_view(ui, content, ui::sub_id(scroll_id(ui, "local-grid"), 2u), artists, true, since, false, near_end, &play);
        if (clicked >= 0) {
            open_captured_card(artists[static_cast<size_t>(clicked)]);
        }
    }

} // namespace lyren
