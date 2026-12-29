#include "app/view/pages.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <inplace_vector>
#include <ranges>

#include "app/images.hpp"
#include "app/model/browser.hpp"
#include "app/model/library.hpp"
#include "app/model/pins.hpp"
#include "app/model/playback.hpp"
#include "app/view/dialogs.hpp"
#include "app/view/pages_internal.hpp"
#include "app/view/shell.hpp"
#include "app/view/tracks.hpp"
#include "audio/spool.hpp"
#include "core/i18n.hpp"

namespace lyren {

    using namespace pages_detail;

    void Pages::artist_page(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        Browser::Artist &a = *browser_.route().artist;
        const Card &c = browser_.route().card;
        const Rect frame = page_frame(r);
        const float play_w = ui.button_width(lyren::tr("Play all"), true);
        const float shuffle_full = ui.button_width(lyren::tr("Shuffle"), true);
        const bool show_follow = a.info && provider(c).capabilities.follow_artists;
        const float follow_full = show_follow ? std::max(ui.button_width(lyren::tr("Following"), true), ui.button_width(lyren::tr("Follow"), true)) : 0.f;
        const float wide_w = play_w + 10.f + shuffle_full + (show_follow ? 10.f + follow_full : 0.f);
        const float compact_w = play_w + 8.f + control::medium + (show_follow ? 8.f + control::medium : 0.f);
        const HeaderLayout lay = resolve_header(ui, r, frame, wide_w, compact_w, browser_.route().serial, detail_.artist_visit, detail_.artist_compact, detail_.artist_stacked,
                                                ui.id("artist-compact"), ui.id("artist-stacked"));
        const float hero_bottom_rel = std::max(28.f + lay.art_d, (lay.action_y - r.y) + lay.btn_h);
        const float bar_top_rel = hero_bottom_rel + 22.f;
        const float content_top_rel = bar_top_rel + 38.f + 10.f;

        Listing &res = a.tab == 0 ? a.songs : a.tab == 1 ? a.albums : a.intro;
        const bool is_empty = a.tab == 2 ? a.sections.empty() : res.size() == 0;
        const ui::Id page_scroll = scroll_id(ui, "artist");
        const ui::Id songs_id = scroll_id(ui, "artist-songs");
        const ui::Id albums_id = scroll_id(ui, "artist-albums");
        const auto songs = a.tab == 0 ? shell_.tracks.prepare(songs_id, a.songs.tracks, a.songs_gen) : TrackView(a.songs.tracks);

        float tab_body_h = 0.f;
        if (!is_empty) {
            if (a.tab == 0) {
                const size_t shown_n = songs.size();
                tab_body_h = 42.f + (shown_n > 0 ? static_cast<float>(shown_n) * 56.f + 16.f : 188.f);
            } else if (a.tab == 1) {
                const CardGrid g(ui, albums_id, frame.w);
                tab_body_h = 12.f + g.height(a.albums.cards.size()) + (a.albums.loading ? 64.f : 20.f);
            } else {
                tab_body_h = 8.f + measure_prose(p, t, frame.w - 8.f, a.sections, detail_.intro_wrapped, detail_.intro_ends);
            }
        }
        const float err_banner_h = (!is_empty && !res.error.empty()) ? 32.f : 0.f;
        const float total_h = is_empty ? r.h : std::max(r.h, content_top_rel + tab_body_h + err_banner_h + 8.f);
        const float off = ui.begin_scroll(page_scroll, r, total_h);
        const Rect scroll_clip = ui.clip();
        const float pinned = !is_empty ? smooth01((off - (hero_bottom_rel - 44.f)) / 44.f) : 0.f;

        const std::string &avatar = a.info ? a.info->avatar : c.cover;
        const std::string_view artist_name = a.info ? std::string_view(a.info->name) : std::string_view(c.title);
        const size_t sticky_mark = p.mark();
        draw_detail_sticky_bar(ui, r, frame, scroll_clip, pinned, avatar, true, "user", artist_name, songs);
        const size_t sticky_end = p.mark();

        const Rect head{frame.x, r.y + 28.f - off, frame.w, lay.art_d};
        const Rect cov{head.x, head.y, lay.art_d, lay.art_d};
        const float action_y = lay.action_y - off;
        const CoverMorph morph = resolve_cover_morph(ui, Page::artist, cov, lay.art_d * 0.5f);
        size_t cov_mark = 0, cov_end = 0;
        const float head_a = 1.f - smooth01((off - (hero_bottom_rel - 64.f)) / 44.f);
        if (head_a > 0.005f) {
            Fade head_fade(p, head_a);
            ui::Enabled head_live(ui, head_a > 0.35f, 1.f);
            cov_mark = p.mark();
            {
                const float saved_a = p.alpha();
                if (morph.k < 1.f) {
                    p.set_alpha(std::lerp(shell_.page_alpha() * head_a, saved_a, morph.k));
                }
                cover(ui, morph.rect, avatar, morph.radius, "user");
                p.set_alpha(saved_a);
            }
            cov_end = p.mark();
            if (const auto it = ui.interact(ui.id("artist-link"), cov); it.right_clicked) {
                shell_.dialogs.link_menu(ui, it.px, it.py, c);
            } else if (it.clicked && !avatar.empty()) {
                shell_.dialogs.show_picture(ui, avatar, 1);
            } else if (it.hovered && !avatar.empty()) {
                ui.cursor = wl::Cursor::pointer;
            }
            {
                Fade text_fade(p, std::lerp(0.65f, 1.f, morph.text_in));
                const float text_shift = std::round(4.f * lay.sk) + (1.f - morph.text_in) * 6.f;
                ui.label({lay.tx, head.y + 2 + text_shift, lay.tw, 16}, lyren::tr("Artists"), t.style(type::micro, t.faint(), text::semibold));
                ui.label({lay.tx, head.y + 20 + text_shift, lay.tw, std::round(std::lerp(38.f, 30.f, lay.ck))}, artist_name,
                         t.style(lay.ck > 0.5f ? type::title : type::display, t.text, text::semibold));
                SmallText<128> about_buf;
                std::string_view about = lyren::tr(a.error);
                if (a.info) {
                    const auto counts = small_trf<64>("{} songs, {} albums", a.info->songs, a.info->albums);
                    if (!a.info->alias.empty()) {
                        about_buf = small_format<128>("{} · {}", a.info->alias, std::string_view(counts));
                        about = about_buf;
                    } else {
                        about_buf = small_format<128>("{}", std::string_view(counts));
                        about = about_buf;
                    }
                }
                ui.label({lay.tx, head.y + std::round(std::lerp(62.f, 52.f, lay.ck)) + text_shift, lay.tw, 20}, about, t.style(type::label, t.text_dim));
            }
            {
                Fade act_fade(p, std::lerp(0.65f, 1.f, morph.act_in));
                const float ay = action_y + (1.f - morph.act_in) * 6.f;
                const float bx = play_buttons(ui, lay.action_x, ay, songs, lay.btn_h, lay.ck);
                if (show_follow) {
                    collection_button(ui, bx, ay, lay.btn_h, lay.ck);
                }
            }
        }

        const float cut_y = pinned > 0.01f ? std::lerp(scroll_clip.y, r.y + sticky_bar_h, smooth01(pinned / 0.35f)) : scroll_clip.y;
        ui.push_clip({scroll_clip.x, cut_y, scroll_clip.w, std::max(0.f, scroll_clip.bottom() - cut_y)});

        // Songs and albums load a page at a time as they scroll; each tab loads the first time it is picked.
        const std::array<std::string_view, 3> tabs = {lyren::tr("Songs"), lyren::tr("Albums"), lyren::tr("About")};
        const Rect bar{head.x, r.y + bar_top_rel - off, head.w, 38};
        p.rect({bar.x, bar.bottom() - 1, bar.w, 1}, t.line());
        const bool busy = res.loading || a.loading;
        const bool has_err = !res.error.empty() || !a.error.empty();
        const float retry_w = ui.button_width(lyren::tr("Retry"), true);
        const Rect retry{bar.right() - retry_w, bar.y + (bar.h - control::small) / 2, retry_w, control::small};
        float bar_reserve = !busy && has_err ? retry_w + 16.f : busy ? 32.f : 0.f;
        if (a.tab == 0 && provider(c).capabilities.artist_song_sort && bar.w >= 420.f) {
            const std::array<std::string_view, 2> sort_labels{lyren::tr("Popular"), lyren::tr("Newest")};
            const auto sst = t.style(type::label, {}, text::medium);
            const float sort_w = std::ceil(p.measure(sort_labels[0], sst)) + std::ceil(p.measure(sort_labels[1], sst)) + 40.f;
            int sort_idx = a.newest ? 1 : 0;
            if (ui.segmented(ui.id("artist-song-sort"), {bar.right() - bar_reserve - sort_w, bar.y + (bar.h - 28.f) / 2, sort_w, 28.f}, sort_labels, sort_idx, true)) {
                browser_.set_artist_song_sort(sort_idx == 1);
            }
            bar_reserve += sort_w + 12.f;
        }
        if (page_tabs(ui, ui.id("artist-tabs"), {bar.x, bar.y, std::max(0.f, bar.w - bar_reserve), bar.h}, std::span(tabs).first(provider(c).capabilities.artist_intro ? 3 : 2),
                      a.tab)) {
            if (off > hero_bottom_rel) {
                ui.scroll_to(page_scroll, hero_bottom_rel, false);
            }
            browser_.load_artist_tab(a.tab);
        }
        Listing &cur = a.tab == 0 ? a.songs : a.tab == 1 ? a.albums : a.intro;
        Rect content{head.x - 12, bar.bottom() + 10, head.w + 24, std::max(180.f, r.bottom() - (bar.bottom() + 10) - 8)};
        bool near_end = false, play_album = false;
        int clicked = -1;
        {
            Fade fade(p, tab_enter(ui, content));
            if (cur.loading || a.loading) {
                ui.spinner(ui::center({bar.right() - 30, bar.y + (bar.h - 30) / 2, 30, 30}, 16, 16), t.text_dim, 2);
            } else if ((!cur.error.empty() || !a.error.empty()) && ui.button(ui.id("artist-retry"), retry, lyren::tr("Retry"), ui::ButtonKind::secondary, "refresh-cw")) {
                if (!a.error.empty()) {
                    browser_.reload_artist();
                }
                if (!cur.error.empty()) {
                    browser_.load_artist_tab(a.tab, true);
                }
            }
            const bool cur_empty = a.tab == 2 ? a.sections.empty() : cur.size() == 0;
            const std::array looks{Placeholder::rows, Placeholder::cards, Placeholder::spinner};
            const bool drew_status = cur_empty && page_status(ui, a.tab == 1 ? content.inset(12, 12) : content, cur.loading || (!cur.loaded && cur.error.empty()), cur.error, false,
                                                              looks[static_cast<size_t>(a.tab)]);
            if (!drew_status) {
                if (cur_empty && cur.loaded) {
                    empty(ui, content, a.tab == 2 ? "user" : "music", lyren::tr(a.tab == 2 ? "No biography available" : "Nothing here yet"));
                } else if (!cur_empty) {
                    const double since = std::max({browser_.entered + 0.04, browser_.tab_since, cur.since});
                    switch (a.tab) {
                        case 0: {
                            const Tracks::ScrollHost host{
                                .scroll_id = page_scroll,
                                .viewport = r,
                                .offset = off,
                                .list_top_rel = content_top_rel,
                                .sticky_top = pinned > 0.01f ? sticky_bar_h : 0.f,
                            };
                            const auto rows = shell_.tracks.prepare(songs_id, a.songs.tracks, a.songs_gen);
                            near_end = shell_.tracks.list(ui, {content.x, content.y, content.w, tab_body_h}, songs_id, rows, since, &host);
                            break;
                        }
                        case 1: {
                            const Rect inner = content.inset(12, 0);
                            const Rect grid_r{inner.x, content.y + 12, inner.w, 0};
                            clicked = card_grid(ui, grid_r, albums_id, a.albums.cards, false, since, &play_album);
                            if (clicked >= 0 && !play_album) {
                                capture_grid_card(ui, grid_r, albums_id, a.albums.cards, clicked, false);
                            }
                            near_end = content.y + tab_body_h < r.bottom() + 400;
                            if (a.albums.loading) {
                                ui.spinner(ui::center({inner.x, content.y + tab_body_h - 64, inner.w, 64}, 20, 20), t.text_dim, 2);
                            }
                            break;
                        }
                        default:
                            if (&cur != &res) {
                                measure_prose(p, t, content.w - 32.f, a.sections, detail_.intro_wrapped, detail_.intro_ends);
                            }
                            draw_prose(ui, content.x + 16.f, content.y + 8.f, content.w - 32.f, a.sections, detail_.intro_wrapped, detail_.intro_ends);
                            break;
                    }
                    if (!cur.error.empty()) {
                        ui.label({content.x + 12.f, content.y + tab_body_h, content.w - 24.f, 32.f}, lyren::tr(cur.error), t.style(type::caption, t.danger));
                    }
                }
            }
        }

        ui.pop_clip();
        if (pinned > 0.01f) {
            p.raise(sticky_mark, sticky_end);
        } else if (morph.k < 1.f && cov_end > cov_mark) {
            p.raise(cov_mark, cov_end);
        }
        ui.end_scroll();

        if (near_end) {
            browser_.load_artist_tab(a.tab);
        }
        // Last: opening an album replaces the route this page draws from.
        if (clicked >= 0) {
            if (play_album) {
                play_card(a.albums.cards[static_cast<size_t>(clicked)]);
            } else {
                open_captured_card(a.albums.cards[static_cast<size_t>(clicked)]);
            }
        }
    }

    // Each search starts its lists from the top; each platform's tabs keep their own places.
    ui::Id Pages::search_scroll_id(ui::Ui &ui, int tab) const {
        const auto &sk = browser_.search_source();
        const uint64_t source_hash = static_cast<uint64_t>(std::to_underlying(sk.source)) ^ (std::hash<std::string_view>{}(sk.instance) * 0x9e3779b97f4a7c15ull);
        return ui::sub_id(ui::sub_id(ui.id("search-results"), browser_.search_serial()), source_hash * 5 + static_cast<uint64_t>(tab));
    }

    void Pages::search_page(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);
        const auto &entries = env_.providers.entries();
        auto resolve_source = [&]() -> const SourceKey & {
            const auto &source = browser_.search_source();
            const bool ok = source.source == Source::local ? env_.local != nullptr : env_.providers.contains(source.source, source.instance);
            return ok ? source : browser_.active_key();
        };
        const SourceKey *sk = &resolve_source();
        const std::array<std::string_view, 5> tabs = {lyren::tr("Tracks"), lyren::tr("Albums"), lyren::tr("Artists"), lyren::tr("Playlists"), lyren::tr("Users")};
        const std::array kinds = {lyren::tr("songs"), lyren::tr("albums"), lyren::tr("artists"), lyren::tr("playlists"), lyren::tr("users")};

        struct SearchSource {
            SourceKey key;
            std::string_view name, short_name;
        };
        std::inplace_vector<SearchSource, 16> searchable;
        int active_src_idx = 0;
        auto push_searchable = [&](SourceKey key, std::string_view name, std::string_view short_name) {
            if (key == *sk) {
                active_src_idx = static_cast<int>(searchable.size());
            }
            if (searchable.size() < searchable.capacity()) {
                searchable.push_back({std::move(key), name, short_name});
            }
        };
        for (const auto &entry : entries) {
            if (std::ranges::any_of(entry.provider->capabilities.search, std::identity{})) {
                push_searchable({entry.source, entry.instance}, entry.name, entry.short_name);
            }
        }
        if (env_.local && (has_local_tracks() || sk->source == Source::local)) {
            const auto &meta = platform(Source::local);
            push_searchable({Source::local}, meta.name, meta.short_name);
        }

        const auto heading = small_format<128>("\"{}\"", browser_.searched());

        // Inline segmented switcher for 2 platforms when room allows; uses a compact dropdown chip for 3+ platforms or narrow widths.
        float title_max_w = body.w;
        if (searchable.size() > 1) {
            const float sw_y = r.y + metrics::page_top + (38.f - control::medium) / 2;
            std::inplace_vector<std::string_view, 2> labels;
            float inline_w = 0.f;
            bool inline_switcher = false;
            if (searchable.size() == 2) {
                const auto sw_st = t.style(type::label, {}, text::medium);
                for (const auto &src : searchable) {
                    const std::string_view lbl = lyren::tr(src.short_name);
                    labels.push_back(lbl);
                    inline_w += std::ceil(p.measure(lbl, sw_st)) + 24.f;
                }
                const float title_natural = std::ceil(p.measure(heading, t.style(type::display, {}, text::semibold)));
                const float min_title_w = std::min(title_natural + 16.f, 220.f);
                inline_switcher = inline_w + min_title_w + 24.f <= body.w;
            }
            if (inline_switcher) {
                const float sw_x = body.right() - inline_w;
                int picked_src = active_src_idx;
                if (ui.segmented(ui.id("search-source"), {sw_x, sw_y, inline_w, control::medium}, labels, picked_src, true)) {
                    const auto &src = searchable[static_cast<size_t>(picked_src)];
                    browser_.switch_search_source(src.key.source, src.key.instance);
                }
                title_max_w = std::max(0.f, sw_x - body.x - 20.f);
            } else {
                const std::string_view chip_short = lyren::tr(env_.source_short_name(*sk));
                const float cw = std::min(ui.chip_width(chip_short, true, true), std::max(84.f, body.w - 140.f));
                const Rect pill{body.right() - cw, sw_y + (control::medium - 30.f) / 2, cw, 30.f};
                if (ui.chip(ui.id("search-source"), pill, chip_short, true, "chevron-down", platform(sk->source).logo)) {
                    std::vector<ui::MenuItem> menu;
                    menu.reserve(searchable.size());
                    for (size_t i = 0; i < searchable.size(); ++i) {
                        const auto &src = searchable[i];
                        menu.push_back({.icon = std::string(platform(src.key.source).logo),
                                        .label = std::string(lyren::tr(src.name)),
                                        .action =
                                            [this, key = src.key] {
                                                browser_.switch_search_source(key.source, key.instance);
                                            },
                                        .checked = static_cast<int>(i) == active_src_idx});
                    }
                    ui.open_menu(pill.right(), pill.bottom() + 6, std::move(menu), true);
                }
                title_max_w = std::max(0.f, pill.x - body.x - 16.f);
            }
        }

        sk = &resolve_source();
        const std::string_view source_short = lyren::tr(env_.source_short_name(*sk));
        int &tab = browser_.search_tab();
        const std::array<bool, 5> tab_enabled =
            sk->source == Source::local ? std::array<bool, 5>{true, true, true, false, false} : env_.provider(sk->source, sk->instance).capabilities.search;

        const Rect tab_bar{body.x, r.y + 96.f, body.w, 38};
        p.rect({tab_bar.x, tab_bar.bottom() - 1, tab_bar.w, 1}, t.line());
        constexpr float tab_act_h = 30.f;
        const float initial_action_w = browser_.results(tab).error.empty() ? tab_act_h : ui.button_width(lyren::tr("Retry"), true);
        if (page_tabs(ui, ui.id("search-tabs"), {tab_bar.x, tab_bar.y, std::max(0.f, tab_bar.w - initial_action_w - 10.f), tab_bar.h}, tabs, tab, tab_enabled)) {
            browser_.ensure();
        }
        const ui::Id scroll = search_scroll_id(ui, tab);
        Listing &shown = browser_.results(tab);

        ui.label({body.x, r.y + 28, title_max_w, 38}, heading, t.style(type::display, t.text, text::semibold));
        const auto sub_text = shown.loaded                             ? small_trf<96>("{}{} {} found", shown.more() ? lyren::tr("About ") : "", shown.total, kinds[tab])
                              : !shown.loading && !shown.error.empty() ? small_trf<96>("Could not search {}", source_short)
                                                                       : small_trf<96>("Searching {}", source_short);
        ui.label({body.x, r.y + 70, body.w, 20}, sub_text, t.style(type::label, t.text_dim));

        const float action_w = shown.error.empty() ? tab_act_h : ui.button_width(lyren::tr("Retry"), true);
        const Rect action_r{tab_bar.right() - action_w, tab_bar.y + (tab_bar.h - tab_act_h) / 2, action_w, tab_act_h};
        auto reload = [&] {
            if (shown.error.empty()) {
                shown = {};
                browser_.reset_selection();
                ui.scroll_to(scroll, 0);
            }
            browser_.load_results(tab, true);
        };
        if (shown.loading) {
            ui.spinner(ui::center({tab_bar.right() - tab_act_h, action_r.y, tab_act_h, tab_act_h}, 16, 16), t.text_dim, 2);
        } else if (shown.error.empty()) {
            if (ui.icon_button(ui.id("search-refresh"), action_r, "refresh-cw", 16, false, lyren::tr("Refresh"))) {
                reload();
            }
        } else if (ui.button(ui.id("search-refresh"), action_r, lyren::tr("Retry"), ui::ButtonKind::secondary, "refresh-cw")) {
            reload();
        }

        // Tab content slides toward the tab or platform that was picked.
        Rect content{body.x - 12, tab_bar.bottom() + 10, body.w + 24, r.bottom() - tab_bar.bottom() - 10};
        Fade fade(p, tab_enter(ui, content));
        const double since = std::max({browser_.entered, browser_.tab_since, shown.since});
        const bool is_empty = shown.size() == 0;
        if (is_empty && shown.more() && shown.error.empty()) {
            browser_.load_results(tab);
        }
        const std::array looks{Placeholder::rows, Placeholder::cards, Placeholder::faces, Placeholder::cards, Placeholder::faces};
        if (is_empty && page_status(ui, tab ? content.inset(12, 12) : content, shown.loading, shown.error, false, looks[static_cast<size_t>(tab)])) {
            return;
        }
        if (is_empty && shown.loaded && !shown.more()) {
            return empty(ui, content, "search", lyren::tr("No results found"));
        }
        if (!shown.error.empty()) {
            ui.label(ui::cut_bottom(content, 32).inset(12, 0), lyren::tr(shown.error), t.style(type::caption, t.danger));
        }
        if (tab == 0) {
            const auto rows = shell_.tracks.prepare(scroll, shown.tracks, browser_.search_serial());
            if (shell_.tracks.list(ui, content, scroll, rows, since)) {
                browser_.load_results(0);
            }
            return;
        }
        bool near_end = false, play = false;
        const int i = grid_view(ui, content, scroll, shown.cards, tab == 2 || tab == 4, since, shown.loading, near_end, &play);
        if (near_end) {
            browser_.load_results(tab);
        }
        if (i >= 0) {
            if (play) {
                play_card(shown.cards[static_cast<size_t>(i)]);
            } else {
                open_captured_card(shown.cards[static_cast<size_t>(i)]);
            }
        }
    }

    void Pages::list_page(ui::Ui &ui, Rect r, const std::vector<Track> &tracks, bool loading, std::string_view list_error, double since, uint64_t version) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Card &c = browser_.route().card;
        const Page page = browser_.route().page;
        const auto &list = browser_.route().list;
        const auto *playlist = list ? list->playlist.get() : nullptr;

        struct ActionSpec {
            std::string_view id;
            std::string_view icon;
            std::string_view label;
            std::move_only_function<void(Rect)> run;
            ui::ButtonKind kind = ui::ButtonKind::secondary;
            float full_w = 0.f; // > 0 => morph_button; 0 => square icon button
            bool defer = false;
            std::move_only_function<std::vector<ui::MenuItem>()> submenu;

            float width(float height, float ck) const {
                return full_w > 0.f ? std::round(std::lerp(full_w, height, ck)) : height;
            }
        };

        std::inplace_vector<ActionSpec, 6> actions;
        auto add_pin = [&](std::string_view id, const Card &card_ref) {
            if (card_ref.source == Source::local) {
                return;
            }
            const bool pinned = pins_.is_list_pinned(card_ref);
            actions.push_back({id, pinned ? "pin-off" : "pin", lyren::tr(pinned ? "Remove offline cache" : "Cache offline"),
                               [this](Rect) {
                                   const auto &route = browser_.route();
                                   if (route.list) {
                                       pins_.toggle_pin_list(route.page == Page::liked ? shelf().liked : route.card, route.list->tracks);
                                   }
                               },
                               pinned ? ui::ButtonKind::tonal : ui::ButtonKind::secondary});
        };
        auto add_refresh = [&](std::string_view id) {
            actions.push_back({id, "refresh-cw", lyren::tr("Refresh"), [this](Rect) {
                                   browser_.reload_list();
                               }});
        };
        bool album_collect = false;
        float album_collect_full = 0.f;
        bool has_recent_tabs = false;
        float recent_tabs_w = 0.f;
        bool has_builtin_more = false;
        std::string_view more_id = "list-more";

        if (page == Page::album) {
            if (list && list->loaded) {
                if (provider(c).capabilities.collect_albums) {
                    album_collect = true;
                    album_collect_full = std::max(ui.button_width(lyren::tr("Saved"), true), ui.button_width(lyren::tr("Save"), true));
                }
                if (!list->tracks.empty()) {
                    add_pin("album-pin", c);
                }
                if (provider(c).capabilities.comments[1]) {
                    const bool active = shell_.comments_open(c.source, Subject::album, list->album.thread);
                    actions.push_back({"album-comments", "message-square", lyren::tr("Comments"),
                                       [this](Rect) {
                                           const auto &route = browser_.route();
                                           if (route.list) {
                                               shell_.toggle_comments(route.card.source, Subject::album, route.list->album.thread, route.card.title, route.card.cover);
                                           }
                                       },
                                       active ? ui::ButtonKind::tonal : ui::ButtonKind::secondary});
                }
            }
        } else if (page == Page::radar) {
            if (list && !list->loading) {
                add_refresh("radar-refresh");
            }
        } else if (page == Page::liked) {
            const auto &liked_card = shelf().liked;
            const auto &caps = provider().capabilities;
            if (provider().features.heartbeat && signed_in() && !liked_card.id.empty() && list && !list->tracks.empty()) {
                actions.push_back({"heartbeat", "heart-pulse", lyren::tr("Heartbeat"),
                                   [this](Rect) {
                                       const auto &list = browser_.route().list;
                                       if (!list || list->tracks.empty()) {
                                           return;
                                       }
                                       const auto &v = list->tracks;
                                       const size_t seed = browser_.selection().selected >= 0 && browser_.selection().selected < static_cast<int>(v.size())
                                                               ? static_cast<size_t>(browser_.selection().selected)
                                                               : playback_.random() % v.size();
                                       spawn(playback_.heartbeat(v[seed], library_.shelf(v[seed].source, v[seed].instance).liked.id));
                                   },
                                   ui::ButtonKind::tonal, ui.button_width(lyren::tr("Heartbeat"), true)});
            }
            if (signed_in() && caps.comments[2] && liked_card.commentable && !(liked_card.thread.empty() && liked_card.id.empty())) {
                const std::string &thread = liked_card.thread.empty() ? liked_card.id : liked_card.thread;
                const bool active = shell_.comments_open(c.source, Subject::playlist, thread);
                actions.push_back({"liked-comments", "message-square", lyren::tr("Comments"),
                                   [this](Rect) {
                                       const auto &liked = shelf().liked;
                                       const auto &list = browser_.route().list;
                                       const auto *info = list ? list->playlist.get() : nullptr;
                                       const std::string_view cover = info && !info->cover.empty() ? std::string_view(info->cover)
                                                                      : !liked.cover.empty()       ? std::string_view(liked.cover)
                                                                      : list                       ? first_track_cover(list->tracks)
                                                                                                   : std::string_view{};
                                       shell_.toggle_comments(liked.source, Subject::playlist, liked.thread.empty() ? liked.id : liked.thread,
                                                              std::string(lyren::tr("Liked songs")), std::string(cover));
                                   },
                                   active ? ui::ButtonKind::tonal : ui::ButtonKind::secondary});
            }
            if (signed_in() && !liked_card.id.empty() && list && !list->tracks.empty()) {
                add_pin("liked-pin", liked_card);
            }
            if (signed_in() && list && !list->loading) {
                add_refresh("liked-refresh");
            }
            has_builtin_more = signed_in() && ((playlist && !playlist->about.empty()) || (list && !list->tracks.empty()));
            more_id = "liked-more";
        } else if (page == Page::cloud) {
            if (signed_in() && list && !list->loading) {
                add_refresh("cloud-refresh");
            }
        } else if (page == Page::recent) {
            has_recent_tabs = provider().features.recent_plays && signed_in();
            if (has_recent_tabs) {
                const auto seg_st = t.style(type::label, {}, text::medium);
                recent_tabs_w = std::max(160.f, std::ceil(p.measure(lyren::tr("This device"), seg_st)) + std::ceil(p.measure(lyren::tr("Cloud"), seg_st)) + 48.f);
                if (shelf().recent_tab == 1 && !shelf().recent_plays.loading) {
                    add_refresh("recent-refresh");
                }
            }
            const auto stats_lbl = lyren::tr("Listening stats");
            actions.push_back({"open-stats", "bar-chart", stats_lbl,
                               [this](Rect) {
                                   browser_.open(Page::stats);
                               },
                               ui::ButtonKind::secondary, ui.button_width(stats_lbl, true), true});
        } else if (page == Page::local_playlist) {
            if (!local_st_.pl_tracks.empty()) {
                actions.push_back({.id = "local-pl-export", .icon = "download", .label = lyren::tr("Export"), .submenu = [this, &ui] {
                                       return shell_.dialogs.export_playlist_items(ui, browser_.route().card.title, [this] {
                                           return local_st_.pl_tracks;
                                       });
                                   }});
                actions.push_back({"local-pl-migrate", "arrow-left-right", lyren::tr("Migrate to platform"), [this, &ui](Rect) {
                                       shell_.dialogs.migrate_playlist(ui, browser_.route().card.title, local_st_.pl_tracks);
                                   }});
            }
            has_builtin_more = true;
            more_id = "local-pl-more";
        } else if (page == Page::playlist) {
            const auto &caps = provider(c).capabilities;
            const bool editable = c.owned && caps.playlist_edit;
            if (caps.collect_playlists && c.collectable && !c.owned && list) {
                const bool collected = library_.kept({c.source, c.instance}, Library::Preference::playlist, c.id, playlist ? playlist->collected : std::nullopt).value_or(false);
                const float w = std::max(ui.button_width(lyren::tr("Saved"), true), ui.button_width(lyren::tr("Save"), true));
                actions.push_back({"collect-playlist", collected ? "star-fill" : "star", collected ? lyren::tr("Saved") : lyren::tr("Save"),
                                   [this, collected](Rect) {
                                       library_.set_collected(browser_.route().card, !collected);
                                   },
                                   ui::ButtonKind::secondary, w});
            }
            if (caps.comments[2] && c.commentable) {
                const auto &thread = c.thread.empty() ? c.id : c.thread;
                const bool active = shell_.comments_open(c.source, Subject::playlist, thread);
                actions.push_back({"playlist-comments", "message-square", lyren::tr("Comments"),
                                   [this](Rect) {
                                       const auto &card = browser_.route().card;
                                       shell_.toggle_comments(card.source, Subject::playlist, card.thread.empty() ? card.id : card.thread, card.title, card.cover);
                                   },
                                   active ? ui::ButtonKind::tonal : ui::ButtonKind::secondary});
            }
            if (list && !list->tracks.empty()) {
                add_pin("playlist-pin", c);
            }
            if (!editable && list && !list->loading) {
                add_refresh("playlist-refresh");
            }
            has_builtin_more = editable || (list && !list->tracks.empty()) || (playlist && !playlist->about.empty());
            more_id = "playlist-more";
        }

        const float play_w = ui.button_width(lyren::tr("Play all"), true);
        const float shuffle_full = ui.button_width(lyren::tr("Shuffle"), true);
        const bool recent_reserve_refresh = has_recent_tabs && (shelf().recent_tab != 1 || shelf().recent_plays.loading);
        auto measure_actions = [&](float h, float ck, float gap) {
            float w = play_w + gap + std::round(std::lerp(shuffle_full, h, ck));
            if (album_collect) {
                w += gap + std::round(std::lerp(album_collect_full, h, ck));
            }
            if (has_recent_tabs) {
                w += gap + recent_tabs_w;
            }
            for (const auto &a : actions) {
                w += gap + a.width(h, ck);
            }
            if (recent_reserve_refresh) {
                w += gap + h;
            }
            if (has_builtin_more) {
                w += gap + h;
            }
            return w;
        };
        const float wide_actions_w = measure_actions(control::large, 0.f, 10.f);
        const float compact_actions_w = measure_actions(control::medium, 1.f, 8.f);

        const Rect frame = page_frame(r);
        const uint64_t visit = browser_.route().serial;
        const HeaderLayout lay = resolve_header(ui, r, frame, wide_actions_w, compact_actions_w, visit, detail_.list_visit, detail_.list_compact, detail_.list_stacked,
                                                ui.id("list-compact"), ui.id("list-stacked"));
        if (lay.new_visit) {
            detail_.list_was_loading = false;
            detail_.list_art_prev.clear();
        }
        latch_margin(detail_.list_recent_wrap, lay.new_visit, has_recent_tabs ? (frame.w - compact_actions_w) : 1.f);
        const float rwk = has_recent_tabs ? ui.spring(ui::sub_id(ui.id("list-recent-wrap"), visit), detail_.list_recent_wrap ? 1.f : 0.f, 260.f) : 0.f;
        const float rw_y = smooth01(rwk / 0.55f);
        const float rw_x = smooth01((rwk - 0.40f) / 0.60f);

        const bool sticky_detail = page == Page::playlist || page == Page::local_playlist || page == Page::album;
        const bool built_in = page == Page::daily || page == Page::radar || page == Page::cloud || page == Page::liked || page == Page::recent || page == Page::pinned;
        const std::string_view display_title = built_in                                                                  ? lyren::tr(c.title)
                                               : !c.title.empty()                                                        ? std::string_view(c.title)
                                               : page == Page::album && !tracks.empty() && !tracks.front().album.empty() ? std::string_view(tracks.front().album)
                                               : page == Page::album                                                     ? lyren::tr("Album")
                                                                                                                         : lyren::tr("Playlist");
        const uint32_t art_px = static_cast<uint32_t>(Images::tier(lay.art_d * p.scale()));
        const std::string_view detail_art = !built_in ? resolve_cover(art_px, {c.cover}, tracks) : std::string_view{};
        const std::string_view detail_placeholder = page == Page::album ? "disc-album" : "list-music";
        // When playlist metadata arrives with a different CDN cover URL, keep showing the previous ready cover until
        // the new one finishes decoding instead of flashing back to a blank skeleton.
        bool next_art_ready = false;
        if (!detail_art.empty()) {
            const auto &next_art = images_.get(detail_art, art_px);
            next_art_ready = next_art.ready;
            if (next_art.ready && (detail_.list_art_prev.empty() || detail_.list_art_prev == detail_art || ui.progress(next_art.ready_at, 320, ease::standard) >= 1.f)) {
                detail_.list_art_prev = detail_art;
            }
        }
        const ui::Id tracks_scroll = scroll_id(ui, "tracks");
        const auto rows = shell_.tracks.prepare(tracks_scroll, tracks, version);
        const float hero_bottom_rel = std::max(28.f + lay.art_d, (lay.action_y - r.y) + lay.btn_h + (has_recent_tabs ? std::round((lay.btn_h + 10.f) * rw_y) : 0.f));
        const float body_top_rel = hero_bottom_rel + 24.f;
        const float err_banner_h = (!tracks.empty() && !list_error.empty()) ? 40.f : 0.f;

        float tracks_h = 0.f;
        float total_h = r.h;
        float off = 0.f;
        float pinned = 0.f;
        Rect scroll_clip = ui.clip();
        size_t sticky_mark = 0, sticky_end = 0;
        if (sticky_detail) {
            if (!tracks.empty()) {
                const size_t shown_n = rows.size();
                tracks_h = 42.f + (shown_n > 0 ? static_cast<float>(shown_n) * 56.f + 16.f : 188.f);
                total_h = std::max(r.h, body_top_rel + err_banner_h + tracks_h);
            }
            off = ui.begin_scroll(tracks_scroll, r, total_h);
            scroll_clip = ui.clip();
            pinned = !tracks.empty() ? smooth01((off - (hero_bottom_rel - 44.f)) / 44.f) : 0.f;
            sticky_mark = p.mark();
            const std::string_view sticky_art = (!detail_art.empty() && !next_art_ready && !detail_.list_art_prev.empty()) ? std::string_view(detail_.list_art_prev) : detail_art;
            draw_detail_sticky_bar(ui, r, frame, scroll_clip, pinned, sticky_art, false, detail_placeholder, display_title, rows);
            sticky_end = p.mark();
        }

        const Rect head{frame.x, r.y + 28.f - off, frame.w, lay.art_d};
        const Rect cov{head.x, head.y, lay.art_d, lay.art_d};
        const float action_y = lay.action_y - off;
        const CoverMorph morph = resolve_cover_morph(ui, page, cov, t.radius_l());
        size_t cov_mark = 0, cov_end = 0;
        std::move_only_function<void()> deferred_nav;
        const float head_a = sticky_detail ? (1.f - smooth01((off - (hero_bottom_rel - 64.f)) / 44.f)) : 1.f;
        if (head_a > 0.005f) {
            Fade head_fade(p, head_a);
            ui::Enabled head_live(ui, head_a > 0.35f, 1.f);
            switch (page) {
                case Page::liked: {
                    const std::string_view art_url = resolve_cover(art_px, {playlist ? std::string_view(playlist->cover) : std::string_view{}, shelf().liked.cover}, tracks);
                    if (!art_url.empty()) {
                        cover(ui, cov, art_url, t.radius_l(), "heart-fill");
                        const auto it = ui.interact(ui.id("list-link"), cov);
                        if (it.hovered) {
                            ui.cursor = wl::Cursor::pointer;
                        }
                        if (it.right_clicked && !shelf().liked.id.empty() && !share_url(shelf().liked).empty()) {
                            shell_.dialogs.link_menu(ui, it.px, it.py, shelf().liked);
                        } else if (it.clicked) {
                            shell_.dialogs.show_picture(ui, std::string(art_url), 1);
                        }
                    } else {
                        built_in_art(p, t, cov, special_hue(Page::liked), t.radius_l(), "heart-fill");
                    }
                    break;
                }
                case Page::recent:
                    built_in_art(p, t, cov, special_hue(Page::recent), t.radius_l(), "history");
                    break;
                case Page::pinned:
                    built_in_art(p, t, cov, special_hue(Page::pinned), t.radius_l(), "pin");
                    break;
                case Page::cloud:
                    built_in_art(p, t, cov, special_hue(Page::cloud), t.radius_l(), "cloud");
                    break;
                case Page::radar:
                    built_in_art(p, t, cov, 0.78f, t.radius_l(), "radio");
                    break;
                case Page::daily: {
                    built_in_art(p, t, cov, 0.98f, t.radius_l(), "");
                    const float day_fs = std::round(std::lerp(std::lerp(type::numeral + 8, 42.f, lay.ck), 32.f, lay.sk));
                    ui.label(cov, int_text(static_cast<unsigned>(browser_.today().day())), t.style(day_fs, white, text::semibold), Align::center);
                    break;
                }
                default: {
                    cov_mark = p.mark();
                    {
                        const float saved_a = p.alpha();
                        if (morph.k < 1.f) {
                            p.set_alpha(std::lerp(shell_.page_alpha() * head_a, saved_a, morph.k));
                        }
                        if (!detail_art.empty() && !detail_.list_art_prev.empty() && detail_.list_art_prev != detail_art) {
                            // Keep showing the previous ready cover while a new URL loads, then cross-dissolve.
                            cover(ui, morph.rect, detail_.list_art_prev, morph.radius, detail_placeholder);
                            const auto &next_art = images_.get(detail_art, static_cast<uint32_t>(Images::tier(morph.rect.w * p.scale())));
                            if (next_art.ready) {
                                Fade swap(p, ui.progress(next_art.ready_at, 320, ease::standard));
                                p.image(morph.rect, next_art.tex, morph.radius);
                                p.rect(morph.rect, {}, morph.radius, t.surface_edge(0.85f), 1);
                            }
                        } else {
                            cover(ui, morph.rect, detail_art, morph.radius, detail_placeholder);
                        }
                        p.set_alpha(saved_a);
                    }
                    cov_end = p.mark();

                    const auto it = ui.interact(ui.id("list-link"), cov);
                    if (it.hovered && !detail_art.empty()) {
                        ui.cursor = wl::Cursor::pointer;
                    }
                    if (it.right_clicked && (page == Page::playlist || page == Page::album)) {
                        shell_.dialogs.link_menu(ui, it.px, it.py, c);
                    } else if (it.clicked && !detail_art.empty()) {
                        shell_.dialogs.show_picture(ui, std::string(detail_art), 1);
                    }
                    break;
                }
            }

            {
                Fade text_fade(p, std::lerp(0.65f, 1.f, morph.text_in));
                const float text_shift = (1.f - morph.text_in) * 6.f;
                const float tx = lay.tx, tw = lay.tw;
                const TextStyle sub = t.style(type::label, t.text_dim);
                const auto *album = page == Page::album && list && list->loaded && (!list->album.artist.empty() || !list->album.date.empty()) ? &list->album : nullptr;
                const bool rich_meta = album || (playlist && (!playlist->creator.empty() || !playlist->about.empty() || !playlist->tags.empty() || playlist->play_count >= 0 ||
                                                              playlist->subscribed_count >= 0));
                const bool has_about = rich_meta && (album ? album->about : playlist->about).find_first_not_of(" \t\r\n") != std::string::npos;
                const float about_a = has_about ? smooth01((0.5f - lay.ck) / 0.5f) : 0.f;
                const float title_y_inline = head.y + std::round(std::lerp(has_about ? 4.f : 12.f, 6.f, lay.ck));
                const float title_y = std::round(std::lerp(title_y_inline, head.y + 13.f, lay.sk)) + text_shift;
                const float title_h = std::round(std::lerp(38.f, 30.f, lay.ck));
                ui.label({tx, title_y, tw, title_h}, display_title, t.style(lay.ck > 0.5f ? type::title : type::display, t.text, text::semibold));
                const float sub_y = title_y + title_h + 6.f;
                if (rich_meta) {
                    const auto &author = album ? album->artist : playlist->creator;
                    const auto &id = album ? album->artist_id : playlist->creator_id;
                    const auto &about = album ? album->about : playlist->about;
                    const TextStyle author_st = t.style(type::label, t.text.mix(t.text_dim, 0.15f), text::medium);
                    const TextStyle stat_st = t.style(type::label, t.text_dim, text::tabular_nums);
                    const float right = tx + tw;
                    float mx = tx;
                    if (!author.empty()) {
                        const float aw = std::min(std::ceil(p.measure(author, author_st)) + 1.f, tw);
                        const Rect author_rect{mx, sub_y, aw, 22};
                        if (!id.empty() && (album || provider(c).capabilities.profiles)) {
                            if (ui.link(ui.id(album ? "album-artist" : "playlist-creator"), author_rect, author, author_st)) {
                                if (album) {
                                    const Card target{
                                        .kind = CardKind::artist, .source = c.source, .instance = c.instance, .id = id, .title = author.substr(0, author.find(" / "))};
                                    deferred_nav = [this, target] {
                                        browser_.open(Page::artist, target);
                                    };
                                } else {
                                    deferred_nav = [this, src = c.source, uid = id, name = author] {
                                        browser_.open_profile(src, uid, name, "");
                                    };
                                }
                            }
                        } else {
                            ui.label(author_rect, author, author_st);
                        }
                        mx += aw;
                    }
                    const bool has_stats = album ? (!album->date.empty() || !album->company.empty()) : true;
                    if (!author.empty() && has_stats && mx + 24 < right) {
                        mx += 10.f;
                        p.rect({std::round(mx), std::round(sub_y + 6.f), 1.f, 10.f}, t.line(1.4f));
                        mx += 11.f;
                    }
                    auto put_meta = [&](std::string_view text) {
                        if (text.empty() || mx >= right - 16) {
                            return;
                        }
                        const float w = std::ceil(p.measure(text, stat_st)) + 1.f;
                        const float rem = right - mx;
                        if (w <= rem) {
                            ui.label({mx, sub_y, w, 22}, text, stat_st);
                            mx += w + 12.f;
                        } else if (rem > 32) {
                            ui.label({mx, sub_y, rem, 22}, text, stat_st);
                            mx = right;
                        }
                    };
                    if (album) {
                        put_meta(album->date);
                        put_meta(album->company);
                    } else {
                        const int count = page == Page::liked && list && list->loaded ? static_cast<int>(tracks.size())
                                          : playlist->count >= 0                      ? playlist->count
                                                                                      : static_cast<int>(tracks.size());
                        if (!detail_.caption_playlist.owner_equal(list->playlist) || detail_.caption_language != language() || detail_.caption_count != count) {
                            detail_.caption_playlist = list->playlist;
                            detail_.caption_language = language();
                            detail_.caption_count = count;
                            detail_.playlist_songs = lyren::trf("{} songs", count);
                            detail_.playlist_plays = playlist->play_count > 0 ? lyren::trf("{} plays", short_number(playlist->play_count)) : std::string{};
                            detail_.playlist_saves = playlist->subscribed_count > 0 ? lyren::trf("{} saves", short_number(playlist->subscribed_count)) : std::string{};
                            detail_.playlist_preview = collapse_summary(about);
                        }
                        put_meta(detail_.playlist_songs);
                        put_meta(detail_.playlist_plays);
                        put_meta(detail_.playlist_saves);
                        const TextStyle tag_st = t.style(type::micro, t.text_dim);
                        const bool is_private = playlist->hidden.value_or(c.hidden.value_or(false));
                        if (is_private) {
                            const auto priv_sv = lyren::tr("Private");
                            const float pill_w = std::ceil(p.measure(priv_sv, tag_st)) + 16.f;
                            if (mx + pill_w <= right) {
                                const Rect pill{mx, std::round(sub_y + 1.f), pill_w, 20.f};
                                p.rect(pill, t.fill(1.1f), t.round(pill.h));
                                ui.label(pill, priv_sv, tag_st, Align::center);
                                mx += pill_w + 6.f;
                            }
                        }
                        for (const auto &tag : playlist->tags | std::views::take(3)) {
                            if (tag.empty()) {
                                continue;
                            }
                            const float pill_w = std::ceil(p.measure(tag, tag_st)) + 16.f;
                            if (mx + pill_w > right) {
                                break;
                            }
                            const Rect pill{mx, std::round(sub_y + 1.f), pill_w, 20.f};
                            p.rect(pill, t.fill(0.95f), t.round(pill.h));
                            ui.label(pill, tag, tag_st, Align::center);
                            mx += pill_w + 6.f;
                        }
                    }
                    if (about_a > 0.01f) {
                        Fade about_fade(p, about_a);
                        ui::Enabled about_live(ui, about_a >= 0.5f, 1.f);
                        if (album && !detail_.caption_album.owner_equal(list)) {
                            detail_.caption_album = list;
                            detail_.album_preview = collapse_summary(about);
                        }
                        const std::string_view preview = album ? std::string_view(detail_.album_preview) : std::string_view(detail_.playlist_preview);
                        if (!preview.empty() &&
                            ui.link(ui.id(album ? "album-about" : "playlist-about"), {tx, sub_y + 26.f, tw, 20.f}, preview, t.style(type::caption, t.faint()))) {
                            show_notes(ui, album ? std::string_view(c.title) : display_title, about);
                        }
                    }
                } else {
                    detail_.subtitle.clear();
                    auto caption = [&](std::string_view fmt, const auto &...args) {
                        std::vformat_to(std::back_inserter(detail_.subtitle), lyren::tr(fmt), std::make_format_args(args...));
                    };
                    if (page == Page::daily) {
                        caption("{}, made for your taste", std::string_view(date_label(browser_.today())));
                    } else if (page == Page::recent) {
                        caption(shelf().recent_tab == 0 || !signed_in() ? "{} songs, on this device" : "{} songs, from all your devices", tracks.size());
                    } else if (page == Page::liked && list) {
                        caption("{} songs", tracks.size());
                    } else if (page == Page::pinned) {
                        const bool caching = pins_.caching();
                        if (!detail_.pinned_cache_pending && (detail_.pinned_cache_checked < 0 || ui.now - detail_.pinned_cache_checked >= 5.0 ||
                                                              detail_.pinned_cache_count != tracks.size() || detail_.pinned_was_caching != caching)) {
                            detail_.pinned_cache_pending = true;
                            detail_.pinned_cache_checked = ui.now;
                            detail_.pinned_cache_count = tracks.size();
                            detail_.pinned_was_caching = caching;
                            audio::Spool::update_cache(audio::Spool::CacheAction::inspect, [this, gate = cache_gate_](audio::Spool::CacheStats stats) {
                                gate->post([this, stats] {
                                    detail_.pinned_cache_pending = false;
                                    if (detail_.pinned_cache_bytes != stats.pinned) {
                                        detail_.pinned_cache_bytes = stats.pinned;
                                        env_.redraw();
                                    }
                                });
                            });
                        }
                        caption("{} songs, {}", tracks.size(), std::string_view(format_bytes(detail_.pinned_cache_bytes)));
                        if (caching) {
                            std::format_to(std::back_inserter(detail_.subtitle), ", {}", lyren::tr("Caching..."));
                        }
                    } else if (page == Page::cloud && list) {
                        if (list->cloud_total > 0) {
                            caption("Cloud uploads ({} songs, {} / {})", tracks.size(), std::string_view(format_bytes(list->cloud_used)),
                                    std::string_view(format_bytes(list->cloud_total)));
                        } else {
                            caption("Cloud uploads ({} songs)", tracks.size());
                        }
                    } else if (page == Page::local_playlist) {
                        caption("{} songs, drag to reorder", tracks.size());
                    } else if (built_in) {
                        detail_.subtitle = lyren::tr(c.subtitle);
                    } else {
                        detail_.subtitle = card_subtitle(c);
                    }
                    ui.label({tx, sub_y, tw, 20}, detail_.subtitle, sub);
                }
            }

            {
                Fade act_fade(p, std::lerp(0.65f, 1.f, morph.act_in));
                const float ay = action_y + (1.f - morph.act_in) * 6.f;
                // Action row: Play all + Shuffle, page-specific controls, and automatic overflow into the More menu when tight.
                const float gap = std::lerp(10.f, 8.f, lay.ck);
                float ax = play_buttons(ui, lay.action_x, ay, rows, lay.btn_h, lay.ck);
                if (album_collect) {
                    ax += collection_button(ui, ax, ay, lay.btn_h, lay.ck) + gap;
                }
                if (has_recent_tabs) {
                    const std::array<std::string_view, 2> tabs = {lyren::tr("This device"), lyren::tr("Cloud")};
                    const float seg_w = std::min(recent_tabs_w, frame.w);
                    const float seg_x = std::round(std::lerp(ax, frame.x, rw_x));
                    const float seg_y = std::round(std::lerp(ay, ay + lay.btn_h + 10.f, rw_y));
                    const int prev_tab = shelf().recent_tab;
                    if (ui.segmented(ui.id("recent-tabs"), {seg_x, seg_y, seg_w, lay.btn_h}, tabs, shelf().recent_tab, true)) {
                        browser_.tab_direction = shelf().recent_tab > prev_tab ? 1 : -1;
                        browser_.tab_since = ui.now;
                        browser_.reset_selection();
                        ui.scroll_to(tracks_scroll, 0);
                        browser_.ensure();
                    }
                    ax += std::round(std::lerp(seg_w + gap, 0.f, rw_x));
                }

                // Decide overflow against settled target widths so buttons never flicker in/out mid-spring.
                const float target_h = detail_.list_compact ? control::medium : control::large;
                const float target_ck = detail_.list_compact ? 1.f : 0.f;
                const float target_gap = detail_.list_compact ? 8.f : 10.f;
                const float row_budget = detail_.list_stacked ? frame.w : detail_.list_compact ? lay.compact_tw : lay.wide_tw;
                float used_w = play_w + target_gap + std::round(std::lerp(shuffle_full, target_h, target_ck));
                if (album_collect) {
                    used_w += target_gap + std::round(std::lerp(album_collect_full, target_h, target_ck));
                }
                if (has_recent_tabs && !detail_.list_recent_wrap) {
                    used_w += target_gap + std::min(recent_tabs_w, frame.w);
                }
                float extra_w = has_builtin_more ? (target_gap + target_h) : 0.f;
                for (const auto &a : actions) {
                    extra_w += target_gap + a.width(target_h, target_ck);
                }
                size_t visible_n = actions.size();
                bool show_more = has_builtin_more;
                if (used_w + extra_w > row_budget + 0.5f) {
                    show_more = true;
                    const float limit = row_budget - (target_gap + target_h) + 0.5f;
                    visible_n = 0;
                    float cur = used_w;
                    for (size_t i = 0; i < actions.size(); ++i) {
                        const float bw = actions[i].width(target_h, target_ck);
                        if (cur + target_gap + bw <= limit) {
                            cur += target_gap + bw;
                            visible_n = i + 1;
                        } else {
                            break;
                        }
                    }
                }

                for (size_t i = 0; i < visible_n; ++i) {
                    auto &a = actions[i];
                    const float bw = a.width(lay.btn_h, lay.ck);
                    const Rect br{ax, ay, bw, lay.btn_h};
                    const bool clicked =
                        a.full_w > 0.f ? morph_button(ui, ui.id(a.id), br, a.label, a.kind, a.icon, lay.ck, a.full_w) : ui.button(ui.id(a.id), br, "", a.kind, a.icon, a.label);
                    if (clicked) {
                        if (a.run) {
                            if (a.defer) {
                                deferred_nav = [fn = std::move(a.run), br]() mutable {
                                    fn(br);
                                };
                            } else {
                                a.run(br);
                            }
                        } else if (a.submenu) {
                            ui.open_menu(br.x, br.bottom() + 6.f, a.submenu());
                        }
                    }
                    ax += bw + gap;
                }
                if (show_more) {
                    const Rect more_r{ax, ay, lay.btn_h, lay.btn_h};
                    if (ui.button(ui.id(more_id), more_r, "", ui::ButtonKind::secondary, "ellipsis", lyren::tr("More"))) {
                        std::vector<ui::MenuItem> items;
                        for (size_t i = visible_n; i < actions.size(); ++i) {
                            auto &a = actions[i];
                            if (a.submenu) {
                                items.push_back({.icon = std::string(a.icon), .label = std::string(a.label), .children = a.submenu()});
                            } else {
                                items.push_back({std::string(a.icon), std::string(a.label), [this, visit, fn = std::move(a.run), more_r]() mutable {
                                                     if (browser_.route().serial == visit) {
                                                         fn(more_r);
                                                     }
                                                 }});
                            }
                        }
                        const size_t overflow_n = items.size();
                        auto append_sep = [&] {
                            if (overflow_n > 0 && items.size() == overflow_n) {
                                items.push_back({});
                            }
                        };
                        if (has_builtin_more && page == Page::liked) {
                            const std::string title(lyren::tr("Liked songs"));
                            if (playlist && !playlist->about.empty()) {
                                append_sep();
                                items.push_back({"info", std::string(lyren::tr("About")), [&ui, title, info = list->playlist] {
                                                     show_notes(ui, title, info->about);
                                                 }});
                            }
                            if (list && !list->tracks.empty()) {
                                append_sep();
                                items.push_back({.icon = "download", .label = std::string(lyren::tr("Export")), .children = shell_.dialogs.export_playlist_items(ui, title, [list] {
                                                     return list->tracks;
                                                 })});
                                items.push_back({"arrow-left-right", std::string(lyren::tr("Migrate to platform")), [this, &ui, title, list] {
                                                     shell_.dialogs.migrate_playlist(ui, title, list->tracks);
                                                 }});
                            }
                        } else if (has_builtin_more && page == Page::local_playlist) {
                            append_sep();
                            items.push_back({"upload", std::string(lyren::tr("Import playlist")), [this, &ui] {
                                                 shell_.dialogs.import_playlist(ui);
                                             }});
                            items.push_back({"pencil", std::string(lyren::tr("Rename")), [this, &ui, c] {
                                                 shell_.dialogs.edit_local_playlist(ui, c);
                                             }});
                            items.push_back({"trash", std::string(lyren::tr("Delete playlist")),
                                             [this, &ui, c] {
                                                 shell_.dialogs.confirm_delete(ui, c);
                                             },
                                             true});
                        } else if (has_builtin_more && page == Page::playlist) {
                            const bool saving = c.owned && library_.shelf(c.source, c.instance).playlist_writes.contains(c.id);
                            if (saving && overflow_n == 0) {
                                env_.notify(std::string(lyren::tr("The playlist is still saving")), "list-music");
                            } else if (!saving) {
                                const auto &caps = provider(c).capabilities;
                                const bool editable = c.owned && caps.playlist_edit;
                                if (playlist && !playlist->about.empty()) {
                                    append_sep();
                                    items.push_back({"info", std::string(lyren::tr("About")), [&ui, title = c.title, info = list->playlist] {
                                                         show_notes(ui, title.empty() ? lyren::tr("Playlist") : std::string_view(title), info->about);
                                                     }});
                                }
                                if (editable && caps.playlist_order && list && !list->loading) {
                                    append_sep();
                                    items.push_back({"list-ordered", std::string(lyren::tr(list->ordering ? "Done reordering" : "Reorder songs")), [this, c, list] {
                                                         if (!provider(c).logged_in()) {
                                                             return env_.notify(
                                                                 lyren::trf("Sign in to {} to reorder this playlist", lyren::tr(env_.source_name(c.source, c.instance))), "user");
                                                         }
                                                         list->ordering = !list->ordering;
                                                         if (list->ordering && list->refreshing) {
                                                             ++list->gen;
                                                             list->refreshing = false;
                                                         }
                                                         browser_.reset_selection();
                                                         if (list->ordering) {
                                                             env_.notify(std::string(lyren::tr("Drag rows or use the arrows to move songs")), "list-ordered");
                                                         }
                                                     }});
                                }
                                if (editable && list && !list->loading && !list->saving_order) {
                                    append_sep();
                                    items.push_back({"refresh-cw", std::string(lyren::tr("Refresh")), [this, c, list] {
                                                         spawn(browser_.load_list(list, Page::playlist, c));
                                                         spawn(library_.load({c.source, c.instance}));
                                                     }});
                                }
                                if (list && !list->tracks.empty()) {
                                    append_sep();
                                    items.push_back(
                                        {.icon = "download", .label = std::string(lyren::tr("Export")), .children = shell_.dialogs.export_playlist_items(ui, c.title, [list] {
                                             return list->tracks;
                                         })});
                                    items.push_back({"arrow-left-right", std::string(lyren::tr("Migrate to platform")), [this, &ui, title = c.title, list] {
                                                         shell_.dialogs.migrate_playlist(ui, title, list->tracks);
                                                     }});
                                }
                                if (auto link = share_url(c); !link.empty()) {
                                    append_sep();
                                    items.push_back({"copy", std::string(lyren::tr("Copy link")), [&ui, link = std::move(link)] {
                                                         ui.copy = link;
                                                         ui.toast(std::string(lyren::tr("Link copied")), "copy");
                                                     }});
                                }
                                if (c.owned && caps.playlist_edit) {
                                    if (!items.empty()) {
                                        items.push_back({});
                                    }
                                    Card edit_card = c;
                                    if (playlist && playlist->hidden.has_value()) {
                                        edit_card.hidden = playlist->hidden;
                                    }
                                    const std::string edit_about = playlist ? playlist->about : std::string{};
                                    const bool has_info = playlist != nullptr;
                                    items.push_back({"pencil", std::string(lyren::tr("Edit playlist")), [this, &ui, edit_card, edit_about, has_info] {
                                                         shell_.dialogs.edit_playlist(ui, edit_card, {}, edit_about, has_info);
                                                     }});
                                    items.push_back({"trash", std::string(lyren::tr("Delete playlist")),
                                                     [this, &ui, c] {
                                                         shell_.dialogs.confirm_delete(ui, c);
                                                     },
                                                     true});
                                }
                            }
                        }
                        if (!items.empty()) {
                            ui.open_menu(more_r.x, more_r.bottom() + 6.f, std::move(items));
                        }
                    }
                }
            }
        }

        if (sticky_detail) {
            const float cut_y = pinned > 0.01f ? std::lerp(scroll_clip.y, r.y + sticky_bar_h, smooth01(pinned / 0.35f)) : scroll_clip.y;
            ui.push_clip({scroll_clip.x, cut_y, scroll_clip.w, std::max(0.f, scroll_clip.bottom() - cut_y)});
        }

        Rect body{head.x - 12, r.y + body_top_rel - off, head.w + 24, r.bottom() - (r.y + body_top_rel)};
        {
            Fade tab_fade(p, page == Page::recent ? tab_enter(ui, body) : 1.f);
            const bool login = Browser::needs_login(page) && !signed_in();
            const bool show_retry = !loading && !login && !list_error.empty();
            const Rect status_r = show_retry ? Rect{body.x, body.y, body.w, std::max(0.f, body.h - 52.f)} : body;
            if (tracks.empty() && page_status(ui, status_r, loading, list_error, login, Placeholder::rows)) {
                detail_.list_was_loading = loading && !login;
                if (show_retry) {
                    const auto box = ui::center(status_r, std::min(status_r.w, 360.f), 116.f);
                    const float rw = ui.button_width(lyren::tr("Retry"), true);
                    if (ui.button(ui.id("list-retry"), {box.x + (box.w - rw) / 2, box.bottom() + 14.f, rw, control::medium}, lyren::tr("Retry"), ui::ButtonKind::secondary,
                                  "refresh-cw")) {
                        browser_.reload_list();
                    }
                }
            } else if (tracks.empty()) {
                detail_.list_was_loading = false;
                if (page == Page::pinned) {
                    empty(ui, body, "pin", lyren::tr("No offline songs yet"), lyren::tr("Cache songs or playlists to keep them available offline"));
                } else if (page == Page::local_playlist) {
                    empty(ui, body, "list-music", lyren::tr("No songs here yet"), lyren::tr("Add songs from any platform or import a playlist"));
                } else {
                    empty(ui, body, "music", lyren::tr(page == Page::similar ? "No similar songs found" : "No songs here yet"));
                }
            } else {
                if (!list_error.empty()) {
                    const Rect retry = ui::cut_top(body, 40).inset(12, 0);
                    const float w = ui.button_width(lyren::tr("Retry"), true);
                    ui.label({retry.x, retry.y, retry.w - w - 12, 32}, lyren::tr(list_error), t.style(type::caption, t.danger));
                    if (ui.button(ui.id("list-retry"), {retry.right() - w, retry.y, w, control::small + 4}, lyren::tr("Retry"), ui::ButtonKind::secondary, "refresh-cw")) {
                        browser_.reload_list();
                        if (c.owned) {
                            spawn(library_.load({c.source, c.instance}));
                        }
                    }
                }
                const double row_since = std::max(browser_.entered + 0.04, since);
                if (detail_.list_was_loading) {
                    // Dissolve the loading skeleton smoothly underneath the cascading rows instead of flashing blank.
                    const float arrive = ui.progress(row_since, 180.f, ease::standard);
                    if (arrive < 1.f) {
                        Fade skel_fade(p, 1.f - arrive);
                        page_status(ui, body, true, "", false, Placeholder::rows);
                    } else {
                        detail_.list_was_loading = false;
                    }
                }
                if (sticky_detail) {
                    const Tracks::ScrollHost host{
                        .scroll_id = tracks_scroll,
                        .viewport = r,
                        .offset = off,
                        .list_top_rel = body_top_rel + err_banner_h,
                        .sticky_top = pinned > 0.01f ? sticky_bar_h : 0.f,
                    };
                    shell_.tracks.list(ui, {body.x, body.y, body.w, tracks_h}, tracks_scroll, rows, row_since, &host);
                } else {
                    shell_.tracks.list(ui, body, tracks_scroll, rows, row_since);
                }
            }
        }

        if (sticky_detail) {
            ui.pop_clip();
            if (pinned > 0.01f) {
                p.raise(sticky_mark, sticky_end);
            } else if (morph.k < 1.f && cov_end > cov_mark) {
                p.raise(cov_mark, cov_end);
            }
            ui.end_scroll();
        }
        if (deferred_nav) {
            deferred_nav();
        }
    }

} // namespace lyren
