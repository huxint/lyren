#include "app/view/tracks.hpp"

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <functional>
#include <inplace_vector>
#include <numeric>

#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"
#include "ui/reorder.hpp"

namespace lyren {

    using ui::Align;
    using ui::Rect;
    namespace type = ui::type;
    namespace pace = ui::pace;
    namespace control = ui::control;

    namespace {
        constexpr float track_row_h = 56;

        int fold_compare(std::string_view a, std::string_view b) {
            const size_t n = std::min(a.size(), b.size());
            for (size_t i = 0; i < n; ++i) {
                const unsigned char ca = ascii_fold(a[i]);
                const unsigned char cb = ascii_fold(b[i]);
                if (ca != cb) {
                    return ca < cb ? -1 : 1;
                }
            }
            return a.size() < b.size() ? -1 : a.size() > b.size() ? 1 : 0;
        }

        void filter_rows(std::vector<uint32_t> &rows, const std::vector<Track> &tracks, std::string_view query) {
            // Match each word against the remaining rows. Platform names are shared by every song from that service.
            while (!query.empty() && !rows.empty()) {
                const auto word = query.substr(0, query.find_first_of(" \t"));
                const auto match = matches_query(word);
                std::array<bool, source_kinds.size()> sources;
                std::ranges::transform(source_kinds, sources.begin(), [&](const Platform &p) {
                    return match(p.short_name) || match(lyren::tr(p.short_name));
                });
                std::erase_if(rows, [&](uint32_t index) {
                    const auto &t = tracks[index];
                    return !sources[static_cast<size_t>(platform(t.source).source)] && !match(t.title) && !match(t.alias) && !match(t.artist) && !match(t.album);
                });
                query = trim(query.substr(word.size()));
            }
        }
    } // namespace

    void Tracks::remove_from_local_playlist(ui::Ui &ui, std::string id, std::span<const Track> targets, bool single) {
        auto removed = local_playlists_.remove_tracks(id, targets);
        if (!single) {
            browser_.reset_selection();
        }
        if (!removed.empty()) {
            auto message = single ? std::string(lyren::tr("Removed from playlist")) : lyren::trf("Removed {} songs", removed.size());
            ui.toast(std::move(message), "list-minus", false, std::string(lyren::tr("Undo")), [this, id = std::move(id), removed = std::move(removed)] {
                local_playlists_.restore_tracks(id, removed);
            });
        }
    }

    TrackView Tracks::prepare(ui::Id id, const std::vector<Track> &tracks, uint64_t version) {
        const auto &route = browser_.route();
        auto &picked = browser_.selection();
        if (picked.list != &tracks) {
            browser_.reset_selection();
            picked.list = &tracks;
        }
        const bool ordering = route.page == Page::playlist && route.list && route.list->ordering;
        if (view_id_ != id || view_source_ != &tracks || view_route_serial_ != route.serial || view_tab_since_ != browser_.tab_since ||
            (ordering && (sort_key_ != SortKey::none || filtering()))) {
            view_id_ = id;
            view_source_ = &tracks;
            playing_selection_ = -1;
            view_route_serial_ = route.serial;
            view_tab_since_ = browser_.tab_since;
            sort_key_ = SortKey::none;
            sort_desc_ = false;
            sort_since_ = -10;
            filter_open_ = filter_focus_ = filter_had_focus_ = false;
            filter_.clear();
            cached_order_ = {};
            drag_from_ = drag_to_ = -1;
            dragging_ = false;
        }
        const auto query = trim(filter_);
        const bool projected = !query.empty() || sort_key_ != SortKey::none;
        const Order order{tracks.data(), tracks.size(), version, sort_key_, sort_desc_, language()};
        const bool same_order = cached_order_ == order;
        if (same_order && cached_filter_ == query) {
            return {tracks, projected ? &view_order_ : nullptr};
        }
        // Extending the filter can only remove rows, leaving the current sort order intact.
        const bool narrow = same_order && (sort_key_ != SortKey::none || !cached_filter_.empty()) && query.starts_with(cached_filter_);
        cached_order_ = order;
        cached_filter_.assign(query);
        chosen_all_rev_ = range_rev_ = 0;
        if (!projected) {
            view_order_ = std::vector<uint32_t>{};
            return tracks;
        }
        if (!narrow) {
            view_order_.resize(tracks.size());
            std::ranges::iota(view_order_, 0u);
        }
        filter_rows(view_order_, tracks, query);
        if (!narrow && sort_key_ != SortKey::none) {
            const SortKey key = sort_key_;
            const bool desc = sort_desc_;
            std::ranges::stable_sort(view_order_, [key, desc, &tracks](uint32_t i, uint32_t j) {
                const auto &a = tracks[i], &b = tracks[j];
                int cmp = 0;
                switch (key) {
                    case SortKey::title:
                        cmp = fold_compare(a.title, b.title);
                        break;
                    case SortKey::album:
                        if (a.album.empty() != b.album.empty()) {
                            return !a.album.empty();
                        }
                        cmp = fold_compare(a.album, b.album);
                        break;
                    case SortKey::duration:
                        cmp = a.duration < b.duration ? -1 : a.duration > b.duration ? 1 : 0;
                        break;
                    case SortKey::none:
                        break;
                }
                return desc ? cmp > 0 : cmp < 0;
            });
        }
        const TrackView shown{tracks, &view_order_};
        if (picked.selected >= 0 && shown.row(picked.selected) < 0) {
            picked.selected = picked.anchor = -1;
        }
        return shown;
    }

    bool Tracks::handle_key(ui::Ui &ui, const wl::KeyEvent &key) {
        if (!has_list()) {
            return false;
        }
        const uint32_t mods = key.mods & (wl::mod_ctrl | wl::mod_alt | wl::mod_shift | wl::mod_super);
        if (mods == wl::mod_ctrl && (key.keysym == XKB_KEY_a || key.keysym == XKB_KEY_A)) {
            select_all();
            return true;
        }
        if (mods && mods != wl::mod_shift) {
            return false;
        }
        auto &picked = browser_.selection();
        const auto shown = *active_tracks_;
        const int count = static_cast<int>(shown.size());
        const int current = shown.row(picked.selected);
        if (!mods && !key.repeat && (key.keysym == XKB_KEY_Return || key.keysym == XKB_KEY_KP_Enter)) {
            if (picked.choosing) {
                if (!picked.chosen.empty()) {
                    playback_.play(picked.of(shown), 0);
                }
            } else if (current >= 0) {
                playback_.play(shown.copy(), current);
            }
            return picked.choosing || current >= 0;
        }
        if (current < 0) {
            return false;
        }
        const int page = std::max(1, static_cast<int>((active_view_h_ - active_sticky_top_) / track_row_h));
        int delta;
        switch (key.keysym) {
            case XKB_KEY_Up:
            case XKB_KEY_KP_Up:
                delta = -1;
                break;
            case XKB_KEY_Down:
            case XKB_KEY_KP_Down:
                delta = 1;
                break;
            case XKB_KEY_Page_Up:
            case XKB_KEY_KP_Page_Up:
                delta = -page;
                break;
            case XKB_KEY_Page_Down:
            case XKB_KEY_KP_Page_Down:
                delta = page;
                break;
            case XKB_KEY_Home:
            case XKB_KEY_KP_Home:
                delta = -current;
                break;
            case XKB_KEY_End:
            case XKB_KEY_KP_End:
                delta = count - 1 - current;
                break;
            default:
                return false;
        }
        const int next = std::clamp(current + delta, 0, count - 1);
        if (mods == wl::mod_shift) {
            int anchor = picked.choosing ? shown.row(picked.anchor) : -1;
            if (anchor < 0) {
                anchor = current;
                picked.anchor = picked.selected;
            }
            // Only adjust the moving edge of a contiguous range. Duplicate songs share a selection key.
            if (range_rev_ == picked.revision && std::ssize(picked.chosen) == std::abs(current - anchor) + 1) {
                for (int at = current; at != next;) {
                    const int prev = at;
                    at += at < next ? 1 : -1;
                    if (std::abs(at - anchor) > std::abs(prev - anchor)) {
                        picked.chosen.insert(lyren::key(shown[at]));
                    } else {
                        with_key(shown[prev], [&](std::string_view id) {
                            picked.chosen.erase(id);
                        });
                    }
                }
                picked.selected = shown.source_index(next);
                ++picked.revision;
            } else {
                picked.chosen.clear();
                browser_.choose(shown, next, true);
            }
            range_rev_ = picked.revision;
            if (std::abs(next - anchor) + 1 == count) {
                chosen_all_rev_ = range_rev_;
                chosen_all_ = true;
            }
        } else {
            if (picked.choosing) {
                browser_.reset_selection();
                picked.list = &shown.source;
            }
            picked.selected = shown.source_index(next);
        }
        const float top = active_rows_top_rel_ + static_cast<float>(next) * track_row_h;
        const float bottom = top + track_row_h;
        const float off = ui.scroll_offset(active_scroll_id_);
        const float min_vis = off + (off > 0.f ? active_sticky_top_ : 0.f);
        if (top < min_vis) {
            ui.scroll_to(active_scroll_id_, next == 0 ? 0.f : std::max(0.f, top - active_sticky_top_), true);
        } else if (active_view_h_ > track_row_h + active_sticky_top_ && bottom > off + active_view_h_) {
            ui.scroll_to(active_scroll_id_, bottom - active_view_h_, true);
        }
        return true;
    }

    void Tracks::select_all() {
        if (!has_list()) {
            return;
        }
        browser_.choose_all(*active_tracks_);
    }

    bool Tracks::list(ui::Ui &ui, Rect r, ui::Id id, TrackView shown, double since, const ScrollHost *host) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        auto &picked = browser_.selection();
        const auto &route = browser_.route();
        const auto &tracks = shown.source;
        // The page's own playlist: the listener's to take songs out of and to put in order.
        const bool editable = route.page == Page::playlist && route.list && &tracks == &route.list->tracks;
        const bool local_pl = route.page == Page::local_playlist;
        const bool ordering = editable && route.list->ordering;
        if (picked.selected >= static_cast<int>(tracks.size())) {
            picked.selected = picked.anchor = -1;
        }
        // Release the previous song's single selection when playback moves on. Other selections belong to the user.
        if (playing_selection_ >= 0 && picked.selected == playing_selection_ && !picked.choosing && !playback_.is_active(tracks[picked.selected])) {
            picked.selected = -1;
        }
        // Every track can be added to a local mixed playlist, even without platform playlist editing or sign-in.
        const bool can_add_playlist = !tracks.empty();
        const bool online_order_busy = ordering && (route.list->saving_order || route.list->loading || !route.list->error.empty() ||
                                                    library_.writing({route.card.source, route.card.instance}, route.card.id));
        const bool draggable = shown.size() > 1 && !picked.choosing && ((ordering && !online_order_busy) || (local_pl && trim(filter_).empty() && sort_key_ == SortKey::none));
        if (!draggable) {
            drag_from_ = drag_to_ = -1;
            dragging_ = false;
        }

        auto toggle_selecting = [&] {
            if (picked.choosing) {
                browser_.reset_selection();
                picked.list = &tracks;
            } else if (const int row = shown.row(picked.selected); row >= 0) {
                browser_.choose(shown, row, true);
            } else {
                picked.choosing = true;
            }
        };

        // One stationary 38px header strip: calm column labels at rest, an inline-expanding filter capsule when
        // searching within the list, and an in-place contextual action bar while multi-selecting (zero vertical jump).
        Rect head = ui::cut_top(r, 38);
        const ui::Id scroll_target_id = host ? host->scroll_id : id;
        const float top_reset_off = host ? std::min(host->offset, std::max(0.f, host->list_top_rel - host->sticky_top)) : 0.f;
        const float album_k = std::clamp(ui.spring(ui::sub_id(id, 0xa1), head.w > 620.f ? 1.f : 0.f, 220.f), 0.f, 1.f);
        const float album_a = smooth01((album_k - 0.15f) / 0.85f);
        const auto caption = t.style(type::caption, t.faint());
        const bool choosing = !ordering && picked.choosing;
        const float choose_k = ui.anim(ui::sub_id(id, 0xba), choosing ? 1.f : 0.f, pace::steady);
        const bool pin_head = host && (choose_k > 0.01f || filter_open_ || !filter_.empty()) && head.y < host->viewport.y + host->sticky_top;
        if (pin_head) {
            head.y = host->viewport.y + host->sticky_top;
        }
        const TrackColumns c = track_columns(head, album_k);
        const size_t head_mark = p.mark();
        if (pin_head) {
            p.rect({host->viewport.x, head.y, host->viewport.w, head.h + 2.f}, t.surface);
        }
        const float head_a = std::clamp(1.f - choose_k * 2.f, 0.f, 1.f);
        const float tray_a = std::clamp(choose_k * 2.f - 1.f, 0.f, 1.f);

        if (head_a > 0.01f) {
            Fade fade(p, head_a);
            ui::Enabled live_head(ui, !choosing, 1.f);
            ui.label(c.index, "#", caption, Align::center);

            float tools_left = c.duration.x - 4;
            if (!ordering && !tracks.empty()) {
                const Rect sel_r = ui::center(c.like, 28, 28);
                if (ui.icon_button(ui.id("select-songs"), sel_r, "square-check", 16, false, lyren::tr("Select songs"))) {
                    toggle_selecting();
                }
                const float filter_right = sel_r.x - 4;
                const ui::Id filter_id = ui.id("track-filter");
                if (!choosing && std::exchange(filter_focus_, false)) {
                    ui.focus = filter_id;
                    filter_had_focus_ = true;
                }
                if (!choosing && ui.focus == filter_id && !ui.modal_open() && !ui.menu_open()) {
                    auto &keys = ui.input().keys;
                    if (const auto esc = std::ranges::find_if(keys,
                                                              [](const wl::KeyEvent &k) {
                                                                  return k.keysym == XKB_KEY_Escape;
                                                              });
                        esc != keys.end()) {
                        keys.erase(esc);
                        clear_filter();
                        ui.focus = 0;
                        ui.scroll_to(scroll_target_id, top_reset_off);
                        ui.redraw();
                    }
                }
                const bool want_filter = filter_open_ || !filter_.empty();
                const float open_w = std::clamp(head.w * 0.30f, 132.f, 224.f);
                // Keep the title and sort arrow readable as the side panel opens.
                const float room = std::max(100.f, filter_right - c.title.x - 56.f);
                const float fw = std::min(room, ui.spring(ui::sub_id(id, 0xf1), want_filter ? open_w : 28.f, 240));
                tools_left = filter_right - fw;
                const float box_a = smooth01((fw - 28.f) / 24.f);
                if (box_a < 0.99f) {
                    Fade btn_fade(p, 1.f - box_a);
                    ui::Enabled btn_live(ui, !choosing && !want_filter && box_a < 0.5f, 1.f);
                    if (ui.icon_button(ui.id("open-filter"), {filter_right - 28, head.y + (head.h - 28) / 2, 28, 28}, "search", 16, false, lyren::tr("Filter songs"))) {
                        filter_open_ = filter_focus_ = true;
                    }
                }
                if (want_filter || box_a > 0.01f) {
                    Fade box_fade(p, box_a);
                    ui::Enabled live(ui, !choosing && want_filter, 1);
                    const bool submitted = ui.text_box(filter_id, {filter_right - fw, head.y + (head.h - 28) / 2, fw, 28}, filter_,
                                                       want_filter ? lyren::tr("Filter songs") : std::string_view{}, "search");
                    if (trim(filter_) != cached_filter_) {
                        picked.selected = picked.anchor = -1;
                        ui.scroll_to(scroll_target_id, top_reset_off);
                    } else if (ui.focus == filter_id && !shown.empty()) {
                        auto &keys = ui.input().keys;
                        auto down = std::ranges::find_if(keys, [](const wl::KeyEvent &key) {
                            return !key.mods && (key.keysym == XKB_KEY_Down || key.keysym == XKB_KEY_KP_Down);
                        });
                        if (submitted || down != keys.end()) {
                            if (down != keys.end()) {
                                keys.erase(down);
                            }
                            ui.focus = 0;
                            picked.selected = shown.source_index(0);
                            ui.scroll_to(scroll_target_id, top_reset_off);
                            ui.redraw();
                        }
                    }
                    if (ui.focus == filter_id) {
                        filter_had_focus_ = true;
                    } else if (filter_had_focus_) {
                        filter_had_focus_ = false;
                        if (trim(filter_).empty()) {
                            filter_open_ = false;
                        }
                    }
                    if (!trim(filter_).empty()) {
                        const auto count_text = small_format<24>("{} / {}", shown.size(), tracks.size());
                        const auto cst = t.style(type::micro, t.text_dim, text::tabular_nums);
                        const float cw = std::ceil(p.measure(count_text, cst)) + 4;
                        if (tools_left - cw - 8 > c.title.x + 56) {
                            ui.label({tools_left - cw - 8, head.y, cw, head.h}, count_text, cst, Align::right);
                            tools_left -= cw + 10;
                        }
                    }
                }
            }

            auto sort_header = [&](std::string_view wid, Rect cell, std::string_view label, SortKey key, Align align) {
                if (cell.w <= 0) {
                    return;
                }
                if (ordering || tracks.empty()) {
                    return ui.label(cell, label, caption, align);
                }
                const bool active = sort_key_ == key;
                const ui::Id hid = ui.id(wid);
                const float act = ui.anim(ui::sub_id(hid, 1), active ? 1.f : 0.f, pace::quick);
                const auto st = t.style(type::caption, active ? t.text : t.faint(), active ? text::medium : 0);
                const float lw = std::ceil(p.measure(label, st));
                constexpr float icon_sz = 12.f, icon_gap = 3.f;
                const float icon_w = active ? icon_sz + icon_gap : 0.f;
                const float hit_w = std::min(cell.w, lw + icon_w + 10);
                const Rect hit = align == Align::right ? Rect{cell.right() - hit_w, cell.y, hit_w, cell.h} : Rect{cell.x, cell.y, hit_w, cell.h};
                const auto it = ui.interact(hid, hit);
                if (it.hovered) {
                    ui.cursor = wl::Cursor::pointer;
                }
                const float hot = ui.anim(hid, it.hovered ? 1.f : 0.f, pace::quick);
                const ui::Color ink = t.faint().mix(t.text, std::max(act, hot * 0.85f));
                const ui::TextStyle draw_st = t.style(type::caption, ink, active ? text::medium : 0);
                const float icon_y = std::round(hit.y + (hit.h - icon_sz) / 2 + 0.5f);
                if (align == Align::right) {
                    ui.label({hit.right() - lw, hit.y, lw + 1, hit.h}, label, draw_st, Align::right);
                    if (act > 0.01f && hit.right() - lw - icon_gap - icon_sz >= cell.x) {
                        p.icon(sort_desc_ ? "chevron-down" : "chevron-up", {hit.right() - lw - icon_gap - icon_sz, icon_y, icon_sz, icon_sz}, t.accent.with_alpha(act));
                    }
                } else {
                    ui.label({hit.x, hit.y, std::min(lw + 1, hit.w), hit.h}, label, draw_st);
                    if (act > 0.01f && hit.x + lw + icon_gap + icon_sz <= cell.right()) {
                        p.icon(sort_desc_ ? "chevron-down" : "chevron-up", {hit.x + lw + icon_gap, icon_y, icon_sz, icon_sz}, t.accent.with_alpha(act));
                    }
                }
                if (it.clicked) {
                    picked.selected = picked.anchor = -1;
                    sort_since_ = ui.now;
                    if (sort_key_ != key) {
                        sort_key_ = key;
                        sort_desc_ = false;
                    } else if (!sort_desc_) {
                        sort_desc_ = true;
                    } else {
                        sort_key_ = SortKey::none;
                        sort_desc_ = false;
                    }
                    ui.scroll_to(scroll_target_id, top_reset_off);
                }
            };

            const Rect title_cell{c.title.x, c.title.y, std::max(0.f, std::min(c.title.right(), tools_left - 8) - c.title.x), c.title.h};
            sort_header("sort-title", title_cell, lyren::tr("Title"), SortKey::title, Align::left);
            if (c.album.w > 0 && album_a > 0.01f && tools_left - c.album.x > 44) {
                Fade af(p, album_a);
                ui::Enabled ae(ui, album_a >= 0.5f, 1.f);
                const Rect album_cell{c.album.x, c.album.y, std::min(c.album.w, tools_left - c.album.x - 8), c.album.h};
                sort_header("sort-album", album_cell, lyren::tr("Album"), SortKey::album, Align::left);
            }
            if (ordering) {
                ui.label(c.duration, lyren::tr("Order"), caption, Align::right);
            } else {
                sort_header("sort-duration", c.duration, lyren::tr("Time"), SortKey::duration, Align::right);
            }
            p.rect({head.x + 12, head.bottom() - 1, head.w - 24, 1}, t.line());
        }
        if (choose_k > 0.01f) {
            const Rect tray = head.inset(4, 1);
            {
                Fade bg_fade(p, choose_k);
                p.rect(tray, t.fill(0.9f), t.radius);
            }
            if (tray_a > 0.01f) {
                Fade fade(p, tray_a);
                ui::Enabled live_tray(ui, choosing, 1.f);

                if (chosen_all_rev_ != picked.revision) {
                    chosen_all_rev_ = picked.revision;
                    chosen_all_ = !shown.empty() && picked.contains(shown[shown.size() - 1]) && std::ranges::all_of(shown.rows(), [&](const Track &track) {
                        return picked.contains(track);
                    });
                }
                const bool all = chosen_all_;
                if (ui.icon_button(ui.id("select-all"), ui::center(c.index, 30, 30),
                                   all                     ? "square-check"
                                   : picked.chosen.empty() ? "square"
                                                           : "square-minus",
                                   18, !picked.chosen.empty())) {
                    if (all) {
                        picked.chosen.clear();
                        ++picked.revision;
                    } else {
                        browser_.choose_all(shown);
                    }
                }

                float right = tray.right() - 6;
                const auto done_text = lyren::tr("Done selecting");
                if (tray.w >= 460) {
                    const float done_w = ui.button_width(done_text);
                    if (ui.button(ui.id("done-selecting"), {right - done_w, tray.y + (tray.h - control::small) / 2, done_w, control::small}, done_text, ui::ButtonKind::ghost)) {
                        toggle_selecting();
                    }
                    right -= done_w + 5;
                } else {
                    if (ui.icon_button(ui.id("done-selecting"), {right - 28, tray.y + (tray.h - 28) / 2, 28, 28}, "x", 15, false, done_text)) {
                        toggle_selecting();
                    }
                    right -= 32;
                }
                p.rect({right - 1, tray.y + 9, 1, tray.h - 18}, t.line(0.85f));
                right -= 7;

                const bool cloud_removable = route.page == Page::cloud && route.list && &tracks == &route.list->tracks && bool(provider(route.card).features.cloud.remove);
                const bool show_remove = local_pl || cloud_removable || (editable && route.card.owned && !tracks.empty() && provider(tracks.front()).capabilities.playlist_edit);
                const bool busy = !local_pl && !cloud_removable && show_remove && library_.writing({route.card.source, route.card.instance}, route.card.id);
                const std::string_view remove_key = busy ? "Saving..." : cloud_removable ? "Delete from cloud" : "Remove";
                const std::string_view remove_icon = cloud_removable ? "trash" : "list-minus";
                const bool has_chosen = !picked.chosen.empty();
                const auto sel_label = small_trf<48>("{} selected", picked.chosen.size());
                const auto sel_st = t.style(type::label, has_chosen ? t.text : t.text_dim, (has_chosen ? text::medium : 0) | text::tabular_nums);
                const float count_w = std::ceil(p.measure(sel_label, sel_st));
                const int btn_count = 3 + (can_add_playlist ? 1 : 0) + (show_remove ? 1 : 0);
                float label_budget = right - c.title.x - count_w - 6.f - static_cast<float>(btn_count) * (control::small + 6.f);
                auto fit_label = [&](std::string_view key, bool present) {
                    if (!present) {
                        return false;
                    }
                    const float extra = ui.button_width(lyren::tr(key), true) - control::small;
                    if (extra <= label_budget) {
                        label_budget -= extra;
                        return true;
                    }
                    return false;
                };
                const bool lbl_play = fit_label("Play selected", true);
                const bool lbl_remove = fit_label(remove_key, show_remove);
                const bool lbl_add = fit_label("Add to playlist", can_add_playlist);
                const bool lbl_next = fit_label("Play next", true);
                const bool lbl_enqueue = fit_label("Add to queue", true);

                auto bar_button = [&](std::string_view bid, std::string_view label_key, std::string_view icon, bool enabled, bool show_label,
                                      ui::ButtonKind kind = ui::ButtonKind::secondary) {
                    const auto text = lyren::tr(label_key);
                    const float w = show_label ? ui.button_width(text, true) : control::small;
                    ui::Enabled possible(ui, enabled);
                    const bool clicked = ui.button(ui.id(bid), {right - w, tray.y + (tray.h - control::small) / 2, w, control::small}, show_label ? text : std::string_view{}, kind,
                                                   icon, show_label ? std::string_view{} : text);
                    right -= w + 6;
                    return clicked;
                };
                if (show_remove && bar_button("remove-selected", remove_key, remove_icon, has_chosen && !busy, lbl_remove)) {
                    if (local_pl) {
                        const auto targets = picked.of(shown);
                        remove_from_local_playlist(ui, route.card.id, targets, false);
                    } else if (cloud_removable) {
                        browser_.remove_cloud_tracks(route.list, picked.of(shown), picked.revision);
                    } else {
                        spawn(library_.edit_playlist(route.card, picked.of(shown), false, picked.revision));
                    }
                }
                if (can_add_playlist && bar_button("add-selected", "Add to playlist", "folder-plus", has_chosen, lbl_add)) {
                    shell_.dialogs.pick_playlist(ui, picked.of(shown), picked.revision);
                }
                if (bar_button("enqueue-selected", "Add to queue", "list-plus", has_chosen, lbl_enqueue)) {
                    playback_.enqueue(picked.of(shown));
                    ui.toast(std::string(lyren::tr("Added to queue")), "list-plus");
                }
                if (bar_button("play-next-selected", "Play next", "list-start", has_chosen, lbl_next)) {
                    playback_.play_next(picked.of(shown));
                    ui.toast(std::string(lyren::tr("Added to play next")), "list-start");
                }
                if (bar_button("play-selected", "Play selected", "play", has_chosen, lbl_play, ui::ButtonKind::tonal)) {
                    playback_.play(picked.of(shown), 0);
                }
                const Rect count{c.title.x, tray.y, std::max(0.f, right - c.title.x), tray.h};
                if (count_w <= count.w) {
                    ui.label(count, sel_label, sel_st);
                } else {
                    ui.label(count, short_number_text(static_cast<int64_t>(picked.chosen.size())), sel_st);
                    ui.overflow_tip(ui.id("selected-count"), count, sel_label, sel_st);
                }
            }
        }
        const size_t head_end = p.mark();
        ui::cut_top(r, 4);

        active_tracks_.emplace(shown);
        active_source_size_ = tracks.size();
        active_scroll_id_ = scroll_target_id;
        active_view_h_ = host ? host->viewport.h : r.h;
        active_rows_top_rel_ = host ? (host->list_top_rel + 42.f) : 0.f;
        active_sticky_top_ = host ? host->sticky_top + (pin_head ? 40.f : 0.f) : 0.f;

        if (shown.empty() && !tracks.empty()) {
            const Rect empty_r = host ? Rect{r.x, std::max(r.y, head.bottom() + 8.f), r.w, 180.f} : r;
            empty(ui, empty_r, "search", lyren::tr("No matching songs"));
            if (pin_head) {
                p.raise(head_mark, head_end);
            }
            return false;
        }

        float off = host ? host->offset : ui.begin_scroll(id, r, static_cast<float>(shown.size()) * track_row_h + 8);
        float rows_origin_y = host ? r.y : (r.y - off);
        const float vis_top = host ? (pin_head ? head.bottom() + 2.f : host->viewport.y + host->sticky_top) : r.y;
        const float vis_bottom = host ? host->viewport.bottom() : r.bottom();
        // One row past the bottom keeps its place, so it slides in with the rest when a row above it goes.
        const int count = static_cast<int>(shown.size());
        const double prev_drag_frame = std::exchange(drag_last_frame_, ui.now);
        const float drag_dt = prev_drag_frame > 0 ? std::clamp(static_cast<float>(ui.now - prev_drag_frame), 0.f, 0.05f) : 0.f;
        std::optional<std::pair<int, int>> move_track_op;
        float drag_content_y = 0;
        const auto pointer = drag_from_ >= 0 && drag_from_ < count ? ui.drag_y() : std::nullopt;
        if (pointer && (dragging_ || std::abs(*pointer - drag_start_y_) >= 5.f)) {
            dragging_ = true;
            const float next_off = ui.drag_scroll(scroll_target_id, *pointer, vis_top, vis_bottom, drag_dt);
            rows_origin_y -= next_off - off;
            off = next_off;
            const float min_y = std::max(0.f, vis_top - rows_origin_y);
            const float max_y = std::max(min_y, std::min(vis_bottom - rows_origin_y - track_row_h, static_cast<float>(count - 1) * track_row_h));
            drag_content_y = std::clamp(*pointer - rows_origin_y - drag_grab_y_, min_y, max_y);
            drag_to_ = std::clamp(static_cast<int>(std::round(drag_content_y / track_row_h)), 0, count - 1);
            if (!ui.input().left_down) {
                drag_settle_until_ = ui.now + 0.5 * t.motion;
                if (drag_from_ != drag_to_) {
                    move_track_op = {drag_from_, drag_to_};
                }
            }
        }
        if (!pointer || !ui.input().left_down) {
            drag_from_ = drag_to_ = -1;
            dragging_ = false;
        }

        const float rel_top = std::max(0.f, (host ? host->viewport.y : r.y) - rows_origin_y);
        const float rel_bot = std::max(0.f, vis_bottom - rows_origin_y);
        const int first = static_cast<int>(rel_top / track_row_h), last = static_cast<int>(rel_bot / track_row_h) + 2;
        for (int i = std::max(0, first - 8); i < std::min(last + 16, count); ++i) {
            if (i < first || i > last) {
                images_.prefetch(shown[static_cast<size_t>(i)].cover, static_cast<uint32_t>(Images::tier(40 * p.scale())));
            }
        }
        // Keep visual order continuous across both active dragging and the release frame before move_track_op commits.
        const int order_from = dragging_ ? drag_from_ : (move_track_op ? move_track_op->first : -1);
        const int order_to = dragging_ ? drag_to_ : (move_track_op ? move_track_op->second : -1);
        // Rows glide to a new place when the list changes under them; a list that arrives anew or re-sorts starts in place.
        const double row_since = std::max(since, sort_since_);
        std::optional<Track> toggled_like;
        std::move_only_function<void()> deferred_nav;
        std::inplace_vector<ui::Id, 64> seen_rows;
        auto unique_row_key = [&](const Track &track) {
            const ui::Id base = item_id(ui, track);
            uint64_t occ = 0;
            for (ui::Id s : seen_rows) {
                if (s == base) {
                    ++occ;
                }
            }
            if (seen_rows.size() < seen_rows.capacity()) {
                seen_rows.push_back(base);
            }
            return occ == 0 ? base : ui::sub_id(base, occ);
        };
        if (pin_head) {
            ui.push_clip({host->viewport.x, vis_top, host->viewport.w, std::max(0.f, vis_bottom - vis_top)});
        }
        ui.push_id(ui::sub_id(id, std::bit_cast<uint64_t>(row_since)));
        const bool animate_rows = dragging_ || ui.now < drag_settle_until_;
        for (int slot = first; slot <= last && slot < count; ++slot) {
            const int i = ui::ReorderMath::source_index(slot, order_from, order_to);
            if (dragging_ && i == drag_from_) {
                continue;
            }
            const float in = ui.cascade(row_since, slot - first);
            Fade fade(p, in);
            const ui::Id item_base = unique_row_key(shown[static_cast<size_t>(i)]);
            const float target_y = static_cast<float>(slot) * track_row_h;
            float y = target_y;
            float x_off = 0.f;
            if (animate_rows) {
                const float dist = dragging_ ? (target_y - drag_content_y) / track_row_h : 0.f;
                const float y_resp = dragging_ ? ui::ReorderMath::neighbor_response_s(dist) * 1000.f : pace::glide;
                y = ui.spring(ui::sub_id(item_base, 0x70), target_y, y_resp);
                const float x_wave = dragging_ ? 5.f * ui::ReorderMath::neighbor_bell(dist) : 0.f;
                x_off = ui.spring_zero(ui::sub_id(item_base, 0x71), x_wave, 180.f);
            }
            row(ui, {r.x + x_off, rows_origin_y + y + (1 - in) * 12, r.w - x_off, track_row_h}, item_base, shown, i, slot, toggled_like, deferred_nav, draggable, album_k);
        }
        if (dragging_ && drag_from_ >= 0 && drag_from_ < count) {
            // Keep the dragged track's spring anchored to its live position so release settles cleanly into the slot.
            const ui::Id drag_item = unique_row_key(shown[static_cast<size_t>(drag_from_)]);
            ui.spring(ui::sub_id(drag_item, 0x70), drag_content_y, 0.f);
            ui.spring_zero(ui::sub_id(drag_item, 0x71), 0.f, 0.f);
            const Rect ghost_r{r.x, rows_origin_y + drag_content_y, r.w, track_row_h};
            p.shadow({ghost_r.x + 4, ghost_r.y + 6, ghost_r.w - 8, ghost_r.h - 4}, t.radius_s(), 16, t.shadow.with_alpha(0.32f));
            p.rect(ghost_r.inset(4, 2), t.elevated.with_alpha(0.96f), t.radius_s(), t.line(0.6f), 1);
            ui::Enabled inert(ui, false, 1);
            row(ui, ghost_r, drag_item, shown, drag_from_, drag_to_, toggled_like, deferred_nav, draggable, album_k);
        }
        ui.pop_id();
        if (pin_head) {
            ui.pop_clip();
        }
        playing_selection_ =
            !picked.choosing && picked.selected >= 0 && picked.selected < std::ssize(tracks) && playback_.is_active(tracks[picked.selected]) ? picked.selected : -1;
        if (move_track_op) {
            if (ordering) {
                browser_.move_track(route.list, route.card, move_track_op->first, move_track_op->second);
            } else if (local_pl) {
                local_playlists_.move_track(route.card.id, move_track_op->first, move_track_op->second);
            }
        }
        if (!host) {
            ui.end_scroll();
        } else if (pin_head) {
            p.raise(head_mark, head_end);
        }
        if (toggled_like) {
            library_.toggle_like(std::move(*toggled_like));
            active_tracks_.reset();
        }
        if (deferred_nav) {
            deferred_nav();
        }
        return trim(filter_).empty() && sort_key_ == SortKey::none && last + 10 >= count;
    }

    void Tracks::row(ui::Ui &ui, Rect r, ui::Id row_key, TrackView tracks, int i, int display_i, std::optional<Track> &toggled_like, std::move_only_function<void()> &deferred_nav,
                     bool draggable, float album_k) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        auto &picked = browser_.selection();
        const auto &route = browser_.route();
        const int index = tracks.source_index(i);
        const Track &track = tracks.source[index];

        ui.push_id(row_key);
        const ui::Id row_id = ui.id("row"), play_id = ui.id("play"), like_id = ui.id("like"), more_id = ui.id("more"), artist_id = ui.id("artist"), album_id = ui.id("album");
        const bool pointed = ui.hovering(r) || ui.is_active(row_id) || ui.is_active(play_id) || ui.is_active(like_id) || ui.is_active(more_id) || ui.is_active(artist_id) ||
                             ui.is_active(album_id),
                   on = playback_.is_active(track);
        const bool chosen = picked.contains(track), selected = picked.choosing ? chosen : picked.selected == index;
        const float hot = ui.anim_zero(row_id, pointed ? 1 : 0, pace::quick), lit = ui.anim_zero(ui::sub_id(row_id, 0x5e), selected ? 1 : 0, pace::steady);
        const float on_k = ui.anim_zero(ui::sub_id(row_id, 0x5f), on ? 1.f : 0.f, pace::steady);
        const float choose_m = ui.anim_zero(ui::sub_id(row_id, 0x62), picked.choosing ? 1.f : 0.f, pace::steady);
        if (hot > 0 || lit > 0 || on_k > 0.01f) {
            const Rect bg = r.inset(4, 2);
            const ui::Color normal_bg = t.fill(hot + 0.9f * lit).mix(t.accent.with_alpha(0.065f + 0.045f * hot), on_k);
            const ui::Color choose_bg = t.accent.with_alpha(0.05f * hot + 0.09f * lit);
            const ui::Color bg_c = normal_bg.mix(choose_bg, choose_m);
            if (bg_c.a > 0.002f) {
                p.rect(bg, bg_c, t.radius_s());
            }
        }

        const TrackColumns c = track_columns(r, album_k);
        const auto number = t.style(type::label, t.faint(), text::tabular_nums);
        const bool ordering = route.page == Page::playlist && route.list && &tracks.source == &route.list->tracks && route.list->ordering;
        // Ctrl and Shift pick rows on every platform, as the checkboxes do.
        constexpr uint32_t pick_mods = wl::mod_ctrl | wl::mod_shift;
        const bool picking = !ordering && (picked.choosing || (ui.input().mods & pick_mods) || std::ranges::any_of(ui.input().actions, [&](const ui::PointerAction &action) {
                                               return action.press && action.button == BTN_LEFT && r.contains(action.x, action.y) && (action.mods & pick_mods);
                                           }));
        const float pick_k = ui.anim_zero(ui::sub_id(row_id, 0x60), picking ? 1.f : 0.f, pace::quick);
        const float chosen_k = ui.anim_zero(ui::sub_id(row_id, 0x61), chosen ? 1.f : 0.f, pace::quick);
        if (ordering) {
            p.icon("grip-vertical", ui::center(c.index, 16, 16), t.text_dim.mix(t.text, hot));
        } else {
            if (pick_k > 0.01f) {
                p.icon(chosen ? "square-check" : "square", ui::center(c.index, 18, 18), t.text_dim.mix(t.accent, chosen_k).with_alpha(pick_k));
            }
            if (const float norm_a = 1.f - pick_k; norm_a > 0.01f) {
                if (const float play_a = norm_a * hot; play_a > 0.01f) {
                    Fade fade(p, play_a);
                    ui::Enabled live(ui, !picking && pointed, 1.f);
                    if (draggable) {
                        p.icon("grip-vertical", {r.x + 2, r.y + (r.h - 14) / 2, 12, 14}, t.faint());
                    }
                    if (ui.icon_button(play_id, ui::center(c.index, 30, 30), on && playback_.playing() ? "pause-fill" : "play-fill", 14)) {
                        if (playback_.is_current(track)) {
                            playback_.toggle();
                        } else {
                            playback_.play(tracks.copy(), i);
                        }
                    }
                }
                if (const float rest_a = norm_a * (1.f - hot); rest_a > 0.01f) {
                    if (on_k > 0.01f) {
                        Fade fade(p, rest_a * on_k);
                        live_equalizer(ui, ui.id("playing"), ui::center(c.index, 14, 14), t.accent);
                    }
                    if (on_k < 0.99f) {
                        Fade fade(p, rest_a * (1.f - on_k));
                        ui.label(c.index, int_text(display_i + 1), number, Align::center);
                    }
                }
            }
        }
        const bool show_more = !ordering && !picking && r.w >= 540.f;
        const float more_a = show_more ? hot : 0.f;
        const float more_limit = show_more ? c.like.x - 36.f : c.like.x;
        const Rect art{c.title.x, r.y + (r.h - 40) / 2, 40, 40};
        cover(ui, art, track.cover, t.radius_s());
        const float tx = art.right() + 14;
        const float tw = std::max(0.f, std::min(c.title.right() - 8.f, more_limit) - tx);
        const bool unplayable = track.entitlement == Entitlement::unplayable;
        const float row_dim = (unplayable && !on) ? 0.52f : 1.f;
        const auto title = t.style(type::body, t.text.mix(t.accent, on_k).with_alpha(row_dim), on ? text::medium : 0);
        const auto sub_style = t.style(type::caption, t.text_dim.with_alpha(row_dim));
        const auto alias_style = t.style(type::body, t.faint().with_alpha(row_dim));
        constexpr std::string_view open_p = " (", close_p = ")";
        const auto [b1, b2] = two_line_baselines(p, r, title.size, sub_style.size, 4.f);
        const float mid_y = cap_center_y(b1, title.size);

        std::string_view badge_text;
        bool vip_active = false;
        switch (track.entitlement) {
            case Entitlement::free:
                break;
            case Entitlement::vip: {
                badge_text = "VIP";
                const auto &acct = library_.shelf(track.source, track.instance).account;
                vip_active = acct && acct->vip;
                break;
            }
            case Entitlement::paid_album:
                badge_text = lyren::tr("Paid");
                break;
            case Entitlement::unplayable:
                badge_text = lyren::tr("Unavailable");
                break;
        }
        const auto badge_style = t.style(type::micro,
                                         vip_active   ? t.accent
                                         : unplayable ? t.faint()
                                                      : t.text_dim,
                                         track.entitlement == Entitlement::vip ? text::semibold : text::medium);
        const float badge_h = std::round(badge_style.size * 1.34f);
        const float badge_w = !badge_text.empty() ? std::ceil(p.measure(badge_text, badge_style)) + 1 : 0.f;
        const float badge_reserve = !badge_text.empty() && tw > badge_w + 36 ? badge_w + 7 : 0.f;
        const float lim = std::max(0.f, tw - badge_reserve);
        const float w = p.text(tx, b1, track.title, title, lim);
        float after_x = tx + w;
        if (!track.alias.empty() && after_x + 24 < tx + lim) {
            const float close_w = p.measure(close_p, alias_style);
            const float rem = tx + lim - after_x - p.measure(open_p, alias_style) - close_w;
            if (rem >= alias_style.size) {
                after_x += p.text(after_x, b1, open_p, alias_style);
                after_x += p.text(after_x, b1, track.alias, alias_style, rem);
                after_x += p.text(after_x, b1, close_p, alias_style);
            }
        }
        if (!badge_text.empty() && after_x + 7 + badge_w <= tx + tw + 0.5f) {
            const Rect badge{after_x + 7, std::round(mid_y - badge_h / 2), badge_w, badge_h};
            ui.label(badge, badge_text, badge_style, Align::center);
        }

        float sub_x = tx;
        if (pins_.is_pinned(track)) {
            p.icon("pin", {sub_x, std::round(cap_center_y(b2, sub_style.size) - 5.5f), 11, 11}, pins_.is_cached(track) ? t.accent.with_alpha(0.85f) : t.faint());
            sub_x += 15;
        }
        const float artist_lim = std::max(0.f, tx + tw - sub_x);
        if (pointed && !dragging_) {
            if (ui.input().y < r.y + r.h / 2) {
                ui.overflow_tip(row_id, {tx, r.y, lim, r.h}, track.title, title);
            } else {
                ui.overflow_tip(artist_id, {sub_x, r.y, artist_lim, r.h}, track.artist, sub_style);
            }
        }
        const bool row_input = pointed || hot > 0.01f || !ui.input().actions.empty();
        bool artist_clickable = false;
        if (row_input && !picking && !ordering && !dragging_ && artist_lim > 4.f) {
            for_each_track_artist(track, [&](std::string_view id, std::string_view) {
                if (!id.empty()) {
                    artist_clickable = true;
                }
            });
        }
        if (artist_clickable) {
            const auto &shaped_artist = p.shape(track.artist, sub_style);
            const float artist_w = std::min(shaped_artist.width * sub_style.size, artist_lim);
            const Rect ar{sub_x, std::round(b2 - p.ascent(sub_style.size) - 1.f), artist_w, std::round(sub_style.size + 4.f)};
            const auto ait = ui.interact(artist_id, ar);
            if (ait.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const float ahot = ui.anim_zero(artist_id, ait.hovered ? 1.f : 0.f, pace::quick);
            auto ast = sub_style;
            ast.color = ast.color.mix(t.text.with_alpha(row_dim), ahot * 0.85f);
            const float drawn_w = p.text_shaped(sub_x, b2, track.artist, shaped_artist, ast, artist_lim);
            if (ahot > 0.01f && drawn_w > 0.f) {
                p.rect({ar.x, std::round(b2 + 2.f), drawn_w, 1.f}, ast.color.with_alpha(0.6f * ahot));
            }
            if (ait.clicked) {
                std::vector<ArtistRef> refs;
                for_each_track_artist(track, [&](std::string_view id, std::string_view name) {
                    if (!id.empty()) {
                        refs.push_back({std::string(id), std::string(name)});
                    }
                });
                if (!refs.empty()) {
                    deferred_nav = [this, &ui, px = ait.px, py = ait.py, src = track.source, inst = track.instance, refs = std::move(refs)] {
                        open_artist_menu(ui, px, py, src, inst, refs);
                    };
                }
            } else if (ait.right_clicked) {
                picked.selected = index;
                menu(ui, ait.px, ait.py, tracks, i);
            }
        } else {
            p.text(sub_x, b2, track.artist, sub_style, artist_lim);
        }
        if (c.album.w > 0) {
            if (const float album_a = smooth01((album_k - 0.15f) / 0.85f); album_a > 0.01f) {
                Fade af(p, album_a);
                const Rect alb_cell{c.album.x, c.album.y, std::max(0.f, std::min(c.album.right(), more_limit) - c.album.x), c.album.h};
                const auto alb_st = t.style(type::label, t.text_dim.with_alpha(row_dim));
                if (pointed && !dragging_) {
                    ui.overflow_tip(album_id, alb_cell, track.album, alb_st);
                }
                if (row_input && !picking && !ordering && !dragging_ && album_a >= 0.5f && !track.album.empty() && !track.album_id.empty() && alb_cell.w > 8.f) {
                    const auto &shaped_album = p.shape(track.album, alb_st);
                    const float alb_w = std::min(shaped_album.width * alb_st.size, alb_cell.w);
                    const float asc = p.ascent(alb_st.size), desc = p.descent(alb_st.size);
                    const float base_y = alb_cell.y + (alb_cell.h - asc - desc) * 0.5f + asc;
                    const Rect alr{alb_cell.x, std::round(base_y - asc - 2.f), alb_w, std::round(alb_st.size + 6.f)};
                    const auto bit = ui.interact(album_id, alr);
                    if (bit.hovered) {
                        ui.cursor = wl::Cursor::pointer;
                    }
                    const float bhot = ui.anim_zero(album_id, bit.hovered ? 1.f : 0.f, pace::quick);
                    auto bst = alb_st;
                    bst.color = bst.color.mix(t.text.with_alpha(row_dim), bhot * 0.85f);
                    const float drawn_w = p.text_in_shaped(alb_cell, track.album, shaped_album, bst);
                    if (bhot > 0.01f && drawn_w > 0.f) {
                        p.rect({alr.x, std::round(base_y + 2.f), drawn_w, 1.f}, bst.color.with_alpha(0.6f * bhot));
                    }
                    if (bit.clicked) {
                        Card card{.kind = CardKind::album,
                                  .source = track.source,
                                  .instance = track.instance,
                                  .id = track.album_id,
                                  .title = track.album,
                                  .subtitle = track.artist,
                                  .cover = track.cover};
                        deferred_nav = [this, card = std::move(card)] {
                            browser_.open(Page::album, card);
                        };
                    } else if (bit.right_clicked) {
                        picked.selected = index;
                        menu(ui, bit.px, bit.py, tracks, i);
                    }
                } else {
                    ui.label(alb_cell, track.album, alb_st);
                }
            }
        }
        if (ordering) {
            const auto &list = *route.list;
            const bool busy = list.saving_order || list.loading || !list.error.empty() || library_.writing({route.card.source, route.card.instance}, route.card.id);
            auto move = [&](std::string_view name, Rect cell, std::string_view icon, int to) {
                ui::Enabled possible(ui, !busy && to >= 0 && to < static_cast<int>(tracks.size()), 0.3f);
                if (!ui.icon_button(ui.id(name), ui::center(cell, 32, 32), icon, 18)) {
                    return false;
                }
                browser_.move_track(route.list, route.card, i, to);
                return true;
            };
            if (move("move-up", c.like, "chevron-up", i - 1) || move("move-down", c.duration, "chevron-down", i + 1)) {
                ui.pop_id();
                return;
            }
        } else {
            if (more_a > 0.01f) {
                Fade fade(p, more_a);
                ui::Enabled live(ui, show_more && pointed, 1.f);
                const Rect more_r{c.like.x - 32.f, r.y + (r.h - 30.f) * 0.5f, 30.f, 30.f};
                if (ui.icon_button(more_id, more_r, "ellipsis", 15, false, lyren::tr("More"))) {
                    picked.selected = index;
                    menu(ui, more_r.x, more_r.bottom() + 4.f, tracks, i);
                }
            }
            const bool liked = library_.liked(track);
            const float heart_a = liked ? 1.f : hot;
            if (heart_a > 0.01f) {
                Fade fade(p, heart_a);
                ui::Enabled live(ui, liked || pointed, 1.f);
                heart(ui, like_id, ui::center(c.like, 32, 32), track, 16, &toggled_like);
            }
            ui.label(c.duration, mmss(track.duration), number, Align::right);
        }

        // Disabled ordering buttons still own their cells; a repeated click must not reach the row's play action.
        Rect hit = r;
        if (ordering) {
            hit.w = c.like.x - hit.x;
        }
        const auto it = ui.interact(row_id, hit);
        if (it.hovered && ordering && draggable && !dragging_) {
            ui.cursor = wl::Cursor::pointer;
        }
        if (it.pressed) {
            if (picking) {
                browser_.choose(tracks, i, it.mods & wl::mod_shift);
            } else {
                picked.selected = index;
                if (draggable && it.held && !it.double_clicked) {
                    drag_from_ = drag_to_ = i;
                    drag_start_y_ = it.py;
                    drag_grab_y_ = std::clamp(it.py - r.y, 0.f, track_row_h);
                    dragging_ = false;
                }
            }
        }
        if (it.double_clicked && !picking) {
            playback_.play(tracks.copy(), i);
        }
        if (it.right_clicked) {
            if (picked.choosing && !chosen) {
                picked.chosen = {key(track)};
                ++picked.revision;
                picked.anchor = index;
            }
            picked.selected = index;
            menu(ui, it.px, it.py, tracks, i);
        }
        ui.pop_id();
    }

    void Tracks::menu(ui::Ui &ui, float x, float y, TrackView tracks, int i, bool in_queue) {
        const auto &track = tracks[static_cast<size_t>(i)];
        const bool on_page = has_list() && &active_tracks_->source == &tracks.source;
        const auto &picked = browser_.selection();
        const auto &route = browser_.route();
        const auto &caps = provider(track).capabilities;
        const bool removable_local = on_page && route.page == Page::local_playlist;
        const bool removable_online = on_page && route.page == Page::playlist && route.card.owned && caps.playlist_edit && route.list;
        const bool removable_cloud = on_page && route.page == Page::cloud && route.list && provider(route.card).features.cloud.remove;
        const bool removable = removable_local || removable_online || removable_cloud;
        std::vector<ui::MenuItem> items;
        items.reserve(18);
        auto add = [&](std::string_view icon, std::string_view label, std::move_only_function<void()> action, bool danger = false) {
            items.push_back({std::string(icon), std::string(lyren::tr(label)), std::move(action), danger});
        };
        if (on_page && picked.choosing && picked.chosen.size() > 1 && picked.contains(track)) {
            auto songs = std::make_shared<std::vector<Track>>(picked.of(tracks));
            add("play", "Play selected", [this, songs] {
                playback_.play(std::move(*songs), 0);
            });
            add("list-start", "Play next", [this, &ui, songs] {
                playback_.play_next(std::move(*songs));
                ui.toast(std::string(lyren::tr("Added to play next")), "list-start");
            });
            add("list-plus", "Add to queue", [this, &ui, songs] {
                playback_.enqueue(std::move(*songs));
                ui.toast(std::string(lyren::tr("Added to queue")), "list-plus");
            });
            if (std::ranges::any_of(*songs, [](const Track &tr) {
                    return tr.source != Source::local;
                })) {
                const bool all_pinned = std::ranges::all_of(*songs, [&](const Track &tr) {
                    return tr.source == Source::local || pins_.is_pinned(tr);
                });
                add(all_pinned ? "pin-off" : "pin", all_pinned ? "Remove offline cache" : "Cache offline", [this, songs, all_pinned] {
                    pins_.set_tracks(*songs, !all_pinned);
                });
            }
            items.push_back({});
            add("folder-plus", "Add to playlist", [this, &ui, songs, tag = picked.revision] {
                shell_.dialogs.pick_playlist(ui, *songs, tag);
            });
            if (removable_local) {
                add(
                    "list-minus", "Remove from playlist",
                    [this, &ui, id = route.card.id, songs] {
                        remove_from_local_playlist(ui, id, *songs, false);
                    },
                    true);
            } else if (removable_online) {
                add(
                    "list-minus", "Remove from playlist",
                    [this, playlist = route.card, songs, tag = picked.revision] {
                        spawn(library_.edit_playlist(playlist, *songs, false, tag));
                    },
                    true);
            } else if (removable_cloud) {
                add(
                    "trash", "Delete from cloud",
                    [this, list = route.list, songs, tag = picked.revision] {
                        browser_.remove_cloud_tracks(list, *songs, tag);
                    },
                    true);
            }
            return ui.open_menu(x, y, std::move(items));
        }
        // Menu actions share one stable song. Only starting playback needs a copy of the displayed list.
        const auto song = std::make_shared<const Track>(track);
        if (&tracks.source == &playback_.queue()) {
            add("play", "Play", [this, i, song] {
                const auto &queue = playback_.queue();
                if (static_cast<size_t>(i) < queue.size() && same(queue[i], *song)) {
                    playback_.jump(i);
                } else {
                    playback_.play_now(*song);
                }
            });
        } else if (on_page) {
            add("play", "Play", [this, serial = view_route_serial_, song, i] {
                if (has_list() && view_route_serial_ == serial && static_cast<size_t>(i) < active_tracks_->size() && same((*active_tracks_)[i], *song)) {
                    playback_.play(active_tracks_->copy(), i);
                } else {
                    playback_.play_now(*song);
                }
            });
        } else {
            add("play", "Play", [this, songs = tracks.copy(), i]() mutable {
                playback_.play(std::move(songs), i);
            });
        }
        if (in_queue) {
            const auto version = playback_.queue_version();
            if (i > 0) {
                add("arrow-up-to-line", "Move to top", [this, i, version] {
                    if (playback_.queue_version() == version) {
                        playback_.move(i, 0);
                    }
                });
            }
            if (i + 1 < static_cast<int>(tracks.size())) {
                add("arrow-down-to-line", "Move to bottom", [this, i, version] {
                    if (playback_.queue_version() == version) {
                        playback_.move(i, static_cast<int>(playback_.queue().size()) - 1);
                    }
                });
            }
        } else {
            add("list-start", "Play next", [this, &ui, song] {
                playback_.play_next(*song);
                ui.toast(std::string(lyren::tr("Added to play next")), "list-start");
            });
            add("list-plus", "Add to queue", [this, &ui, song] {
                playback_.enqueue(*song);
                ui.toast(std::string(lyren::tr("Added to queue")), "list-plus");
            });
        }
        items.push_back({});
        if (!track.album_id.empty()) {
            add("disc-album", "View album", [this, song] {
                browser_.open(Page::album, {.kind = CardKind::album,
                                            .source = song->source,
                                            .instance = song->instance,
                                            .id = song->album_id,
                                            .title = song->album,
                                            .subtitle = song->artist,
                                            .cover = song->cover});
            });
        }
        {
            std::vector<ArtistRef> list;
            for_each_track_artist(track, [&](std::string_view id, std::string_view name) {
                if (!id.empty()) {
                    list.emplace_back(std::string(id), std::string(name));
                }
            });
            if (list.size() == 1) {
                items.push_back({"mic-vocal", std::string(lyren::tr("View artist")), [this, source = track.source, inst = track.instance, artist = std::move(list[0])] {
                                     browser_.open(Page::artist, {.kind = CardKind::artist, .source = source, .instance = inst, .id = artist.id, .title = artist.name});
                                 }});
            } else if (list.size() > 1) {
                items.push_back({.icon = "mic-vocal", .label = std::string(lyren::tr("View artist")), .children = artist_menu_items(track.source, track.instance, list)});
            }
        }
        if (env_.providers.entries().size() > 1) {
            add("arrow-left-right", "Find on other platforms", [this, &ui, song] {
                shell_.dialogs.find_alternatives(ui, *song);
            });
        }
        add("info", "Song info", [this, &ui, song] {
            shell_.dialogs.song_info(ui, *song);
        });
        if (playback_.is_current(track)) {
            if (auto qitems = shell_.quality_menu_items(ui); !qitems.empty()) {
                const std::string_view cur_lvl = playback_.level();
                std::string label = cur_lvl.empty() ? std::string(lyren::tr("Audio quality")) : std::format("{} ({})", lyren::tr("Audio quality"), quality_name(cur_lvl));
                items.push_back({.icon = "headphones", .label = std::move(label), .children = std::move(qitems)});
            }
            items.push_back({.icon = "disc-3", .label = std::format("{} ({:g}x)", lyren::tr("Playback speed"), playback_.speed()), .children = shell_.speed_menu_items()});
            add("captions", "Switch lyrics", [this, &ui, song] {
                shell_.dialogs.lyric_candidates(ui, *song);
            });
        }
        if (caps.similar) {
            add("audio-lines", "Similar songs", [this, song] {
                browser_.open(Page::similar,
                              {.source = song->source, .instance = song->instance, .id = song->id, .title = song->title, .subtitle = song->artist, .cover = song->cover});
            });
        }
        if (caps.comments[0]) {
            add("message-square", "Comments", [this, song] {
                shell_.open_comments(song->source, Subject::song, song->id, song->title + " · " + song->artist, song->cover);
            });
        }
        if (caps.post_write) {
            add("square-pen", "Share in a post", [this, &ui, song] {
                shell_.feed.compose(ui, song->source, *song);
            });
        }
        items.push_back({});
        if (caps.likes) {
            const bool liked = library_.liked(track);
            add(liked ? "heart-off" : "heart", liked ? "Unlike" : "Like", [this, song] {
                library_.toggle_like(*song);
            });
        }
        add("folder-plus", "Add to playlist", [this, &ui, song] {
            shell_.dialogs.pick_playlist(ui, {*song});
        });
        if (track.source != Source::local) {
            const bool pinned = pins_.is_pinned(track);
            add(pinned ? "pin-off" : "pin", pinned ? "Remove offline cache" : "Cache offline", [this, song] {
                pins_.toggle_pin(*song);
            });
        }
        add("copy", "Copy title and artist", [&ui, song] {
            ui.copy = song->title + " - " + song->artist;
            ui.toast(std::string(lyren::tr("Copied to clipboard")), "copy");
        });
        if (auto link = share_url(track); !link.empty()) {
            add("link", "Copy link", [&ui, link = std::move(link)] {
                ui.copy = link;
                ui.toast(std::string(lyren::tr("Link copied")), "link");
            });
        }
        const bool daily_dislike = on_page && route.page == Page::daily && route.list && provider(track).features.daily.dislike;
        const bool can_exclude = !daily_dislike && provider(track).features.exclusions.set;
        if (daily_dislike || can_exclude || removable) {
            items.push_back({});
        }
        if (daily_dislike) {
            add("thumbs-down", "Not interested", [this, list = route.list, song] {
                browser_.dislike_daily(list, *song);
            });
        } else if (can_exclude) {
            add("thumbs-down", "Dislike this song", [this, song] {
                library_.set_dislike({.id = song->id, .name = song->title, .cover = song->cover, .source = song->source}, true);
            });
        }
        if (removable_local) {
            add(
                "list-minus", "Remove from playlist",
                [this, &ui, id = route.card.id, song] {
                    remove_from_local_playlist(ui, id, {song.get(), 1}, true);
                },
                true);
        } else if (removable_online) {
            add(
                "list-minus", "Remove from playlist",
                [this, playlist = route.card, song] {
                    spawn(library_.edit_playlist(playlist, {*song}, false));
                },
                true);
        } else if (removable_cloud) {
            add(
                "trash", "Delete from cloud",
                [this, list = route.list, song] {
                    browser_.remove_cloud_tracks(list, {*song});
                },
                true);
        }
        ui.open_menu(x, y, std::move(items));
    }

} // namespace lyren
