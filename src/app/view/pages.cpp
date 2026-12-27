#include "app/view/pages.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <inplace_vector>
#include <memory>
#include <ranges>

#include "app/images.hpp"
#include "app/model/browser.hpp"
#include "app/model/library.hpp"
#include "app/model/local_playlists.hpp"
#include "app/model/pins.hpp"
#include "app/model/playback.hpp"
#include "app/view/pages_internal.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"

namespace lyren {

    using namespace pages_detail;

    float Pages::play_buttons(ui::Ui &ui, float x, float y, TrackView tracks, float height, float compact) {
        const float ck = std::clamp(compact, 0.f, 1.f);
        const auto play_label = lyren::tr("Play all");
        const auto shuffle_label = lyren::tr("Shuffle");
        const float play_w = ui.button_width(play_label, true);
        const float shuffle_full = ui.button_width(shuffle_label, true);
        const float shuffle_w = std::round(std::lerp(shuffle_full, height, ck));
        const float gap = std::lerp(10.f, 8.f, ck);
        ui::Enabled possible(ui, !tracks.empty());
        if (ui.button(ui.id("play-all"), {x, y, play_w, height}, play_label, ui::ButtonKind::primary, "play-fill")) {
            playback_.play_all(tracks.copy(), false);
        }
        x += play_w + gap;
        if (morph_button(ui, ui.id("shuffle-all"), {x, y, shuffle_w, height}, shuffle_label, ui::ButtonKind::secondary, "shuffle", ck, shuffle_full)) {
            playback_.play_all(tracks.copy(), true);
        }
        return x + shuffle_w + gap;
    }

    float Pages::collection_button(ui::Ui &ui, float x, float y, float height, float compact) {
        const float ck = std::clamp(compact, 0.f, 1.f);
        const auto &route = browser_.route();
        const Card &c = route.card;
        const bool artist = route.page == Page::artist;
        const auto reported = artist ? route.artist->info->followed : route.list->album.collected;
        const auto &sk = browser_.active_key();
        const auto kept = library_.kept(sk, artist ? Library::Preference::artist : Library::Preference::album, c.id, reported);
        const auto yes = lyren::tr(artist ? "Following" : "Saved"), no = lyren::tr(artist ? "Follow" : "Save");
        const float full_w = std::max(ui.button_width(yes, true), ui.button_width(no, true));
        const Rect r{x, y, std::round(std::lerp(full_w, height, ck)), height};
        if (!kept) {
            if (library_.shelf(sk).collection[artist].loading) {
                ui.spinner(ui::center(r, 16, 16), ui.theme().text_dim, 2);
            } else {
                const auto retry = lyren::tr("Retry");
                if (morph_button(ui, ui.id("collection-retry"), r, retry, ui::ButtonKind::secondary, "refresh-cw", ck, full_w)) {
                    spawn(library_.load_collection(sk));
                }
            }
            return r.w;
        }
        const bool on = *kept;
        const auto label = on ? yes : no;
        const auto icon = artist ? (on ? "user-check" : "user-plus") : (on ? "star-fill" : "star");
        const auto kind = artist && !on ? ui::ButtonKind::tonal : ui::ButtonKind::secondary;
        if (morph_button(ui, ui.id(artist ? "follow" : "collect"), r, label, kind, icon, ck, full_w)) {
            if (artist) {
                const auto &info = *route.artist->info;
                library_.set_followed({.kind = CardKind::artist, .source = c.source, .instance = c.instance, .id = c.id, .title = info.name, .cover = info.avatar}, !on);
            } else {
                library_.set_collected(
                    {.kind = CardKind::album, .source = c.source, .instance = c.instance, .id = c.id, .title = c.title, .subtitle = route.list->album.artist, .cover = c.cover},
                    !on);
            }
        }
        return r.w;
    }

    bool Pages::page_tabs(ui::Ui &ui, ui::Id id, Rect r, std::span<const std::string_view> labels, int &selected, std::span<const bool> enabled) {
        const int before = selected;
        std::inplace_vector<std::string_view, 8> visible;
        std::inplace_vector<int, 8> indices;
        int tab = 0;
        for (size_t i = 0; i < labels.size(); ++i) {
            if (enabled.empty() || enabled[i]) {
                if (static_cast<int>(i) == selected) {
                    tab = static_cast<int>(visible.size());
                }
                visible.push_back(labels[i]);
                indices.push_back(static_cast<int>(i));
            }
        }
        ui.tabs(id, r, visible, tab);
        selected = indices[tab];
        if (selected == before) {
            return false;
        }
        browser_.reset_selection();
        browser_.tab_since = ui.now;
        browser_.tab_direction = selected > before ? 1 : -1;
        return true;
    }

    float Pages::tab_enter(ui::Ui &ui, Rect &content) const {
        const float k = ui.progress(browser_.tab_since, pace::glide);
        content.x += (1 - k) * 14 * static_cast<float>(browser_.tab_direction);
        return k;
    }

    float Pages::special_hue(Page page) {
        switch (page) {
            case Page::liked:
                return 0.96f;
            case Page::recent:
                return 0.56f;
            case Page::pinned:
                return 0.44f;
            case Page::cloud:
                return 0.61f;
            default:
                return 0.98f;
        }
    }

    std::string_view Pages::resolve_cover(uint32_t px, std::initializer_list<std::string_view> primary, std::span<const Track> tracks) {
        std::inplace_vector<std::string_view, 10> failed;
        auto try_url = [&](std::string_view url) -> bool {
            if (url.empty() || std::ranges::contains(failed, url)) {
                return false;
            }
            if (!images_.get(url, px).failed) {
                return true;
            }
            if (failed.size() < failed.capacity()) {
                failed.push_back(url);
            }
            return false;
        };
        for (std::string_view url : primary) {
            if (try_url(url)) {
                return url;
            }
        }
        for (const auto &track : tracks) {
            if (try_url(track.cover)) {
                return track.cover;
            }
            if (failed.size() == failed.capacity()) {
                break;
            }
        }
        return {};
    }

    float Pages::hue(ui::Ui &ui) {
        const auto &route = browser_.route();
        if (route.page == Page::daily || route.page == Page::radar) {
            return route.page == Page::daily ? 0.98f : 0.78f;
        }
        if (route.page == Page::recent || route.page == Page::pinned || route.page == Page::cloud) {
            return special_hue(route.page);
        }
        if (route.page == Page::liked) {
            const auto *playlist = route.list ? route.list->playlist.get() : nullptr;
            const auto tracks = route.list ? std::span<const Track>(route.list->tracks) : std::span<const Track>{};
            const uint32_t px = static_cast<uint32_t>(Images::tier(148.f * ui.painter().scale()));
            const std::string_view url = resolve_cover(px, {playlist ? std::string_view(playlist->cover) : std::string_view{}, shelf().liked.cover}, tracks);
            if (url.empty()) {
                return special_hue(Page::liked);
            }
            const float h = cover_hue(url, 148 * ui.painter().scale());
            return h >= 0 ? h : special_hue(Page::liked);
        }
        if (route.page == Page::fm) {
            const auto &lib = shelf();
            if (!lib.radio.empty()) {
                const auto i = static_cast<size_t>(std::clamp(lib.radio_pos, 0, static_cast<int>(lib.radio.size()) - 1));
                return cover_hue(lib.radio[i].cover, 280 * ui.painter().scale());
            }
            return -1;
        }
        if (route.page == Page::playlist || route.page == Page::local_playlist || route.page == Page::album || route.page == Page::artist) {
            std::string_view url;
            if (route.page == Page::artist) {
                url = route.artist && route.artist->info && !route.artist->info->avatar.empty() ? std::string_view(route.artist->info->avatar) : std::string_view(route.card.cover);
            } else {
                const auto tracks = route.list ? std::span<const Track>(route.list->tracks) : std::span<const Track>{};
                const uint32_t px = static_cast<uint32_t>(Images::tier(148.f * ui.painter().scale()));
                url = resolve_cover(px, {route.card.cover}, tracks);
            }
            return url.empty() ? -1 : cover_hue(url, 148 * ui.painter().scale());
        }
        return -1;
    }

    float Pages::wash_scale(ui::Ui &ui) const {
        const Page page = browser_.route().page;
        if (page == Page::playlist || page == Page::local_playlist || page == Page::album) {
            return 1.f - smooth01(ui.scroll_offset(scroll_id(ui, "tracks")) / 180.f);
        }
        if (page == Page::artist) {
            return 1.f - smooth01(ui.scroll_offset(scroll_id(ui, "artist")) / 180.f);
        }
        return 1.f;
    }

    Pages::CoverMorph Pages::resolve_cover_morph(ui::Ui &ui, Page page, Rect cov, float dest_radius) const {
        CoverMorph m{.rect = cov, .radius = dest_radius};
        if (page != Page::playlist && page != Page::local_playlist && page != Page::album && page != Page::artist) {
            return m;
        }
        const auto &orig = browser_.cover_origin();
        if (orig.serial != browser_.route().serial || orig.w <= 0.f || (ui.now - orig.at) > 0.5) {
            return m;
        }
        m.active = true;
        m.k = ui.progress(orig.at, 280.f, ease::emphasized);
        // Shell::page already fades the entering sheet; keep header settle subtle without double-zeroing early frames.
        m.text_in = ui.progress(orig.at, 240.f, ease::emphasized);
        m.act_in = ui.progress(orig.at + 0.012, 240.f, ease::emphasized);
        if (m.k < 1.f) {
            const Rect from{orig.x, orig.y, orig.w, orig.h};
            const Rect settled{cov.x - shell_.page_dx(), cov.y, cov.w, cov.h};
            m.rect = mix(from, settled, m.k);
            const float from_r = orig.round ? from.w * 0.5f : ui.theme().radius;
            m.radius = std::lerp(from_r, dest_radius, m.k);
        }
        return m;
    }

    void Pages::draw_detail_sticky_bar(ui::Ui &ui, Rect r, Rect frame, Rect scroll_clip, float pinned, std::string_view art_url, bool round_art, std::string_view placeholder,
                                       std::string_view title, TrackView tracks) {
        if (pinned <= 0.01f) {
            return;
        }
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const float corner = t.radius_sheet();
        ui.push_clip({scroll_clip.x, scroll_clip.y, scroll_clip.w, sticky_bar_h});
        p.rect({scroll_clip.x, scroll_clip.y, scroll_clip.w, std::max(sticky_bar_h, corner * 2.f)}, t.surface.with_alpha(pinned), {corner, corner, 0, 0});
        {
            Fade f(p, pinned);
            ui::Enabled live(ui, pinned >= 0.5f, 1.f);
            const float dy = (1.f - pinned) * 6.f;
            const Rect mini_cov{frame.x, r.y + (sticky_bar_h - 28.f) * 0.5f + dy, 28.f, 28.f};
            cover(ui, mini_cov, art_url, round_art ? 14.f : std::min(6.f, t.radius_s()), placeholder);
            float right = frame.right();
            if (!tracks.empty()) {
                const Rect play_r{right - 30.f, r.y + (sticky_bar_h - 30.f) * 0.5f + dy, 30.f, 30.f};
                const ui::Id play_id = ui.id("sticky-play");
                if (play_morph_button(ui, play_id, play_r, false, 13.f, true)) {
                    playback_.play_all(tracks.copy(), false);
                }
                if (ui.hovering(play_r) && !ui.input().left_down) {
                    ui.tooltip(play_id, play_r, lyren::tr("Play all"));
                }
                right = play_r.x - 12.f;
            }
            const float tx = mini_cov.right() + 10.f;
            ui.label({tx, r.y + dy, std::max(0.f, right - tx), sticky_bar_h}, title, t.style(type::heading, t.text, text::semibold));
        }
        ui.pop_clip();
        const float x0 = std::lerp(frame.x, scroll_clip.x, pinned);
        const float x1 = std::lerp(frame.right(), scroll_clip.right(), pinned);
        p.rect({x0, r.y + sticky_bar_h - 1.f, std::max(0.f, x1 - x0), 1.f}, t.line(pinned));
    }

    void Pages::capture_grid_card(ui::Ui &ui, Rect grid_r, ui::Id id, std::span<const Card> cards, int index, bool round) {
        if (index < 0 || static_cast<size_t>(index) >= cards.size()) {
            last_card_cov_ = {};
            return;
        }
        const auto idx = static_cast<size_t>(index);
        const float min_w = round ? CardGrid::round_min_w : CardGrid::min_w;
        const auto ucols = static_cast<size_t>(CardGrid::columns(grid_r.w, min_w));
        const float count = ui.spring_value(ui::sub_id(id, 0xc0), static_cast<float>(ucols));
        const float cw = (grid_r.w + CardGrid::gap) / count - CardGrid::gap;
        const float ch = cw + CardGrid::caption;
        ui.push_id(id);
        const ui::Id base = item_id(ui, cards[idx]);
        uint64_t occ = 0;
        for (size_t k = 0; k < idx; ++k) {
            if (item_id(ui, cards[k]) == base) {
                ++occ;
            }
        }
        const ui::Id item = occ == 0 ? base : ui::sub_id(base, occ);
        ui.pop_id();
        const float col = ui.spring_value(ui::sub_id(item, 0xc0), static_cast<float>(idx % ucols));
        const float row = ui.spring_value(ui::sub_id(item, 0xc1), static_cast<float>(idx / ucols));
        last_card_cov_ = {grid_r.x + col * (cw + CardGrid::gap), grid_r.y + row * (ch + CardGrid::gap), cw, cw};
        last_card_round_ = round;
    }

    void Pages::open_captured_card(const Card &card) {
        const Rect cov = std::exchange(last_card_cov_, Rect{});
        if (cov.w > 0.f) {
            browser_.open_card(card, cov.x, cov.y, cov.w, cov.h, last_card_round_);
        } else {
            browser_.open(card);
        }
    }

    bool Pages::is_card_loading(const Card &card) const {
        if (!card_loading_) {
            return false;
        }
        const auto &p = *card_loading_;
        return p.source == card.source && p.instance == card.instance && p.kind == card.kind && p.id == card.id && playback_.queue_version() == p.queue_version &&
               library_.shelf(card.source, card.instance).account_gen == p.account_gen;
    }

    void Pages::play_card(const Card &card) {
        if (LocalPlaylists::is_local_playlist(card)) {
            auto tracks = local_playlists_.tracks(card.id);
            if (!tracks.empty()) {
                playback_.play_all(std::move(tracks), false);
            } else {
                env_.notify(std::string(lyren::tr("No songs here yet")), "music");
            }
            return;
        }
        if (card.kind != CardKind::playlist && card.kind != CardKind::album) {
            open_captured_card(card);
            return;
        }
        const Page target = card.kind == CardKind::album ? Page::album : Page::playlist;
        auto list = browser_.cached_list(card, target, true);
        if (!list) {
            return;
        }
        if (list->loaded && !list->stale && !list->tracks.empty()) {
            card_loading_.reset();
            playback_.play_all(list->tracks, false);
            return;
        }
        const uint64_t gen = ++card_play_gen_;
        const uint64_t qv = playback_.queue_version();
        const uint64_t agen = library_.shelf(card.source, card.instance).account_gen;
        card_loading_ = CardPending{card.source, card.instance, card.kind, card.id, qv, agen};
        env_.redraw();
        spawn([](Pages *self, std::weak_ptr<LoopGate> gate, std::shared_ptr<Browser::TrackList> list, Page page, Card c, uint64_t gen, uint64_t qv, uint64_t agen) -> Task<void> {
            co_await self->browser_.load_list(list, page, c, false, false);
            if (gate.expired() || gen != self->card_play_gen_) {
                co_return;
            }
            self->card_loading_.reset();
            if (qv != self->playback_.queue_version() || agen != self->library_.shelf(c.source, c.instance).account_gen) {
                self->env_.redraw();
                co_return;
            }
            if (!list->tracks.empty()) {
                self->playback_.play_all(list->tracks, false);
            } else if (!list->error.empty()) {
                self->env_.notify(lyren::trf("Playback failed: {}", lyren::tr(list->error)), "triangle-alert", true);
            } else {
                self->env_.notify(std::string(lyren::tr("No songs here yet")), "music");
            }
        }(this, cache_gate_, std::move(list), target, card, gen, qv, agen));
    }

    void Pages::open_grid_card(ui::Ui &ui, Rect grid_r, ui::Id id, std::span<const Card> cards, int index, bool round, bool play) {
        if (index >= 0 && static_cast<size_t>(index) < cards.size()) {
            if (play) {
                play_card(cards[static_cast<size_t>(index)]);
                return;
            }
            capture_grid_card(ui, grid_r, id, cards, index, round);
            open_captured_card(cards[static_cast<size_t>(index)]);
        }
    }

    int Pages::grid_view(ui::Ui &ui, Rect r, ui::Id id, const std::vector<Card> &cards, bool round, double since, bool loading, bool &near_end, bool *play_clicked) {
        const Rect inner = r.inset(12, 0);
        const CardGrid g(ui, id, inner.w, round ? CardGrid::round_min_w : CardGrid::min_w);
        const float h = 12 + g.height(cards.size()) + (loading ? 64 : 20);
        const float off = ui.begin_scroll(id, r, h);
        const Rect grid_r{inner.x, r.y + 12 - off, inner.w, 0};
        const int i = card_grid(ui, grid_r, id, cards, round, since, play_clicked);
        if (i >= 0 && !(play_clicked && *play_clicked)) {
            capture_grid_card(ui, grid_r, id, cards, i, round);
        }
        near_end = r.y + h - off < r.bottom() + 400;
        if (loading) {
            ui.spinner(ui::center({inner.x, r.y + h - off - 64, inner.w, 64}, 20, 20), ui.theme().text_dim, 2);
        }
        ui.end_scroll();
        return i;
    }

    void Pages::release_cache(Page active) {
        if (active != Page::stats) {
            stats_.cache = {};
            stats_.tracks.clear();
            stats_.tracks.shrink_to_fit();
            stats_.cached_range = -1;
        }
        if (active != Page::local_playlist) {
            local_st_.pl_tracks.clear();
            local_st_.pl_tracks.shrink_to_fit();
            local_st_.pl_id.clear();
            local_st_.pl_serial = 0;
        }
    }

    void Pages::draw(ui::Ui &ui, Rect r) {
        auto &route = browser_.route();
        switch (route.page) {
            case Page::local:
                return local_page(ui, r);
            case Page::recommend:
                return recommend_page(ui, r);
            case Page::toplist:
                return toplist_page(ui, r);
            case Page::square:
                return square_page(ui, r);
            case Page::fm:
                return fm_page(ui, r);
            case Page::releases:
                return releases_page(ui, r);
            case Page::collection:
                return collection_page(ui, r);
            case Page::dislikes:
                return dislikes_page(ui, r);
            case Page::stats:
                return stats_page(ui, r);
            case Page::search:
                return search_page(ui, r);
            case Page::artist:
                if (route.artist) {
                    return artist_page(ui, r);
                }
                page_status(ui, r, true, "", false);
                return;
            default:
                break;
        }
        if (route.page == Page::local_playlist) {
            const uint64_t serial = env_.store ? env_.store->playlists_serial() : 0;
            if (local_st_.pl_id != route.card.id || local_st_.pl_serial != serial) {
                local_st_.pl_id = route.card.id;
                local_st_.pl_serial = serial;
                local_st_.pl_tracks = local_playlists_.tracks(route.card.id);
                if (auto fresh = local_playlists_.card(route.card.id)) {
                    route.card = std::move(*fresh);
                }
            }
            return list_page(ui, r, local_st_.pl_tracks, false, "", browser_.entered, serial);
        }
        if (route.page == Page::pinned) {
            return list_page(ui, r, pins_.tracks(), false, "", browser_.entered, env_.store ? env_.store->pins_serial() : 0);
        }
        // What played on this device is at hand; cloud recent plays live on the platform shelf.
        if (route.page == Page::recent) {
            if (shelf().recent_tab == 0 || !signed_in()) {
                const auto &played = playback_.history(browser_.active(), browser_.active_key().instance);
                return list_page(ui, r, played, false, "", std::max(browser_.entered, browser_.tab_since), playback_.recent_version());
            }
            const auto &recent = shelf().recent_plays;
            return list_page(ui, r, recent.tracks, recent.loading, recent.error, std::max(recent.since, browser_.tab_since), recent.version);
        }
        // No list yet: the account is still loading, or the page waits for a login.
        if (!route.list) {
            static const std::vector<Track> none;
            const std::string_view failed = route.page == Page::liked ? shelf().error : std::string_view{};
            return list_page(ui, r, none, failed.empty(), failed, browser_.tab_since, 0);
        }
        Browser::TrackList &list = *route.list;
        list_page(ui, r, list.tracks, list.loading, list.error, std::max(list.since, browser_.tab_since), list.version);
    }

    void Pages::categories_modal(ui::Ui &ui, Rect r) {
        auto &lib = shelf();
        auto &p = ui.painter();
        const auto &t = ui.theme();
        ui.resize_modal(std::min(680.f, ui.width - 40), std::min(620.f, ui.height - 40));
        dialog_title(ui, r, lyren::tr("All categories"));
        const Rect viewport{r.x, r.y + 46, r.w, r.h - 46};
        const Category *picked = nullptr;
        auto layout = [&](float y, bool draw) {
            const Rect clip = ui.clip();
            bool first_group = true;
            for (const auto &[heading, categories] : lib.categories.groups) {
                if (!first_group && draw && y - 14 >= clip.y && y - 14 <= clip.bottom()) {
                    p.rect({r.x, y - 14, r.w - 8, 1}, t.line());
                }
                first_group = false;
                if (draw && y + 22 >= clip.y && y <= clip.bottom()) {
                    ui.label({r.x, y, r.w, 22}, heading, t.style(type::label, t.text_dim, text::semibold));
                }
                y += 30;
                float x = r.x;
                for (const auto &category : categories) {
                    const float w = std::min(ui.chip_width(category.name), r.w - 8);
                    if (x + w > r.right() - 8) {
                        x = r.x;
                        y += 38;
                    }
                    if (draw && y + 30 >= clip.y && y <= clip.bottom()) {
                        if (ui.chip(ui.id(category.id), {x, y, w, 30}, category.name, category.id == lib.category.id)) {
                            picked = &category;
                        }
                    }
                    x += w + 8;
                }
                y += 56;
            }
            return y;
        };
        ui.push_id(ui.id("all-categories"));
        const float offset = ui.begin_scroll(ui.id("scroll"), viewport, layout(0, false));
        layout(viewport.y - offset, true);
        ui.end_scroll();
        ui.pop_id();
        if (picked) {
            library_.set_category(browser_.active_key(), *picked);
            ui.close_modal();
        }
    }

} // namespace lyren
