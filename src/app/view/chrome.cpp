#include "app/view/chrome.hpp"

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <inplace_vector>
#include <optional>
#include <ranges>

#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"
#include "ui/shortcuts.hpp"

namespace lyren {

    using ui::Rect;
    namespace type = ui::type;
    namespace pace = ui::pace;
    namespace control = ui::control;

    void Chrome::top_bar(ui::Ui &ui, Rect bar, float center_x) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        // The stage keeps only the window buttons in its title strip.
        const float covered = shell_.stage.raised(ui);
        if (covered >= 0.4f) {
            search_was_open_ = false;
            search_pop_closed_ = -1;
            search_pop_jumps_.clear();
            search_pop_items_.clear();
            return;
        }
        Fade under_stage(p, std::clamp(1.f - covered * 2.5f, 0.f, 1.f));
        ui::Enabled reachable(ui, covered <= 0.2f, 1);
        Rect r = bar;
        constexpr float ctl_h = 30;
        const Rect nav = ui::cut_left(r, 70);
        {
            const bool can = browser_.can_go_back() || shell_.stage.open();
            Fade fade(p, ui.anim(ui.id("back-en"), can ? 1.f : 0.42f, pace::quick));
            ui::Enabled possible(ui, can, 1.f);
            if (ui.icon_button(ui.id("back"), {nav.x, bar.y + (bar.h - ctl_h) / 2, ctl_h, ctl_h}, "chevron-left", 16, false, lyren::tr("Back"))) {
                shell_.back();
            }
        }
        {
            const bool can = browser_.can_go_forward() && !shell_.stage.open();
            Fade fade(p, ui.anim(ui.id("forward-en"), can ? 1.f : 0.42f, pace::quick));
            ui::Enabled possible(ui, can, 1.f);
            if (ui.icon_button(ui.id("forward"), {nav.x + 32, bar.y + (bar.h - ctl_h) / 2, ctl_h, ctl_h}, "chevron-right", 16, false, lyren::tr("Forward"))) {
                shell_.forward();
            }
        }

        // A fixed-width platform capsule keeps the search field still when the name changes.
        const auto name_style = t.style(type::label, t.text, text::medium);
        const auto &entries = env_.providers.entries();
        float platform_w = 0;
        bool any_accounts = false;
        for (const auto &entry : entries) {
            platform_w = std::max(platform_w, p.measure(lyren::tr(entry.short_name), name_style));
            any_accounts |= entry.provider->capabilities.accounts;
        }
        platform_w = std::min(136.f, std::ceil(platform_w));
        const auto *active_entry = env_.providers.entry(browser_.active(), browser_.active_key().instance);
        const std::string_view active_short = active_entry ? lyren::tr(active_entry->short_name) : lyren::tr(platform(browser_.active()).short_name);
        const Rect selector = ui::center(ui::cut_left(r, platform_w + 57), platform_w + 57, ctl_h);
        const ui::Id platform_id = ui.id("platform");
        const auto picked = ui.interact(platform_id, selector);
        if (picked.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        const auto [hot, down] = ui.feel(platform_id, picked);
        const Rect pill = selector.inset(down);
        p.rect(pill, t.fill(1 + 0.85f * hot), t.round(pill.h));
        p.icon(platform(browser_.active()).logo, {pill.x + 9, pill.y + (pill.h - 16) / 2, 16, 16}, t.text_dim.mix(t.text, hot));
        ui.label({pill.x + 31, pill.y, platform_w + 1, pill.h}, active_short, name_style);
        p.icon("chevron-down", {pill.right() - 21, pill.y + (pill.h - 12) / 2, 12, 12}, t.text_dim.mix(t.text, hot));
        if (picked.clicked) {
            std::vector<ui::MenuItem> items;
            for (const auto &entry : entries) {
                items.push_back({.icon = std::string(platform(entry.source).logo),
                                 .label = std::string(lyren::tr(entry.name)),
                                 .action =
                                     [this, source = entry.source, inst = entry.instance] {
                                         browser_.switch_platform(source, inst);
                                     },
                                 .checked = entry.source == browser_.active() && entry.instance == browser_.active_key().instance});
            }
            if (any_accounts) {
                items.push_back({});
                items.push_back({"user", std::string(lyren::tr("Accounts")), [this, &ui] {
                                     shell_.account.open(ui);
                                 }});
            }
            ui.open_menu(selector.x, selector.bottom() + 6, std::move(items));
        }
        ui::cut_left(r, 8);

        const Rect settings = ui::cut_right(r, 36);
        const bool on_settings = browser_.route().page == Page::settings;
        const bool has_update = shell_.updates.has_update();
        const Rect settings_btn = ui::center(settings, ctl_h, ctl_h);
        SmallText<64> settings_tip_buf;
        std::string_view settings_tip = lyren::tr("Settings");
        if (has_update) {
            settings_tip_buf = small_trf<64>("Update available: v{}", shell_.updates.latest());
            settings_tip = settings_tip_buf;
        }
        if (ui.icon_button(ui.id("settings"), settings_btn, "settings", 16, on_settings, settings_tip)) {
            if (on_settings) {
                shell_.back();
            } else {
                browser_.open(Page::settings);
            }
        }
        if (has_update) {
            p.rect({settings_btn.right() - 7, settings_btn.y + 3, 6, 6}, t.accent, 3);
        }
        if (any_accounts) {
            const Rect account = ui::cut_right(r, 36);
            if (const auto &mine = shelf().account; mine && env_.has_account(browser_.active(), browser_.active_key().instance)) {
                // Signed in: the avatar opens the listener's own page; from there, or with a right click, the accounts.
                const Rect face = ui::center(account, 28, 28);
                const ui::Id id = ui.id("account");
                const auto it = ui.interact(id, face.inset(-1));
                if (it.hovered) {
                    ui.cursor = wl::Cursor::pointer;
                }
                const bool here = browser_.route().page == Page::profile && library_.own(browser_.route().card);
                const float ring = ui.anim(id, here ? 1 : it.hovered ? 0.5f : 0, pace::quick);
                if (ring > 0) {
                    p.rect(face.inset(-2), {0, 0, 0, 0}, 16, (here ? t.accent : t.text).with_alpha(ring * (here ? 0.9f : 0.5f)), 1.5f);
                }
                cover(ui, face, mine->avatar, 14, "user");
                if (it.hovered && !it.held) {
                    SmallText<64> tip_buf;
                    std::string_view tip = here ? lyren::tr("Accounts") : lyren::tr("My profile");
                    if (!here && mine->vip) {
                        tip_buf = small_format<64>("{} (VIP)", tip);
                        tip = tip_buf;
                    }
                    ui.tooltip(id, face, tip);
                }
                if (it.right_clicked || (it.clicked && here)) {
                    shell_.account.open(ui);
                } else if (it.clicked) {
                    browser_.open_own_profile();
                }
            } else if (ui.icon_button(ui.id("account"), ui::center(account, ctl_h, ctl_h), "user", 16, false, lyren::tr("Accounts"))) {
                shell_.account.open(ui);
            }
        }
        const float w = std::min(400.f, r.w - 24);
        if (w > 120) {
            const float x = std::clamp(center_x - w / 2, r.x + 12, std::max(r.x + 12, r.right() - 12 - w));
            const ui::Id search_id = ui.id("search");
            const Rect search_box{x, bar.y + (bar.h - ctl_h) / 2, w, ctl_h};
            auto sync_suggestions = [&] {
                browser_.update_suggestions(browser_.query);
                sync_quick_jumps(browser_.query);
                if (browser_.query != last_search_query_) {
                    last_search_query_ = browser_.query;
                    search_sel_ = -1;
                }
                const int total = static_cast<int>(search_jumps_.size() + browser_.suggestions().size());
                if (search_sel_ >= total) {
                    search_sel_ = -1;
                }
            };
            bool synced = false;
            if (ui.focus == search_id && !ui.modal_open() && !ui.menu_open()) {
                sync_suggestions();
                synced = true;
                if (const int count = static_cast<int>(search_jumps_.size() + browser_.suggestions().size()); count > 0) {
                    auto &keys = ui.input().keys;
                    for (auto k = keys.begin(); k != keys.end();) {
                        if (k->keysym == XKB_KEY_Down || k->keysym == XKB_KEY_KP_Down) {
                            search_sel_ = search_sel_ + 1 >= count ? -1 : search_sel_ + 1;
                            search_scroll_to_sel_ = search_sel_ >= 0;
                            k = keys.erase(k);
                            ui.redraw();
                        } else if (k->keysym == XKB_KEY_Up || k->keysym == XKB_KEY_KP_Up) {
                            search_sel_ = search_sel_ <= -1 ? count - 1 : search_sel_ - 1;
                            search_scroll_to_sel_ = search_sel_ >= 0;
                            k = keys.erase(k);
                            ui.redraw();
                        } else {
                            ++k;
                        }
                    }
                }
            }
            if (ui.text_box(search_id, search_box, browser_.query, lyren::tr("Search music"), "search", shell_.shortcuts.search_hint)) {
                const int jump_n = static_cast<int>(search_jumps_.size());
                const auto &suggestions = browser_.suggestions();
                if (search_sel_ >= 0 && search_sel_ < jump_n) {
                    const QuickJump picked = search_jumps_[static_cast<size_t>(search_sel_)];
                    browser_.query.clear();
                    execute_quick_jump(picked);
                } else {
                    if (search_sel_ >= jump_n && search_sel_ < jump_n + static_cast<int>(suggestions.size())) {
                        browser_.query = suggestions[static_cast<size_t>(search_sel_ - jump_n)].text;
                    }
                    if (shell_.open_uri(browser_.query)) {
                        browser_.query.clear();
                    } else {
                        browser_.search();
                    }
                }
                ui.focus = 0;
                search_sel_ = -1;
            }
            bool open_now = false;
            if (ui.focus == search_id && !ui.modal_open() && !ui.menu_open()) {
                if (!synced || browser_.query != last_search_query_) {
                    sync_suggestions();
                }
                const auto &suggestions = browser_.suggestions();
                const int count = static_cast<int>(search_jumps_.size() + suggestions.size());
                if (count > 0) {
                    open_now = true;
                    const bool fresh = !search_was_open_ && search_pop_closed_ < 0;
                    if (!search_was_open_) {
                        search_pop_since_ = ui.now;
                        search_pop_closed_ = -1;
                    }
                    search_was_open_ = true;
                    const bool history_header = trim(browser_.query).empty();
                    const bool has_sep = !search_jumps_.empty() && !suggestions.empty();
                    constexpr float pad = 6.f, row_h = 34.f, head_h = 28.f, sep_h = 9.f;
                    const float pop_h = pad * 2 + (history_header ? head_h : 0.f) + static_cast<float>(count) * row_h + (has_sep ? sep_h : 0.f);
                    const float target_h = std::min(pop_h, std::max(row_h + pad * 2, ui.height - search_box.bottom() - 16));
                    const float cur_h = std::round(ui.spring(ui.id("search-pop-h"), target_h, fresh ? 0.f : 180.f));
                    const Rect pop_r{search_box.x, search_box.bottom() + 6, search_box.w, cur_h};
                    search_pop_box_ = pop_r;
                    search_pop_history_ = history_header;
                    if (const uint64_t serial = browser_.suggestions_serial(); search_pop_serial_ != serial) {
                        search_pop_serial_ = serial;
                        search_pop_items_ = suggestions;
                    }
                    if (search_pop_jumps_serial_ != search_jumps_serial_) {
                        search_pop_jumps_serial_ = search_jumps_serial_;
                        search_pop_jumps_ = search_jumps_;
                    }
                    ui.set_popover(
                        pop_r,
                        [this, search_id](ui::Ui &u, Rect box) {
                            draw_search_popover(u, box, search_id, false, u.progress(search_pop_since_, pace::steady));
                        },
                        true);
                }
            }
            if (!open_now) {
                if (search_was_open_) {
                    search_was_open_ = false;
                    search_sel_ = -1;
                    search_pop_closed_ = ui.now;
                }
                if (search_pop_closed_ >= 0) {
                    const float out = ui.progress(search_pop_closed_, 110.f, ui::ease::exit);
                    if (out >= 1.f || (search_pop_items_.empty() && search_pop_jumps_.empty())) {
                        search_pop_closed_ = -1;
                        search_pop_jumps_.clear();
                        search_pop_items_.clear();
                    } else {
                        const float vis = ui.progress(search_pop_since_, pace::steady) * (1.f - out);
                        ui.set_popover(
                            search_pop_box_,
                            [this, search_id, vis](ui::Ui &u, Rect box) {
                                draw_search_popover(u, box, search_id, true, vis);
                            },
                            false);
                    }
                } else {
                    search_sel_ = -1;
                }
            }
        }
    }

    void Chrome::sync_quick_jumps(std::string_view input) {
        struct PageTarget {
            Page page;
            std::string_view icon, key;
        };
        static constexpr std::array<PageTarget, 10> page_targets{{
            {Page::recommend, "compass", "For you"},
            {Page::toplist, "list-ordered", "Charts"},
            {Page::square, "layout-grid", "Browse"},
            {Page::liked, "heart", "Liked songs"},
            {Page::recent, "history", "Recently played"},
            {Page::collection, "star", "My collection"},
            {Page::pinned, "pin", "Offline songs"},
            {Page::local, "folder", "Local library"},
            {Page::stats, "bar-chart", "Listening stats"},
            {Page::settings, "settings", "Settings"},
        }};

        uint16_t mask = 0;
        for (size_t i = 0; i < page_targets.size(); ++i) {
            const bool ok = page_targets[i].page == Page::local ? env_.providers.contains(Source::local)
                                                                : browser_.supports(page_targets[i].page, browser_.active(), browser_.active_key().instance);
            if (ok) {
                mask |= static_cast<uint16_t>(1u << i);
            }
        }
        const uint64_t local_serial = env_.store ? env_.store->playlists_serial() : 0;
        const auto &online_lists = shelf().playlists;
        const uint64_t pl_gen = shelf().playlist_gen;
        const size_t pl_count = online_lists.size();
        const uint64_t q_ver = playback_.queue_version();
        const Language lang = language();
        if (input == jump_query_ && browser_.active_key() == jump_source_ && lang == jump_lang_ && local_serial == jump_local_serial_ && pl_gen == jump_playlist_gen_ &&
            pl_count == jump_playlist_count_ && q_ver == jump_queue_ver_ && mask == jump_supports_) {
            return;
        }
        jump_query_.assign(input);
        jump_source_ = browser_.active_key();
        jump_lang_ = lang;
        jump_local_serial_ = local_serial;
        jump_playlist_gen_ = pl_gen;
        jump_playlist_count_ = pl_count;
        jump_queue_ver_ = q_ver;
        jump_supports_ = mask;
        search_jumps_.clear();
        ++search_jumps_serial_;

        const std::string_view q = trim(input);
        if (q.empty() || parse_share_url(q)) {
            return;
        }
        const auto match = matches_query(q);
        for (size_t i = 0; i < page_targets.size() && search_jumps_.size() < search_jumps_.capacity(); ++i) {
            if (!(mask & (1u << i))) {
                continue;
            }
            const auto &pt = page_targets[i];
            const std::string_view localized = lyren::tr(pt.key);
            if (match(pt.key) || match(localized)) {
                search_jumps_.push_back({.kind = JumpKind::page, .icon = pt.icon, .title = std::string(localized), .page = pt.page});
            }
        }
        for (const auto &c : local_playlists_.cards()) {
            if (search_jumps_.size() >= search_jumps_.capacity()) {
                break;
            }
            if (match(c.title)) {
                search_jumps_.push_back({.kind = JumpKind::playlist, .icon = "list-music", .title = c.title, .card = c});
            }
        }
        if (browser_.active() != Source::local) {
            for (const auto &c : online_lists) {
                if (search_jumps_.size() >= search_jumps_.capacity()) {
                    break;
                }
                if (match(c.title)) {
                    search_jumps_.push_back({.kind = JumpKind::playlist, .icon = "list-music", .title = c.title, .card = c});
                }
            }
        }
        const auto &queue = playback_.queue();
        for (size_t i = 0; i < queue.size() && search_jumps_.size() < search_jumps_.capacity(); ++i) {
            const auto &tr = queue[i];
            if (match(tr.title) || match(tr.artist)) {
                search_jumps_.push_back({.kind = JumpKind::queue, .icon = "play", .title = tr.title, .queue_index = static_cast<int>(i)});
            }
        }
    }

    void Chrome::execute_quick_jump(const QuickJump &jump) {
        switch (jump.kind) {
            case JumpKind::page:
                if (jump.page == Page::local) {
                    browser_.open(Page::local, {.source = Source::local});
                } else {
                    browser_.open(jump.page);
                }
                break;
            case JumpKind::playlist:
                browser_.open(jump.card);
                break;
            case JumpKind::queue:
                if (jump.queue_index >= 0 && jump.queue_index < static_cast<int>(playback_.queue().size())) {
                    playback_.jump(jump.queue_index);
                }
                break;
        }
    }

    void Chrome::draw_search_popover(ui::Ui &u, Rect box, ui::Id search_id, bool closing, float vis) {
        auto &pp = u.painter();
        const auto &th = u.theme();
        Fade fade(pp, vis);
        box.y -= (1.f - vis) * 4.f;
        pp.rect(box, th.elevated, th.radius + 2, th.border.with_alpha(0.9f), 1);

        u.push_clip(box);
        constexpr float kpad = 6.f, krow_h = 34.f, khead_h = 28.f, ksep_h = 9.f;
        float y = box.y + kpad;
        bool clear_all = false;
        std::optional<int> pick_jump;
        std::optional<std::string> remove_term, pick_term;
        const bool history_header = closing ? search_pop_history_ : trim(browser_.query).empty();

        if (history_header) {
            const Rect hdr{box.x + kpad, y, box.w - kpad * 2, khead_h};
            const auto clear_lbl = lyren::tr("Clear");
            const auto clear_st = th.style(type::micro, th.text_dim, text::medium);
            const float cw = std::ceil(pp.measure(clear_lbl, clear_st)) + 16.f;
            const Rect clear_r{hdr.right() - cw, hdr.y + (hdr.h - 22) / 2, cw, 22};
            const ui::Id clear_id = u.id("search-clear-history");
            const auto cit = u.interact(clear_id, clear_r);
            if (cit.hovered) {
                u.cursor = wl::Cursor::pointer;
            }
            const auto [chot, cdown] = u.feel(clear_id, cit, pace::quick);
            if (chot > 0) {
                pp.rect(clear_r.inset(cdown * 0.8f), th.fill(1.15f * chot + 0.6f * cdown), th.round(clear_r.h));
            }
            u.label(clear_r, clear_lbl, th.style(type::micro, th.text_dim.mix(th.text, chot), text::medium), ui::Align::center);
            if (cit.clicked) {
                clear_all = true;
            }
            if (!closing && u.is_active(clear_id)) {
                u.keep_focus(search_id);
            }
            u.label({hdr.x + 8, hdr.y, std::max(0.f, clear_r.x - hdr.x - 12), hdr.h}, lyren::tr("Recent searches"), th.style(type::micro, th.faint(), text::semibold));
            y += khead_h;
        }

        const auto &jumps = closing ? search_pop_jumps_ : search_jumps_;
        const auto &items = closing ? search_pop_items_ : browser_.suggestions();
        const bool has_sep = !jumps.empty() && !items.empty();
        auto row_top = [&](int idx) {
            return static_cast<float>(idx) * krow_h + (has_sep && idx >= static_cast<int>(jumps.size()) ? ksep_h : 0.f);
        };
        if (!closing) {
            const bool ptr_moved = search_last_px_ >= 0.f && (std::abs(u.input().x - search_last_px_) > 0.5f || std::abs(u.input().y - search_last_py_) > 0.5f);
            search_last_px_ = u.input().x;
            search_last_py_ = u.input().y;
            const Rect list_view_probe{box.x, y, box.w, std::max(0.f, box.bottom() - kpad - y)};
            if (ptr_moved && list_view_probe.contains(u.input().x, u.input().y)) {
                search_sel_ = -1;
            }
        }
        const Rect list_view{box.x, y, box.w, std::max(0.f, box.bottom() - kpad - y)};
        const float content_h = static_cast<float>(jumps.size() + items.size()) * krow_h + (has_sep ? ksep_h : 0.f);
        const bool scrollable = content_h > list_view.h + 1.f;
        const ui::Id list_scroll_id = u.id("search-suggest-scroll");
        float off = 0.f;
        if (scrollable) {
            off = u.begin_scroll(list_scroll_id, list_view, content_h);
            if (!closing && std::exchange(search_scroll_to_sel_, false) && search_sel_ >= 0) {
                const float sel_top = row_top(search_sel_);
                if (sel_top < off) {
                    u.scroll_to(list_scroll_id, sel_top, false);
                    off = sel_top;
                } else if (sel_top + krow_h > off + list_view.h) {
                    const float target = std::max(0.f, sel_top + krow_h - list_view.h);
                    u.scroll_to(list_scroll_id, target, false);
                    off = target;
                }
            }
        } else {
            search_scroll_to_sel_ = false;
        }
        const float row_right_pad = kpad + (scrollable ? 6.f : 0.f);
        const auto hint_st = th.style(type::micro, th.faint());
        u.push_id(u.id("search-jumps"));
        for (size_t i = 0; i < jumps.size(); ++i) {
            const Rect row{box.x + kpad, y + row_top(static_cast<int>(i)) - off, box.w - kpad - row_right_pad, krow_h};
            if (row.bottom() < list_view.y || row.y > list_view.bottom()) {
                continue;
            }
            const auto &entry = jumps[i];
            const ui::Id rid = u.id(static_cast<uint64_t>(i));
            const bool kb_sel = !closing && static_cast<int>(i) == search_sel_;
            const bool active_row = !closing && u.is_active(rid);
            const bool hovering_row = !closing && (active_row || (search_sel_ < 0 && u.hovering(row)));
            const float hot = u.anim(rid, hovering_row ? 1.f : 0.f, pace::quick);
            if (kb_sel || hot > 0) {
                pp.rect(row, th.fill(kb_sel ? 1.35f : hot), th.radius_s());
            }
            const auto it = u.interact(rid, row);
            if (it.hovered) {
                u.cursor = wl::Cursor::pointer;
            }
            if (it.pressed) {
                u.keep_focus(search_id);
            }
            if (it.clicked) {
                pick_jump = static_cast<int>(i);
            }
            pp.icon(entry.icon, {row.x + 8, row.y + (row.h - 16) / 2, 16, 16}, kb_sel ? th.accent : th.text_dim.mix(th.text, hot * 0.5f));
            const std::string_view hint = lyren::tr(entry.kind == JumpKind::page ? "Page" : entry.kind == JumpKind::playlist ? "Playlist" : "Queue");
            const float hint_w = std::ceil(pp.measure(hint, hint_st)) + 2.f;
            u.label({row.right() - 8.f - hint_w, row.y, hint_w, row.h}, hint, hint_st, ui::Align::right);
            u.label({row.x + 32, row.y, std::max(0.f, row.w - 32 - 16.f - hint_w), row.h}, entry.title,
                    th.style(type::label, kb_sel ? th.text : th.text.with_alpha(0.92f), kb_sel ? text::medium : 0));
        }
        u.pop_id();
        if (has_sep) {
            const float sy = y + static_cast<float>(jumps.size()) * krow_h + 4.f - off;
            if (sy >= list_view.y && sy <= list_view.bottom()) {
                pp.rect({box.x + kpad + 8.f, sy, std::max(0.f, box.w - kpad - row_right_pad - 16.f), 1.f}, th.line(0.65f));
            }
        }
        u.push_id(u.id("search-suggest"));
        for (size_t i = 0; i < items.size(); ++i) {
            const int comb = static_cast<int>(jumps.size() + i);
            const Rect row{box.x + kpad, y + row_top(comb) - off, box.w - kpad - row_right_pad, krow_h};
            if (row.bottom() < list_view.y || row.y > list_view.bottom()) {
                continue;
            }
            const auto &entry = items[i];
            const ui::Id rid = u.id(static_cast<uint64_t>(i));
            const ui::Id del_id = ui::sub_id(rid, 0xde);
            const bool kb_sel = !closing && comb == search_sel_;
            const bool active_row = !closing && (u.is_active(rid) || (entry.from_history && u.is_active(del_id)));
            const bool hovering_row = !closing && (active_row || (search_sel_ < 0 && u.hovering(row)));
            const float hot = u.anim(rid, hovering_row ? 1.f : 0.f, pace::quick);
            if (kb_sel || hot > 0) {
                pp.rect(row, th.fill(kb_sel ? 1.35f : hot), th.radius_s());
            }
            float right_pad = 8.f;
            if (entry.from_history) {
                right_pad = 32.f;
                const float x_a = kb_sel ? 1.f : hot;
                if (x_a > 0.01f) {
                    Fade x_fade(pp, x_a);
                    ui::Enabled x_en(u, hovering_row || kb_sel, 1.f);
                    const Rect del_r{row.right() - 26, row.y + (row.h - 24) / 2, 24, 24};
                    const auto dit = u.interact(del_id, del_r);
                    if (dit.hovered) {
                        u.cursor = wl::Cursor::pointer;
                    }
                    if (dit.pressed) {
                        u.keep_focus(search_id);
                    }
                    const float dhot = u.anim(del_id, dit.hovered ? 1.f : 0.f, pace::quick);
                    if (dhot > 0) {
                        pp.rect(del_r, th.fill(1.2f * dhot), th.radius_s());
                    }
                    pp.icon("x", ui::center(del_r, 12, 12), th.text_dim.mix(th.text, dhot));
                    if (dit.clicked) {
                        remove_term = entry.text;
                    }
                }
            }
            const auto it = u.interact(rid, row);
            if (it.hovered) {
                u.cursor = wl::Cursor::pointer;
            }
            if (it.pressed) {
                u.keep_focus(search_id);
            }
            if (it.clicked) {
                pick_term = entry.text;
            }
            const std::string_view icon = entry.is_link ? "link" : entry.from_history ? "history" : "search";
            pp.icon(icon, {row.x + 8, row.y + (row.h - 16) / 2, 16, 16}, kb_sel || entry.is_link ? th.accent : th.text_dim.mix(th.text, hot * 0.5f));
            const std::string_view shown_label = entry.label.empty() ? std::string_view(entry.text) : std::string_view(entry.label);
            u.label({row.x + 32, row.y, std::max(0.f, row.w - 32 - right_pad), row.h}, shown_label,
                    th.style(type::label, kb_sel || entry.is_link ? th.text : th.text.with_alpha(0.92f), kb_sel || entry.is_link ? text::medium : 0));
        }
        u.pop_id();
        if (scrollable) {
            u.end_scroll();
        }
        u.pop_clip();

        if (closing) {
            return;
        }
        // Keep focus alive if the user clicks empty chrome inside the popover (e.g. its header).
        if (const auto bg = u.interact(u.id("search-pop-bg"), box); bg.pressed) {
            u.keep_focus(search_id);
        }
        if (clear_all) {
            browser_.clear_search_history();
            search_sel_ = -1;
            u.keep_focus(search_id);
        } else if (remove_term) {
            browser_.remove_search_history(*remove_term);
            search_sel_ = -1;
            u.keep_focus(search_id);
        } else if (pick_jump && *pick_jump >= 0 && static_cast<size_t>(*pick_jump) < jumps.size()) {
            const QuickJump picked = jumps[static_cast<size_t>(*pick_jump)];
            browser_.query.clear();
            execute_quick_jump(picked);
            u.focus = 0;
            search_sel_ = -1;
        } else if (pick_term) {
            if (shell_.open_uri(*pick_term)) {
                browser_.query.clear();
            } else {
                browser_.query = std::move(*pick_term);
                browser_.search();
            }
            u.focus = 0;
            search_sel_ = -1;
        }
    }

    void Chrome::sidebar(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        struct Nav {
            Page page;
            std::string_view icon, label;
        };
        // Keep "My music" focused on playable collections so user playlists stay above the fold; profile lives on the
        // top-bar avatar, stats lives alongside Recently played, and recommendation exclusions live in Playback settings.
        const auto entries = std::to_array<Nav>({{Page::local, "folder", lyren::tr("Local library")},
                                                 {Page::recommend, "compass", lyren::tr("For you")},
                                                 {Page::toplist, "list-ordered", lyren::tr("Charts")},
                                                 {Page::square, "layout-grid", lyren::tr("Browse")},
                                                 {Page::fm, "radio", lyren::tr(provider().radio_title)},
                                                 {Page::liked, "heart", lyren::tr("Liked songs")},
                                                 {Page::recent, "history", lyren::tr("Recently played")},
                                                 {Page::collection, "star", lyren::tr("My collection")},
                                                 {Page::pinned, "pin", lyren::tr("Offline songs")},
                                                 {Page::cloud, "cloud", lyren::tr("My cloud")}});
        constexpr size_t discover = 5; // the entries before "My music"
        std::inplace_vector<Nav, entries.size()> nav;
        size_t mine = 0;
        for (size_t k = 0; k < entries.size(); ++k) {
            if (browser_.supports(entries[k].page, browser_.active(), browser_.active_key().instance)) {
                nav.push_back(entries[k]);
                mine += k < discover;
            }
        }
        const size_t lists = nav.size();
        const auto &local_lists = local_playlists_.cards();
        const bool show_online_lists = browser_.active() != Source::local;
        const auto &playlists = shelf().playlists;
        const size_t online_start = lists + local_lists.size();
        const auto &route = browser_.route();
        constexpr float item_h = 35, step = 37, head_h = 36, rail = metrics::rail_w;
        // Labels fade as the sidebar folds into the rail.
        const float labels = std::clamp((r.w - rail) / (metrics::sidebar_w - rail), 0.f, 1.f);
        const float y_discover = 4.f + head_h;
        const float y_mine = y_discover + step * static_cast<float>(mine) + head_h;
        const float y_local = y_mine + step * static_cast<float>(lists - mine) + head_h;
        const float local_block = local_lists.empty() ? (labels > 0.01f ? 26.f : 0.f) : step * static_cast<float>(local_lists.size());
        const float y_online = y_local + local_block + head_h;
        auto item_y = [&](size_t k) {
            if (k < mine) {
                return y_discover + step * static_cast<float>(k);
            }
            if (k < lists) {
                return y_mine + step * static_cast<float>(k - mine);
            }
            if (k < online_start) {
                return y_local + step * static_cast<float>(k - lists);
            }
            return y_online + step * static_cast<float>(k - online_start);
        };

        const float online_block = show_online_lists ? (head_h + (playlists.empty() ? 36.f : step * static_cast<float>(playlists.size()))) : 0.f;
        const float content = y_local + local_block + online_block + 8.f;
        const ui::Id sidebar_scroll_id = ui::sub_id(ui.id("sidebar"), std::to_underlying(browser_.active()) ^ (std::hash<std::string_view>{}(browser_.active_key().instance) << 4));
        const float off = ui.begin_scroll(sidebar_scroll_id, r, content);
        // Limit both selection lookup and widget IDs to the rows that can reach the viewport.
        auto visible = [&](const auto &cards, float top) {
            const int first = std::max(0, static_cast<int>((off - top) / step));
            const int last = std::max(first, static_cast<int>(std::ceil((off + r.h - top) / step)));
            return std::views::enumerate(cards) | std::views::drop(first) | std::views::take(last - first);
        };
        const auto local_rows = visible(local_lists, y_local);
        const auto online_rows = visible(playlists, y_online);
        int selected = -1;
        for (size_t k = 0; k < nav.size(); ++k) {
            // Today's mix, the radar and the new releases are reached from "For you"; listening stats pair with "Recently played".
            const bool under_first = k == 0 && (route.page == Page::daily || route.page == Page::radar || route.page == Page::releases);
            const bool under_recent = nav[k].page == Page::recent && route.page == Page::stats;
            const bool here = nav[k].page == route.page;
            if (here || under_first || under_recent) {
                selected = static_cast<int>(k);
            }
        }
        if (route.page == Page::local_playlist) {
            for (const auto &[i, card] : local_rows) {
                if (same(card, route.card)) {
                    selected = static_cast<int>(lists + i);
                }
            }
        }
        if (show_online_lists && route.page == Page::playlist) {
            for (const auto &[i, card] : online_rows) {
                if (same(card, route.card)) {
                    selected = static_cast<int>(online_start + i);
                }
            }
        }

        const Rect row0{r.x + 8, 0, r.w - 16, item_h};

        // One highlight glides to the selected entry and fades out in place when leaving sidebar routes.
        const float lit = ui.anim(ui.id("side-lit"), selected >= 0 ? 1 : 0, pace::steady);
        if (lit > 0) {
            const float to = selected >= 0 ? item_y(static_cast<size_t>(selected)) : ui.spring_value(ui.id("side-sel"), 0);
            const float y = ui.spring(ui.id("side-sel"), to, 240);
            p.rect({row0.x, r.y + y - off, row0.w, item_h}, t.fill(1.45f * lit), t.radius_s());
        }

        auto heading_at = [&](float section_y, bool divider, std::string_view text) {
            const float y = r.y + section_y - head_h - off;
            if (labels > 0.01f) {
                ui.label({r.x + metrics::sidebar_left, y + 12, r.w - 84, 22}, text, t.style(type::micro, t.faint().with_alpha(labels), text::semibold));
            }
            if (labels < 0.99f && divider) {
                p.rect({r.x + 20, y + head_h / 2, r.w - 40, 1}, t.line(1 - labels));
            }
        };
        auto item = [&](ui::Id id, size_t k, std::string_view label, std::string_view icon, const Card *playlist, bool is_local) {
            Rect row = row0;
            row.y = r.y + item_y(k) - off;
            const Rect clip = ui.clip();
            if (row.bottom() < clip.y || row.y > clip.bottom()) {
                return false;
            }
            const auto it = ui.interact(id, row);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const auto [hot, down] = ui.feel(id, it, pace::quick);
            const bool on = selected == static_cast<int>(k);
            const float active_k = ui.anim(ui::sub_id(id, 0xa1), on ? 1.f : 0.f, pace::steady);
            if (hot > 0 && active_k < 1.f) {
                p.rect(row.inset(down), t.fill(hot * (1.f - active_k)), t.radius_s());
            }
            const float icon_cx = r.x + std::lerp(r.w * 0.5f, metrics::sidebar_icon_cx, labels);
            if (playlist) {
                const Rect art_r{icon_cx - 10, row.y + (row.h - 20) * 0.5f, 20, 20};
                cover(ui, art_r, playlist->cover, 5, "list-music");
            } else {
                const Rect glyph{icon_cx - 8, row.y + (row.h - 16) * 0.5f, 16, 16};
                p.icon(icon, glyph, t.text_dim.mix(t.text, hot * 0.7f).mix(t.accent, active_k));
            }
            if (labels > 0.01f) {
                const ui::Color color = t.text_dim.mix(t.text, 0.45f + 0.55f * std::max(hot, active_k));
                const float tx = r.x + metrics::sidebar_text_x;
                const bool locked = playlist && !is_local && playlist->hidden.value_or(false) && labels > 0.5f;
                if (locked) {
                    p.icon("lock", {row.right() - 20, row.y + (row.h - 12) * 0.5f, 12, 12}, t.faint().with_alpha(labels));
                }
                const Rect name{tx, row.y, std::max(0.f, row.right() - tx - (locked ? 26.f : 8.f)), row.h};
                const auto style = t.style(type::body, color.with_alpha(labels), on ? text::medium : 0);
                ui.label(name, label, style);
                if (it.hovered) {
                    ui.overflow_tip(id, name, label, style);
                }
            } else if (it.hovered && !it.held) {
                ui.tooltip(id, row, label);
            }
            if (playlist && it.right_clicked) {
                std::vector<ui::MenuItem> menu;
                const Card c = *playlist;
                if (is_local) {
                    if (auto export_items = shell_.dialogs.export_playlist_items(ui, c.title, local_playlists_.tracks(c.id)); !export_items.empty()) {
                        menu.push_back({.icon = "download", .label = std::string(lyren::tr("Export")), .children = std::move(export_items)});
                    } else {
                        menu.push_back({"download", std::string(lyren::tr("Export")), [&ui] {
                                            ui.toast(std::string(lyren::tr("No songs here yet")), "download");
                                        }});
                    }
                    menu.push_back({"arrow-left-right", std::string(lyren::tr("Migrate to platform")), [this, &ui, c] {
                                        shell_.dialogs.migrate_playlist(ui, c.title, local_playlists_.tracks(c.id));
                                    }});
                    menu.push_back({});
                    menu.push_back({"pencil", std::string(lyren::tr("Rename")), [this, &ui, c] {
                                        shell_.dialogs.edit_local_playlist(ui, c);
                                    }});
                    menu.push_back({"trash", std::string(lyren::tr("Delete playlist")),
                                    [this, &ui, c] {
                                        shell_.dialogs.confirm_delete(ui, c);
                                    },
                                    true});
                } else {
                    if (auto link = share_url(c); !link.empty()) {
                        menu.push_back({"copy", std::string(lyren::tr("Copy link")), [&ui, link = std::move(link)] {
                                            ui.copy = link;
                                            ui.toast(std::string(lyren::tr("Link copied")), "copy");
                                        }});
                    }
                    if (c.owned && provider(c).capabilities.playlist_edit) {
                        menu.push_back({"pencil", std::string(lyren::tr("Edit playlist")), [this, &ui, c] {
                                            shell_.dialogs.edit_playlist(ui, c);
                                        }});
                        menu.push_back({"trash", std::string(lyren::tr("Delete playlist")),
                                        [this, &ui, c] {
                                            shell_.dialogs.confirm_delete(ui, c);
                                        },
                                        true});
                    } else if (!c.owned && provider(c).capabilities.collect_playlists) {
                        menu.push_back({"trash", std::string(lyren::tr("Remove")),
                                        [this, c] {
                                            library_.set_collected(c, false);
                                        },
                                        true});
                    }
                }
                if (!menu.empty()) {
                    ui.open_menu(it.px, it.py, std::move(menu));
                }
            }
            return it.clicked;
        };

        heading_at(y_discover, false, lyren::tr("Discover"));
        heading_at(y_mine, true, lyren::tr("My music"));
        heading_at(y_local, false, lyren::tr("Local playlists"));
        const bool can_create = show_online_lists && signed_in() && provider().capabilities.playlist_edit;
        const bool can_write = can_create && !library_.writing(browser_.active_key(), "") && shelf().account.has_value();
        // A folded sidebar still offers all creation and import actions in one row.
        if (labels < 0.5f) {
            Fade fade(p, 1 - smooth01(labels * 2));
            ui::Enabled reachable(ui, labels < 0.25f, 1.f);
            const Rect add = ui::center({r.x, r.y + y_local - head_h - off, r.w, head_h}, 30, 30);
            if (ui.icon_button(ui.id("playlist-actions"), add, "folder-plus", 16, false, lyren::tr("Playlists"))) {
                std::vector<ui::MenuItem> menu;
                menu.push_back({"folder-plus", std::string(lyren::tr("New local playlist")), [this, &ui] {
                                    shell_.dialogs.edit_local_playlist(ui);
                                }});
                menu.push_back({"upload", std::string(lyren::tr("Import playlist")), [this, &ui] {
                                    shell_.dialogs.import_playlist(ui);
                                }});
                if (can_write) {
                    menu.push_back({"list-plus", std::string(lyren::tr("New playlist")), [this, &ui, source = browser_.active_key()] {
                                        if (browser_.active_key() == source) {
                                            shell_.dialogs.edit_playlist(ui);
                                        }
                                    }});
                }
                ui.open_menu(add.right() + 6, add.y, std::move(menu));
            }
        }
        const float action_a = smooth01((labels - 0.5f) / 0.5f);
        const float right_btn_x = r.x + metrics::sidebar_right_cx - 13;
        if (action_a > 0.01f) {
            Fade fade(p, action_a);
            ui::Enabled reachable(ui, action_a > 0.5f, 1.f);
            const float y = r.y + y_local - head_h - off;
            if (ui.icon_button(ui.id("import-playlist"), {right_btn_x - 28, y + 10, 26, 26}, "upload", 14, false, lyren::tr("Import playlist"))) {
                shell_.dialogs.import_playlist(ui);
            }
            if (ui.icon_button(ui.id("new-local-playlist"), {right_btn_x, y + 10, 26, 26}, "plus", 14, false, lyren::tr("New local playlist"))) {
                shell_.dialogs.edit_local_playlist(ui);
            }
        }
        if (show_online_lists) {
            heading_at(y_online, !playlists.empty(), lyren::tr("Playlists"));
            if (can_create && action_a > 0.01f) {
                Fade fade(p, action_a);
                ui::Enabled reachable(ui, action_a > 0.5f, 1.f);
                const float y = r.y + y_online - head_h - off;
                ui::Enabled idle(ui, can_write);
                if (ui.icon_button(ui.id("new-playlist"), {right_btn_x, y + 10, 26, 26}, "plus", 14, false, lyren::tr("New playlist"))) {
                    shell_.dialogs.edit_playlist(ui);
                }
            }
        }
        for (size_t k = 0; k < nav.size(); ++k) {
            if (item(ui.id(nav[k].icon), k, nav[k].label, nav[k].icon, nullptr, false)) {
                browser_.open(nav[k].page);
            }
        }
        ui.push_id(ui.id("local-playlists"));
        for (const auto &[i, card] : local_rows) {
            if (item(item_id(ui, card), lists + i, card.title, {}, &card, true)) {
                browser_.open(card);
            }
        }
        ui.pop_id();
        if (local_lists.empty() && labels > 0.01f) {
            ui.label({r.x + 18, r.y + y_local - off, r.w - 36, 20}, lyren::tr("No local playlists"), t.style(type::caption, t.faint().with_alpha(labels)));
        }
        if (show_online_lists) {
            ui.push_id(ui.id("playlists"));
            for (const auto &[i, card] : online_rows) {
                if (item(item_id(ui, card), online_start + i, card.title, {}, &card, false)) {
                    browser_.open(card);
                }
            }
            ui.pop_id();
            if (playlists.empty() && labels > 0.01f) {
                ui.label({r.x + 18, r.y + y_online - off, r.w - 36, 20}, signed_in() ? lyren::tr("No playlists yet") : lyren::tr("Sign in to see your playlists"),
                         t.style(type::caption, t.faint().with_alpha(labels)));
            }
        }
        ui.end_scroll();
    }

} // namespace lyren
