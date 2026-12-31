#include "app/model/browser.hpp"

#include <algorithm>
#include <format>
#include <unordered_map>

#include "app/model/local_playlists.hpp"
#include "core/i18n.hpp"
#include "core/time.hpp"
#include "local/local.hpp"

namespace lyren {

    namespace {
        bool can_search(const Env &env, const SourceKey &k) {
            return k.source == Source::local ? env.local != nullptr : env.providers.contains(k.source, k.instance);
        }

        bool search_tab_ok(const Env &env, const SourceKey &k, int tab) {
            if (tab < 0 || tab >= 5) {
                return false;
            }
            return k.source == Source::local ? tab < 3 : env.provider(k.source, k.instance).capabilities.search[static_cast<size_t>(tab)];
        }
    } // namespace

    std::vector<Track> Browser::Selection::of(TrackView tracks) const {
        std::vector<Track> picked;
        picked.reserve(chosen.size());
        for (const auto &track : tracks.rows()) {
            if (contains(track)) {
                picked.push_back(track);
            }
        }
        return picked;
    }

    Browser::Browser(Env &env, Library &library, Social &social, Source active, std::string instance)
    : env_(env),
      library_(library),
      social_(social),
      active_{active, std::move(instance)} {
        if (!env_.providers.contains(active_.source, active_.instance) && !env_.providers.empty()) {
            const auto &first = env_.providers.entries().front();
            active_ = {first.source, first.instance};
        }
        route_.card.source = active_.source;
        route_.card.instance = active_.instance;
        route_.serial = ++serial_;
        refresh_clock();
        library.subscribe([this](const Library::Event &event) {
            on_library(event);
        });
    }

    Browser::~Browser() {
        env_.loop.cancel(suggest_timer_);
    }

    void Browser::refresh_clock() {
        const auto local = local_calendar();
        const auto midnight = std::chrono::local_days(local.date);
        // Daily mixes roll over at 00:00 (QQ) and 06:00 (NetEase) local time.
        const auto previous = std::exchange(daily_slot_, midnight + (local.time < 6h ? 0h : 6h));
        if (previous && daily_slot_ != previous) {
            for (const auto &entry : env_.providers.entries()) {
                if (!entry.provider) {
                    continue;
                }
                if (auto it = built_in_lists_.find(source_view(entry)); it != built_in_lists_.end()) {
                    if (auto &daily = it->second[static_cast<size_t>(page_meta(Page::daily).built_in_slot)]) {
                        daily->stale = true;
                    }
                }
                if (env_.signed_in(entry.source, entry.instance) && entry.provider->features.daily.playlists) {
                    const SourceKey ek{entry.source, entry.instance};
                    spawn(library_.load_daily_lists(ek, ek == active_));
                }
            }
        }
    }

    void Browser::trim_history(std::vector<Route> &stack) {
        if (stack.size() > 50) {
            stack.erase(stack.begin());
        }
        // Older visits release strong references so history never pins evicted caches; revisiting re-binds from cache or reloads.
        if (stack.size() > 8) {
            Route &old = stack[stack.size() - 9];
            old.list.reset();
            old.artist.reset();
            old.profile.reset();
            if (old.search) {
                if (old.search.use_count() == 1) {
                    old.search->results = {};
                } else {
                    old.search = std::make_shared<Search>(Search{.query = old.search->query, .tab = old.search->tab, .serial = old.search->serial, .source = old.search->source});
                }
            }
        }
    }

    const Browser::TrackList *Browser::peek_built_in(Page page, const SourceKey &source) const {
        const int slot = page_meta(page).built_in_slot;
        if (slot < 0) {
            return nullptr;
        }
        if (auto it = built_in_lists_.find(source_view(source)); it != built_in_lists_.end()) {
            return it->second[static_cast<size_t>(slot)].get();
        }
        return nullptr;
    }

    std::shared_ptr<Browser::TrackList> Browser::built_in(Page page, const SourceKey &source, bool create) {
        return cached_list({.source = source.source, .instance = source.instance}, page, create);
    }

    std::shared_ptr<Browser::TrackList> Browser::cached_list(const Card &card, Page page, bool create) {
        if (const int slot = page_meta(page).built_in_slot; slot >= 0) {
            auto &entry = built_in_lists_[source_view(card)][static_cast<size_t>(slot)];
            if (!entry && create) {
                entry = std::make_shared<TrackList>();
            }
            return entry;
        }
        if (page != Page::playlist && page != Page::album && page != Page::similar) {
            return {};
        }
        const auto sid = source_id(card.source, card.instance);
        if (auto *found = list_cache_.find([&](const CachedList &entry) {
                return entry.source == sid && entry.page == page && entry.id == card.id;
            })) {
            return found->list;
        }
        if (!create) {
            return {};
        }
        auto list = std::make_shared<TrackList>();
        list_cache_.push({.source = sid, .page = page, .id = card.id, .list = list});
        return list;
    }

    std::shared_ptr<Browser::Artist> Browser::cached_artist(const Card &card) {
        const auto sid = source_id(card.source, card.instance);
        if (auto *found = artist_cache_.find([&](const CachedArtist &entry) {
                return entry.source == sid && entry.id == card.id;
            })) {
            return found->artist;
        }
        auto artist = std::make_shared<Artist>();
        artist_cache_.push({.source = sid, .id = card.id, .artist = artist});
        return artist;
    }

    template <class F>
    void Browser::each_route(F &&visit) {
        visit(route_);
        for (auto &route : history_) {
            visit(route);
        }
        for (auto &route : forward_) {
            visit(route);
        }
    }

    bool Browser::supports(Page page, Source source, std::string_view instance) const {
        if (page == Page::local) {
            return env_.local != nullptr;
        }
        const auto &p = env_.provider(source, instance);
        switch (page) {
            case Page::toplist:
                return p.capabilities.toplists;
            case Page::square:
                return p.capabilities.square;
            case Page::fm:
                return p.capabilities.radio;
            case Page::liked:
                return p.capabilities.likes;
            case Page::collection:
                return p.capabilities.collect_albums || p.capabilities.follow_artists;
            case Page::releases:
                return !p.release_categories[0].empty() || !p.release_categories[1].empty();
            case Page::daily:
                return bool(p.features.daily.songs);
            case Page::radar:
                return bool(p.features.radar);
            case Page::cloud:
                return bool(p.features.cloud);
            case Page::dislikes:
                return bool(p.features.exclusions.list);
            default:
                return true;
        }
    }

    bool Browser::needs_login(Page page) {
        return page_meta(page).needs_login;
    }

    void Browser::open(Page page) {
        open(page, {.source = active_.source, .instance = active_.instance});
    }

    void Browser::open(Page page, const Card &card) {
        // Opening the account's own liked playlist card goes straight to the dedicated Liked songs page.
        if (page == Page::playlist && !card.id.empty() && card.id == library_.shelf(card.source, card.instance).liked.id) {
            return open(Page::liked, {.source = card.source, .instance = card.instance});
        }
        if (route_.page == page && same(route_.card, card) && page != Page::search) {
            // Already there, which still counts as going there: whatever covers the page steps aside.
            ++navigations_;
            return env_.redraw();
        }
        forward_.clear();
        history_.push_back(route_);
        trim_history(history_);
        Card target = card;
        if (page == Page::playlist) {
            const auto &playlists = library_.shelf(card.source, card.instance).playlists;
            if (std::ranges::any_of(playlists, [&](const Card &mine) {
                    return same(mine, card) && mine.owned;
                })) {
                target.owned = true;
            }
        }
        enter({.page = page, .card = std::move(target)}, 1);
    }

    void Browser::open(const Card &card) {
        if (LocalPlaylists::is_local_playlist(card)) {
            return open(Page::local_playlist, card);
        }
        if (card.kind == CardKind::user) {
            return open_profile(card.source, card.id, card.title, card.cover);
        }
        open(card.kind == CardKind::album ? Page::album : card.kind == CardKind::artist ? Page::artist : Page::playlist, card);
    }

    void Browser::open_card(const Card &card, float x, float y, float w, float h, bool round) {
        pending_origin_ = CoverOrigin{.x = x, .y = y, .w = w, .h = h, .round = round};
        open(card);
        pending_origin_.reset();
    }

    void Browser::open_profile(Source source, std::string id, std::string name, std::string avatar) {
        if (id.empty() || !env_.provider(source).capabilities.profiles) {
            return;
        }
        Card card{.kind = CardKind::user, .source = source, .id = std::move(id), .title = std::move(name), .cover = std::move(avatar)};
        card.owned = library_.own(card);
        open(Page::profile, card);
    }

    bool Browser::open_own_profile() {
        return open_own_profile(active_);
    }

    bool Browser::open_own_profile(SourceKey source) {
        const auto &account = library_.shelf(source).account;
        if (!account) {
            return false;
        }
        open(Page::profile, {.kind = CardKind::user,
                             .source = source.source,
                             .instance = std::move(source.instance),
                             .id = account->id,
                             .title = account->name,
                             .cover = account->avatar,
                             .owned = true});
        return true;
    }

    bool Browser::back() {
        if (history_.empty()) {
            return false;
        }
        pending_origin_.reset();
        forward_.push_back(route_);
        trim_history(forward_);
        Route route = std::move(history_.back());
        history_.pop_back();
        enter(std::move(route), -1, true);
        return true;
    }

    bool Browser::forward() {
        if (forward_.empty()) {
            return false;
        }
        pending_origin_.reset();
        history_.push_back(route_);
        trim_history(history_);
        Route route = std::move(forward_.back());
        forward_.pop_back();
        enter(std::move(route), 1, true);
        return true;
    }

    void Browser::enter(Route route, int from, bool history_step) {
        refresh_clock();
        if (route_.list && !route_.list->saving_order) {
            route_.list->ordering = false;
        }
        route_ = std::move(route);
        if (!route_.serial) {
            route_.serial = ++serial_;
        }
        const SourceKey target{route_.card.source, route_.card.instance};
        const bool platform_changed = !is_resident_page(route_.page) && active_ != target && env_.providers.contains(target.source, target.instance);
        if (platform_changed) {
            active_ = target;
            if (on_change) {
                on_change();
            }
        }
        if (route_.page == Page::search && route_.search) {
            query = route_.search->query;
            if (!can_search(env_, route_.search->source)) {
                route_.search->source = active_;
            }
            if (!search_tab_ok(env_, route_.search->source, route_.search->tab)) {
                route_.search->tab = 0;
            }
        }
        entered = env_.now();
        direction = from;
        peer_switch = !history_step && is_peer_page(route_.page);
        const auto origin = std::exchange(pending_origin_, std::nullopt);
        if (!history_step && origin && origin->w > 0 &&
            (route_.page == Page::playlist || route_.page == Page::local_playlist || route_.page == Page::album || route_.page == Page::artist)) {
            cover_origin_ = *origin;
            cover_origin_.at = entered;
            cover_origin_.serial = route_.serial;
        } else {
            cover_origin_ = {};
        }
        ++navigations_;
        reset_selection();
        if (const auto meta = page_meta(route_.page); !meta.title.empty()) {
            route_.card = {.source = active_.source, .instance = active_.instance, .title = std::string(meta.title), .subtitle = std::string(meta.subtitle)};
        }
        if (needs_login(route_.page) && !env_.signed_in(active_.source, active_.instance)) {
            route_.list.reset();
        }
        ensure();
        if (platform_changed) {
            warm(active_);
        }
        env_.redraw();
    }

    void Browser::on_source_removed(const SourceKey &removed) {
        const std::string sid = removed.id();
        warm_tasks_.erase(source_view(removed));
        built_in_lists_.erase(source_view(removed));
        list_cache_.erase_if([&](const CachedList &entry) {
            return entry.source == sid;
        });
        artist_cache_.erase_if([&](const CachedArtist &entry) {
            return entry.source == sid;
        });
        auto matches = [&](const Route &r) {
            return r.card.source == removed.source && r.card.instance == removed.instance;
        };
        std::erase_if(history_, matches);
        std::erase_if(forward_, matches);
        each_route([&](Route &r) {
            if (r.search) {
                r.search->results.erase(source_view(removed));
                if (r.search->source == removed && !env_.providers.empty()) {
                    const auto &first = env_.providers.entries().front();
                    r.search->source = {first.source, first.instance};
                }
            }
        });
        if (active_ == removed || matches(route_)) {
            if (!env_.providers.empty()) {
                const auto &first = env_.providers.entries().front();
                const SourceKey fallback{first.source, first.instance};
                active_ = fallback;
                enter({.page = Page::recommend, .card = {.source = fallback.source, .instance = fallback.instance}}, -1, true);
                if (on_change) {
                    on_change();
                }
            }
        }
        env_.redraw();
    }

    void Browser::on_local_changed() {
        const std::string sid = source_id(Source::local);
        list_cache_.erase_if([&](const CachedList &entry) {
            return entry.source == sid;
        });
        artist_cache_.erase_if([&](const CachedArtist &entry) {
            return entry.source == sid;
        });
        each_route([&](Route &r) {
            if (r.card.source == Source::local) {
                r.list.reset();
                r.artist.reset();
            }
            if (r.search) {
                r.search->results.erase(std::pair{Source::local, std::string_view{}});
            }
        });
        const bool on_local_detail = (route_.card.source == Source::local && (route_.page == Page::album || route_.page == Page::artist)) ||
                                     (route_.page == Page::search && route_.search && route_.search->source.source == Source::local);
        if (on_local_detail) {
            ensure();
        }
        env_.redraw();
    }

    void Browser::switch_platform(Source source, std::string instance) {
        const SourceKey target{source, std::move(instance)};
        if (!env_.providers.contains(target.source, target.instance)) {
            return;
        }
        if (target == active_) {
            if (route_.page == Page::search && route_.search && route_.search->source != active_) {
                switch_search_source(active_.source, active_.instance);
            }
            return;
        }
        // Search keeps each platform's cached results and scroll positions; resident pages stay open across platform switches.
        if (route_.page == Page::search || is_resident_page(route_.page)) {
            const int dir = target.source > active_.source ? 1 : -1;
            active_ = target;
            if (route_.page != Page::local_playlist) {
                route_.card.source = active_.source;
                route_.card.instance = active_.instance;
            }
            if (route_.search) {
                route_.search->source = active_;
                if (!env_.provider(active_.source, active_.instance).capabilities.search[static_cast<size_t>(route_.search->tab)]) {
                    route_.search->tab = 0;
                }
                tab_direction = dir;
                tab_since = env_.now();
                reset_selection();
            }
            ++navigations_;
            ensure();
            warm(active_);
            if (on_change) {
                on_change();
            }
            return env_.redraw();
        }
        Page page = route_.page;
        if (page == Page::profile && route_.card.owned && open_own_profile(target)) {
            return;
        }
        if (page == Page::playlist || page == Page::album || page == Page::artist || page == Page::similar || page == Page::profile ||
            !supports(page, target.source, target.instance)) {
            page = Page::recommend;
        }
        open(page, {.source = target.source, .instance = target.instance});
    }

    static void apply_playlist(Card &card, const PlaylistInfo &info) {
        if (!info.title.empty()) {
            card.title = info.title;
        }
        if (!info.cover.empty()) {
            card.cover = info.cover;
        }
        if (!info.creator.empty()) {
            card.subtitle = info.creator;
        }
        if (info.count >= 0) {
            card.count = info.count;
            card.count_kind = Card::Count::songs;
        }
        if (!card.owned) {
            card.collectable = info.collectable.value_or(card.collectable);
        } else if (info.hidden) {
            card.hidden = info.hidden;
        }
        card.commentable = info.commentable.value_or(card.commentable);
    }

    static void apply_album(Card &card, const AlbumInfo &info) {
        if (!info.id.empty()) {
            card.id = info.id;
        }
        if (!info.title.empty()) {
            card.title = info.title;
        }
        if (!info.cover.empty()) {
            card.cover = info.cover;
        }
        if (!info.artist.empty()) {
            card.subtitle = info.artist;
        }
        if (!info.tracks.empty()) {
            card.count = static_cast<int>(info.tracks.size());
            card.count_kind = Card::Count::songs;
        }
    }

    void Browser::ensure() {
        const Page page = route_.page;
        auto &lib = shelf();
        const bool signed_in = env_.signed_in(active_.source, active_.instance);
        if (page == Page::search && route_.search) {
            if (!results(route_.search->tab).loaded) {
                load_results(route_.search->tab);
            }
        }
        if (page == Page::recent && lib.recent_tab == 1 && signed_in) {
            library_.ensure_recent_plays(active_);
        }
        const auto meta = page_meta(page);
        // The liked songs wait for the account's playlists, which name the list behind them.
        if (meta.listed && !(meta.needs_login && !signed_in) && !(page == Page::liked && !lib.playlists_loaded)) {
            if (!route_.list) {
                route_.list = cached_list(route_.card, page, true);
            }
            const auto &list = route_.list;
            if (page == Page::playlist && list && list->playlist) {
                apply_playlist(route_.card, *list->playlist);
            } else if (page == Page::album && list && list->loaded) {
                apply_album(route_.card, list->album);
            }
            if (list && !list->busy()) {
                const bool empty_error = !list->error.empty() && list->tracks.empty();
                const bool swr_page = page == Page::liked || page == Page::cloud || page == Page::playlist;
                const double now = env_.now();
                const bool expired = swr_page && list->loaded && now - list->fetched_at >= 300.0;
                const bool daily_rolled = page == Page::daily && list->loaded && list->daily_slot && list->daily_slot != daily_slot_;
                const bool missing_details = (page == Page::playlist || (page == Page::liked && !lib.liked.id.empty())) && !list->playlist;
                const bool busy_write =
                    page == Page::playlist && (list->ordering || list->saving_order || library_.writing({route_.card.source, route_.card.instance}, route_.card.id));
                if (!list->loaded || empty_error) {
                    spawn(load_list(list, page, route_.card, false));
                } else if (!busy_write && (list->stale || expired || daily_rolled || missing_details) && now >= list->retry_at) {
                    spawn(load_list(list, page, route_.card, !list->tracks.empty()));
                }
            }
        }
        const SourceKey card_key{route_.card.source, route_.card.instance};
        if (page == Page::album && env_.signed_in(card_key) && env_.provider(card_key).capabilities.collect_albums) {
            library_.ensure_collection(card_key);
        }
        if (page == Page::artist) {
            if (env_.signed_in(card_key) && env_.provider(card_key).capabilities.follow_artists) {
                library_.ensure_collection(card_key);
            }
            if (!route_.artist) {
                route_.artist = cached_artist(route_.card);
            }
            if (auto &artist = route_.artist; !artist->loading) {
                if (!artist->info && (!artist->error.empty() || (!artist->songs.loaded && !artist->songs.loading))) {
                    spawn(load_artist(artist, route_.card));
                }
                const Listing &tab = artist->tab == 0 ? artist->songs : artist->tab == 1 ? artist->albums : artist->intro;
                const bool tab_empty = artist->tab == 2 ? artist->sections.empty() : tab.size() == 0;
                if (!tab.loading && tab_empty && !tab.error.empty()) {
                    load_artist_tab(artist->tab, true);
                }
            }
        }
        if (page == Page::profile && !(route_.card.owned && !signed_in)) {
            if (!route_.profile || (!route_.profile->loading && !route_.profile->info && !route_.profile->error.empty())) {
                route_.profile = social_.open(route_.card);
            } else if (route_.card.owned || library_.own(route_.card)) {
                library_.ensure_recent_plays(card_key);
                if (route_.profile->section == Social::Section::collection) {
                    library_.ensure_collection(card_key);
                }
            }
        }
        const bool catalog_ready = active_.source != Source::subsonic || signed_in;
        if (page == Page::recommend && catalog_ready && !lib.recommended.loaded && !lib.recommended.loading) {
            spawn(library_.load_recommended(active_));
        }
        if (page == Page::toplist && !lib.toplists.loaded && !lib.toplists.loading) {
            spawn(library_.load_toplists(active_));
        }
        if (page == Page::square && catalog_ready) {
            if (lib.categories.groups.empty() && !lib.categories_loading) {
                spawn(library_.load_categories(active_));
            }
            if (!lib.square.loaded) {
                library_.load_square(active_);
            }
        }
        if (page == Page::fm && lib.radio.empty() && !lib.radio_loading && signed_in) {
            spawn(library_.load_radio(active_));
        }
        if (page == Page::releases && catalog_ready && !lib.releases[static_cast<size_t>(lib.release_tab)].loaded) {
            library_.load_releases(active_);
        }
        if (page == Page::dislikes && signed_in) {
            const auto &list = lib.dislikes[static_cast<size_t>(lib.dislike_tab)];
            if (!list || (!list->loaded && !list->loading)) {
                spawn(library_.load_dislikes(active_, static_cast<DislikeKind>(lib.dislike_tab)));
            }
        }
        if (page == Page::collection && signed_in) {
            library_.ensure_collection(active_);
        }
    }

    void Browser::warm(SourceKey source) {
        if (source.source == Source::subsonic && !env_.signed_in(source)) {
            return;
        }
        auto &task = warm_tasks_[source_view(source)];
        if (task.done()) {
            task = warm_catalog(std::move(source));
            task.await_suspend({}).resume();
        }
    }

    Task<void> Browser::warm_catalog(SourceKey source) {
        // Visible work starts first; unvisited platforms must not fill the image budget at startup.
        co_await lyren::sleep{env_.loop, 200ms};
        if (source != active_ || !env_.providers.contains(source.source, source.instance)) {
            co_return;
        }
        auto &lib = library_.shelf(source);
        const auto &p = env_.provider(source);
        if (!lib.recommended.loaded && !lib.recommended.loading) {
            co_await library_.load_recommended(source, false);
        }
        if (source == active_ && env_.providers.contains(source.source, source.instance) && env_.signed_in(source) && supports(Page::daily, source.source, source.instance)) {
            const Card card{.source = source.source, .instance = source.instance};
            if (auto list = cached_list(card, Page::daily, true); !list->busy() && (!list->loaded || list->stale || (list->daily_slot && list->daily_slot != daily_slot_))) {
                const bool quiet = !list->tracks.empty();
                co_await load_list(std::move(list), Page::daily, card, quiet, false);
            }
        }
        if (source == active_ && env_.providers.contains(source.source, source.instance) && supports(Page::releases, source.source, source.instance) &&
            !lib.releases[static_cast<size_t>(lib.release_tab)].loaded) {
            library_.load_releases(source, false);
        }
        if (source == active_ && env_.providers.contains(source.source, source.instance) && env_.signed_in(source) && supports(Page::fm, source.source, source.instance) &&
            lib.radio.empty() && !lib.radio_loading) {
            co_await library_.load_radio(source, false);
        }
        if (source == active_ && env_.providers.contains(source.source, source.instance) && p.capabilities.toplists && !lib.toplists.loaded && !lib.toplists.loading) {
            co_await library_.load_toplists(source, false);
        }
        if (source == active_ && env_.providers.contains(source.source, source.instance) && p.capabilities.square) {
            if (!lib.square.loaded) {
                library_.load_square(source, false);
            }
            if (lib.categories.groups.empty() && !lib.categories_loading) {
                co_await library_.load_categories(source);
            }
        }
        if (source == active_ && env_.providers.contains(source.source, source.instance)) {
            library_.ensure_collection(source, false);
        }
    }

    void Browser::search() {
        if (route_.page == Page::search && route_.search) {
            const SourceKey sk = route_.search->source;
            start_search(sk, active_, std::string(query), 0);
            return;
        }
        if (route_.page == Page::local && env_.local) {
            start_search({Source::local}, active_, std::string(query), 0);
            return;
        }
        start_search(active_, active_, std::string(query), 0);
    }

    void Browser::search_on(Source source, std::string term, int tab) {
        const std::string inst = source == active_.source ? active_.instance : std::string{};
        const SourceKey target{source, inst};
        start_search(target, env_.providers.contains(target.source, target.instance) ? target : active_, std::move(term), tab);
    }

    void Browser::start_search(SourceKey search_src, SourceKey card_src, std::string term, int tab) {
        const std::string_view clean = trim(term);
        if (clean.empty()) {
            return;
        }
        query = std::string(clean);
        if (env_.store) {
            env_.store->record_search(query);
        }
        reset_selection();
        if (!can_search(env_, search_src)) {
            search_src = active_;
        }
        if (!env_.providers.contains(card_src.source, card_src.instance)) {
            card_src = active_;
        }
        const int safe_tab = search_tab_ok(env_, search_src, tab) ? tab : 0;
        if (route_.page == Page::search && route_.search && route_.search->query == query && route_.search->source == search_src && active_ == card_src) {
            route_.search->results.clear();
            route_.search->tab = safe_tab;
            route_.search->serial = ++search_gen_;
            ++navigations_;
            load_results(safe_tab);
            return env_.redraw();
        }
        forward_.clear();
        history_.push_back(route_);
        trim_history(history_);
        auto session = std::make_shared<Search>(Search{.query = query, .tab = safe_tab, .serial = ++search_gen_, .source = std::move(search_src)});
        enter({.page = Page::search, .card = {.source = card_src.source, .instance = std::move(card_src.instance)}, .search = std::move(session)}, 1);
    }

    void Browser::switch_search_source(Source source, std::string instance) {
        if (!route_.search) {
            return;
        }
        const SourceKey target{source, std::move(instance)};
        if (!can_search(env_, target) || route_.search->source == target) {
            return;
        }
        const auto &entries = env_.providers.entries();
        auto rank = [&](const SourceKey &k) {
            for (size_t i = 0; i < entries.size(); ++i) {
                if (entries[i].source == k.source && entries[i].instance == k.instance) {
                    return static_cast<int>(i);
                }
            }
            return k.source == Source::local ? static_cast<int>(entries.size()) : -1;
        };
        tab_direction = rank(target) >= rank(route_.search->source) ? 1 : -1;
        route_.search->source = target;
        if (!search_tab_ok(env_, target, route_.search->tab)) {
            route_.search->tab = 0;
        }
        reset_selection();
        tab_since = env_.now();
        ensure();
        env_.redraw();
    }

    void Browser::rebuild_suggestions(std::string_view input) {
        ++suggestions_serial_;
        suggestions_.clear();
        const std::string_view trimmed_input = trim(input);
        if (const auto link = parse_share_url(trimmed_input)) {
            suggestions_.push_back({
                .text = std::string(trimmed_input),
                .label = lyren::trf("Open {} link", lyren::tr(platform(link->source).name)),
                .is_link = true,
            });
            return;
        }
        StringHashSet seen;
        auto push = [&](std::string text, bool history) {
            const std::string_view trimmed = trim(text);
            if (trimmed.empty() || suggestions_.size() >= 8) {
                return;
            }
            if (!seen.insert(ascii_lower(trimmed)).second) {
                return;
            }
            suggestions_.push_back({.text = std::string(trimmed), .from_history = history});
        };
        if (env_.store) {
            for (auto &h : env_.store->search_history(input, 8)) {
                push(std::move(h.query), true);
            }
        }
        if (!trimmed_input.empty()) {
            for (const auto &s : remote_suggestions_) {
                push(s, false);
            }
        }
    }

    void Browser::update_suggestions(std::string_view input) {
        const uint64_t hist_serial = env_.store ? env_.store->search_serial() : 0;
        const bool text_changed = input != suggest_input_ || active_ != suggest_source_ || route_.page != suggest_page_;
        const bool history_changed = hist_serial != suggest_history_serial_;
        if (!text_changed && !history_changed) {
            return;
        }
        suggest_input_.assign(input);
        suggest_source_ = active_;
        suggest_page_ = route_.page;
        suggest_history_serial_ = hist_serial;
        if (text_changed) {
            remote_suggestions_.clear();
            env_.loop.cancel(suggest_timer_);
            suggest_timer_ = 0;
            const uint64_t gen = ++suggest_gen_;
            if (route_.page != Page::local) {
                if (const std::string_view trimmed = trim(input); !trimmed.empty() && !parse_share_url(trimmed)) {
                    suggest_timer_ = env_.loop.after(180ms, [this, gen, src = active_, q = std::string(trimmed)]() mutable {
                        suggest_timer_ = 0;
                        spawn(fetch_suggestions(gen, std::move(src), std::move(q)));
                    });
                }
            }
        }
        rebuild_suggestions(input);
    }

    Task<void> Browser::fetch_suggestions(uint64_t gen, SourceKey source, std::string q) {
        auto r = co_await env_.provider(source.source, source.instance).search_suggest(std::move(q));
        if (gen != suggest_gen_ || source != active_) {
            co_return;
        }
        if (r) {
            remote_suggestions_ = std::move(*r);
            rebuild_suggestions(suggest_input_);
            env_.redraw();
        }
    }

    void Browser::remove_search_history(std::string_view term) {
        if (!env_.store) {
            return;
        }
        env_.store->remove_search(term);
        suggest_history_serial_ = env_.store->search_serial();
        rebuild_suggestions(suggest_input_);
        env_.redraw();
    }

    void Browser::clear_search_history() {
        if (!env_.store) {
            return;
        }
        env_.store->clear_search_history();
        suggest_history_serial_ = env_.store->search_serial();
        rebuild_suggestions(suggest_input_);
        env_.redraw();
    }

    void Browser::open_mention(Source source, std::string name) {
        std::string_view sv = trim(name);
        if (sv.starts_with('@')) {
            sv.remove_prefix(1);
        }
        sv = trim(sv);
        if (sv.empty()) {
            return;
        }
        std::string clean(sv);
        const auto &caps = env_.provider(source).capabilities;
        if (caps.profiles && caps.supports_search(SearchKind::users)) {
            spawn(resolve_mention(++mention_gen_, source, std::move(clean)));
            return;
        }
        search_on(source, std::move(clean), 0);
    }

    Task<void> Browser::resolve_mention(uint64_t gen, Source source, std::string name) {
        const uint64_t nav = navigations_;
        auto r = co_await env_.provider(source).search(name, SearchKind::users, 0, 10);
        if (gen != mention_gen_ || nav != navigations_) {
            co_return;
        }
        if (r && !r->cards.empty()) {
            auto exact = std::ranges::find_if(r->cards, [&](const Card &c) {
                return c.kind == CardKind::user && std::ranges::equal(c.title, name, {}, ascii_fold, ascii_fold);
            });
            if (exact != r->cards.end()) {
                open_profile(source, exact->id, exact->title, exact->cover);
                co_return;
            }
            if (r->cards.size() == 1 && r->cards.front().kind == CardKind::user) {
                const auto &c = r->cards.front();
                open_profile(source, c.id, c.title, c.cover);
                co_return;
            }
        }
        search_on(source, std::move(name), static_cast<int>(SearchKind::users));
    }

    void Browser::load_results(int tab, bool retry) {
        if (!route_.search || route_.search->query.empty()) {
            return;
        }
        if (!can_search(env_, route_.search->source)) {
            route_.search->source = active_;
        }
        Listing &listing = results(tab);
        if (!listing.open(retry)) {
            return;
        }
        if (route_.search->source.source == Source::local) {
            Result<Batch> r = env_.local->search(route_.search->query, static_cast<SearchKind>(tab), listing.next_offset, tab == 0 ? 30 : 40);
            library_.arrived(listing, std::move(r));
            if (!listing.more()) {
                listing.total = static_cast<int>(listing.size());
            }
            env_.redraw();
            return;
        }
        listing.loading = true;
        listing.error.clear();
        spawn(fetch_results(route_.search, route_.search->serial, tab, route_.search->source, listing.next_offset));
    }

    Task<void> Browser::fetch_results(std::shared_ptr<Search> session, uint64_t serial, int tab, SourceKey source, int offset) {
        const uint64_t account_gen = std::as_const(library_).shelf(source.source, source.instance).account_gen;
        auto r = co_await env_.provider(source.source, source.instance).search(session->query, static_cast<SearchKind>(tab), offset, tab == 0 ? 30 : 40);
        if (serial != session->serial || account_gen != std::as_const(library_).shelf(source.source, source.instance).account_gen) {
            co_return;
        }
        Listing &listing = session->results[source_view(source)][static_cast<size_t>(tab)];
        library_.arrived(listing, std::move(r));
        if (!listing.more()) {
            listing.total = static_cast<int>(listing.size());
        }
        env_.redraw();
    }

    Task<void> Browser::load_list(std::shared_ptr<TrackList> list, Page page, Card card, bool background, bool prefetch) {
        const auto &lib_const = std::as_const(library_).shelf(card.source, card.instance);
        Provider &provider = env_.provider(card);
        const bool quiet = background && list->loaded && !list->tracks.empty();
        const uint64_t gen = ++list->gen, account_gen = lib_const.account_gen, revision = lib_const.preference_gen;
        auto stale_account = [&] {
            return account_gen != std::as_const(library_).shelf(card.source, card.instance).account_gen;
        };
        list->begin(quiet);
        // Not a ?: chain: with co_await in its branches GCC 16 also starts the tasks of branches not taken.
        Result<std::vector<Track>> r;
        if (page == Page::album) {
            Result<AlbumInfo> album;
            if (card.source == Source::local) {
                album = env_.local ? env_.local->album(card.id) : Result<AlbumInfo>{std::unexpected("Album not found")};
            } else {
                album = co_await provider.album(card.id);
                if (gen != list->gen || stale_account()) {
                    co_return;
                }
            }
            if (album) {
                r = std::move(album->tracks);
                list->album = std::move(*album);
                const std::string canonical_id = !list->album.id.empty() ? list->album.id : card.id;
                if (list->album.collected) {
                    list->album.collected = library_.reconcile({card.source, card.instance}, Library::Preference::album, canonical_id, *list->album.collected, revision);
                }
                if (canonical_id != card.id) {
                    const auto sid = source_id(card.source, card.instance);
                    if (!list_cache_.find(
                            [&](const CachedList &e) {
                                return e.source == sid && e.page == Page::album && e.id == canonical_id;
                            },
                            false)) {
                        if (auto *found = list_cache_.find(
                                [&](const CachedList &e) {
                                    return e.list == list;
                                },
                                false)) {
                            found->id = canonical_id;
                        }
                    }
                }
                each_route([&](Route &route) {
                    if (route.page == Page::album && route.card.source == card.source && route.card.instance == card.instance &&
                        (route.card.id == card.id || route.card.id == canonical_id)) {
                        apply_album(route.card, list->album);
                        if (r) {
                            route.card.count = static_cast<int>(r->size());
                            route.card.count_kind = Card::Count::songs;
                        }
                    }
                });
            } else {
                r = std::unexpected(album.error());
            }
        } else if (page == Page::playlist || page == Page::liked) {
            auto &lib = library_.shelf(card.source, card.instance);
            if (page == Page::playlist || !lib.liked.id.empty()) {
                auto info = co_await provider.playlist(page == Page::liked ? lib.liked : card);
                if (gen != list->gen || stale_account()) {
                    co_return;
                }
                if (info) {
                    r = std::move(info->tracks);
                    if (page == Page::playlist && info->collected) {
                        info->collected = library_.reconcile({card.source, card.instance}, Library::Preference::playlist, card.id, *info->collected, revision);
                    }
                    if (info->cover.empty() && (page == Page::liked ? lib.liked.cover.empty() : card.cover.empty())) {
                        info->cover = std::string(first_track_cover(*r));
                    }
                    list->playlist = std::make_shared<PlaylistInfo>(std::move(*info));
                    if (page == Page::playlist) {
                        each_route([&](Route &route) {
                            if (route.page == Page::playlist && same(route.card, card)) {
                                apply_playlist(route.card, *list->playlist);
                            }
                        });
                    } else {
                        if (!list->playlist->cover.empty()) {
                            library_.set_liked_cover({card.source, card.instance}, list->playlist->cover, prefetch);
                        }
                        if (list->playlist->commentable) {
                            lib.liked.commentable = *list->playlist->commentable;
                        }
                    }
                } else {
                    r = std::unexpected(info.error());
                }
            }
        } else if (page == Page::daily) {
            r = co_await provider.features.daily.songs();
        } else if (page == Page::radar) {
            r = co_await provider.features.radar();
        } else if (page == Page::cloud) {
            auto cloud = co_await provider.features.cloud.list();
            if (gen != list->gen || stale_account()) {
                co_return;
            }
            if (cloud) {
                list->cloud_used = cloud->used_bytes;
                list->cloud_total = cloud->total_bytes;
                r = std::move(cloud->tracks);
            } else {
                r = std::unexpected(cloud.error());
            }
        } else if (page == Page::similar) {
            r = co_await provider.similar(card.id);
        } else {
            r = co_await provider.tracks(card);
        }
        if (gen != list->gen || stale_account()) {
            co_return;
        }
        if (r) {
            const bool had_tracks = !list->tracks.empty();
            const bool same_tracks = list->loaded && std::ranges::equal(list->tracks, *r, [](const Track &a, const Track &b) {
                                         return same(a, b) && a.type == b.type;
                                     });
            std::string selected_id;
            if (selection_.list == &list->tracks && !same_tracks && quiet && selection_.selected >= 0 && selection_.selected < static_cast<int>(list->tracks.size())) {
                selected_id = list->tracks[static_cast<size_t>(selection_.selected)].id;
            }
            list->succeed(env_.now(), !had_tracks || (!quiet && !same_tracks));
            if (page == Page::daily) {
                list->daily_slot = daily_slot_;
            }
            list->tracks = std::move(*r);
            ++list->version;
            if (selection_.list == &list->tracks && !same_tracks) {
                if (quiet) {
                    auto it = selected_id.empty() ? list->tracks.end() : std::ranges::find(list->tracks, selected_id, &Track::id);
                    selection_.selected = selection_.anchor = it == list->tracks.end() ? -1 : static_cast<int>(it - list->tracks.begin());
                    if (selection_.choosing) {
                        StringHashSet remaining;
                        for (const auto &track : list->tracks) {
                            if (selection_.contains(track)) {
                                remaining.insert(key(track));
                            }
                        }
                        selection_.chosen = std::move(remaining);
                    }
                } else {
                    reset_selection();
                }
            }
            if (page == Page::liked) {
                library_.set_liked({card.source, card.instance}, list->tracks, revision);
            }
            if (prefetch) {
                env_.prefetch(list->tracks);
            }
        } else {
            list->fail(r.error(), env_.now(), quiet);
        }
        env_.redraw();
    }

    void Browser::reload_list() {
        if (route_.page == Page::recent) {
            spawn(library_.load_recent_plays({route_.card.source, route_.card.instance}, true));
            return;
        }
        if (route_.list) {
            if (route_.page == Page::playlist && (route_.list->saving_order || library_.writing({route_.card.source, route_.card.instance}, route_.card.id))) {
                return;
            }
            spawn(load_list(route_.list, route_.page, route_.card, false));
        } else {
            ensure();
        }
    }

    void Browser::reload_artist() {
        if (route_.artist) {
            spawn(load_artist(route_.artist, route_.card));
        } else {
            ensure();
        }
    }

    void Browser::reload_profile() {
        if (route_.page != Page::profile) {
            return;
        }
        route_.profile = social_.reload(route_.card);
        env_.redraw();
    }

    Task<void> Browser::load_artist(std::shared_ptr<Artist> page, Card card) {
        const auto &lib = std::as_const(library_).shelf(card.source, card.instance);
        const uint64_t account_gen = lib.account_gen, revision = lib.preference_gen;
        page->loading = true;
        page->error.clear();
        if (!page->songs.loaded && !page->songs.loading) {
            page->songs.loading = true;
            page->songs.error.clear();
            spawn(fetch_artist(page, card, 0, 0));
        }
        Result<ArtistInfo> r;
        if (card.source == Source::local) {
            r = env_.local ? env_.local->artist(card.id) : Result<ArtistInfo>{std::unexpected("Artist not found")};
        } else {
            r = co_await env_.provider(card).artist(card.id);
        }
        page->loading = false;
        if (account_gen != std::as_const(library_).shelf(card.source, card.instance).account_gen) {
            co_return;
        }
        if (r) {
            page->info = std::move(*r);
            if (page->info->followed) {
                page->info->followed = library_.reconcile({card.source, card.instance}, Library::Preference::artist, card.id, *page->info->followed, revision);
            }
        } else {
            page->error = r.error();
        }
        env_.redraw();
    }

    void Browser::load_artist_tab(int tab, bool retry) {
        if (!route_.artist) {
            return;
        }
        Artist &artist = *route_.artist;
        if (retry && tab == 0 && !artist.info && !artist.loading) {
            spawn(load_artist(route_.artist, route_.card));
        }
        Listing &listing = tab == 0 ? artist.songs : tab == 1 ? artist.albums : artist.intro;
        if (!listing.open(retry)) {
            return;
        }
        listing.loading = true;
        listing.error.clear();
        spawn(fetch_artist(route_.artist, route_.card, tab, listing.next_offset));
    }

    void Browser::set_artist_song_sort(bool newest) {
        if (!route_.artist || route_.artist->newest == newest) {
            return;
        }
        auto &artist = *route_.artist;
        artist.newest = newest;
        ++artist.songs_gen;
        artist.songs = {};
        reset_selection();
        load_artist_tab(0);
        env_.redraw();
    }

    Task<void> Browser::fetch_artist(std::shared_ptr<Artist> page, Card card, int tab, int offset) {
        Provider &provider = env_.provider(card);
        if (tab == 2) {
            auto r = co_await provider.artist_intro(card.id);
            page->intro.loading = false;
            page->intro.loaded = true;
            page->intro.next_offset = -1;
            page->intro.since = env_.now();
            if (r) {
                page->sections = std::move(*r);
            } else {
                page->intro.error = r.error();
            }
            co_return env_.redraw();
        }
        const uint64_t songs_gen = page->songs_gen;
        const bool newest = page->newest;
        Result<Batch> r;
        if (card.source == Source::local) {
            r = env_.local ? (tab == 0 ? env_.local->artist_songs(card.id, offset) : env_.local->artist_albums(card.id, offset)) : Batch{};
        } else if (tab == 0) {
            r = co_await provider.artist_songs(card.id, offset, newest);
            if (songs_gen != page->songs_gen) {
                co_return;
            }
        } else {
            r = co_await provider.artist_albums(card.id, offset);
        }
        library_.arrived(tab == 0 ? page->songs : page->albums, std::move(r));
        env_.redraw();
    }

    void Browser::dislike_daily(std::shared_ptr<TrackList> list, Track track) {
        auto it = std::ranges::find_if(list->tracks, [&](const Track &x) {
            return same(x, track);
        });
        if (it == list->tracks.end()) {
            return;
        }
        const auto at = static_cast<size_t>(it - list->tracks.begin());
        list->tracks.erase(it);
        ++list->version;
        if (selection_.list == &list->tracks) {
            reset_selection();
        }
        const uint64_t list_gen = list->gen;
        const uint64_t account_gen = library_.shelf(track.source, track.instance).account_gen;
        spawn([](Browser *self, std::shared_ptr<TrackList> list, Track track, size_t at, uint64_t list_gen, uint64_t account_gen) -> Task<void> {
            auto r = co_await self->env_.provider(track).features.daily.dislike(track.id);
            const bool same_list = list->gen == list_gen && self->library_.shelf(track.source, track.instance).account_gen == account_gen;
            auto pos = list->tracks.begin() + static_cast<std::ptrdiff_t>(std::min(at, list->tracks.size()));
            if (!r) {
                if (same_list) {
                    list->tracks.insert(pos, std::move(track));
                    ++list->version;
                }
                co_return self->env_.notify(lyren::trf("Could not mark as not interested: {}", r.error()), "triangle-alert", true);
            }
            if (same_list && *r) {
                list->tracks.insert(pos, std::move(**r));
                ++list->version;
            }
            self->env_.notify(std::string(lyren::tr("You will hear fewer songs like this")), "thumbs-down");
        }(this, std::move(list), std::move(track), at, list_gen, account_gen));
    }

    void Browser::remove_cloud_tracks(std::shared_ptr<TrackList> list, std::vector<Track> tracks, uint64_t selection_tag) {
        if (!list || tracks.empty()) {
            return;
        }
        const SourceKey sk{tracks.front().source, tracks.front().instance};
        if (!env_.provider(sk).features.cloud.remove) {
            return;
        }
        if (!env_.provider(sk).logged_in()) {
            return env_.notify(lyren::trf("Sign in to {} to manage cloud songs", lyren::tr(env_.source_name(sk))), "cloud");
        }
        const uint64_t account_gen = library_.shelf(sk).account_gen;
        spawn([](Browser *self, std::shared_ptr<TrackList> list, std::vector<Track> tracks, SourceKey sk, uint64_t account_gen, uint64_t selection_tag) -> Task<void> {
            auto r = co_await self->env_.provider(sk).features.cloud.remove(tracks);
            if (self->library_.shelf(sk).account_gen != account_gen) {
                co_return;
            }
            if (!r) {
                co_return self->env_.notify(lyren::trf("Action failed: {}", r.error()), "triangle-alert", true);
            }
            StringHashSet removed_ids;
            removed_ids.reserve(tracks.size());
            for (const auto &t : tracks) {
                removed_ids.insert(t.id);
            }
            std::erase_if(list->tracks, [&](const Track &t) {
                return removed_ids.contains(t.id);
            });
            ++list->version;
            if ((selection_tag != 0 && self->selection_.revision == selection_tag) || self->selection_.list == &list->tracks) {
                self->reset_selection();
            }
            self->env_.notify(tracks.size() == 1 ? std::string(lyren::tr("Deleted from cloud")) : lyren::trf("Deleted {} songs from cloud", tracks.size()), "trash");
            self->env_.redraw();
            spawn(self->load_list(list, Page::cloud, {.source = sk.source, .instance = sk.instance}, !list->tracks.empty()));
        }(this, std::move(list), std::move(tracks), sk, account_gen, selection_tag));
    }

    void Browser::add_to_playlist(std::vector<Track> tracks, Card playlist, uint64_t selection_tag) {
        // The page on show knows what the playlist already holds.
        if (route_.page == Page::playlist && same(route_.card, playlist) && route_.list) {
            std::unordered_set<std::string_view> existing;
            existing.reserve(route_.list->tracks.size());
            for (const auto &track : route_.list->tracks) {
                existing.insert(track.id);
            }
            std::erase_if(tracks, [&](const Track &track) {
                return existing.contains(track.id);
            });
        }
        if (tracks.empty()) {
            return env_.notify(std::string(lyren::tr("These songs are already in the playlist")), "folder-plus");
        }
        spawn(library_.edit_playlist(std::move(playlist), std::move(tracks), true, selection_tag));
    }

    void Browser::move_track(std::shared_ptr<TrackList> list, Card playlist, int from, int to) {
        const int n = static_cast<int>(list->tracks.size());
        if (from < 0 || from >= n || to < 0 || to >= n || from == to) {
            return;
        }
        if (!list->error.empty()) {
            return env_.notify(std::string(lyren::tr("Refresh this playlist before reordering")), "refresh-cw");
        }
        if (!env_.provider(playlist).logged_in()) {
            return env_.notify(lyren::trf("Sign in to {} to reorder this playlist", lyren::tr(env_.source_name(playlist.source, playlist.instance))), "user");
        }
        if (!library_.begin_write(playlist)) {
            return;
        }
        auto first = list->tracks.begin();
        if (from < to) {
            std::rotate(first + from, first + from + 1, first + to + 1);
        } else {
            std::rotate(first + to, first + from, first + from + 1);
        }
        ++list->gen;
        ++list->version;
        list->loading = list->refreshing = false;
        selection_.selected = to;
        list->saving_order = true;
        env_.redraw();
        auto order = list->tracks;
        const uint64_t account_gen = library_.shelf(playlist.source, playlist.instance).account_gen;
        spawn(reorder(std::move(list), std::move(playlist), std::move(order), to, account_gen));
    }

    Task<void> Browser::reorder(std::shared_ptr<TrackList> list, Card playlist, std::vector<Track> order, int selected, uint64_t account_gen) {
        Provider &provider = env_.provider(playlist);
        const auto &lib = library_.shelf(playlist.source, playlist.instance);
        auto r = co_await provider.reorder_playlist(playlist.id, order);
        if (account_gen != lib.account_gen) {
            list->saving_order = false;
            co_return env_.redraw();
        }
        // A lost write response may still have committed; read back before reporting the result.
        auto fresh = co_await provider.tracks(playlist);
        list->saving_order = false;
        if (account_gen != lib.account_gen) {
            co_return env_.redraw();
        }
        library_.finish_write(playlist);
        if (!fresh) {
            ++list->gen;
            list->loading = list->refreshing = false;
            list->error = fresh.error();
            co_return env_.notify(lyren::trf("Could not refresh playlist order: {}", fresh.error()), "triangle-alert", true);
        }
        const bool confirmed = std::ranges::equal(*fresh, order, [](const Track &a, const Track &b) {
            return same(a, b) && a.type == b.type;
        });
        ++list->gen;
        list->tracks = std::move(*fresh);
        ++list->version;
        list->succeed(env_.now(), false);
        if (route_.list == list) {
            auto it = std::ranges::find(list->tracks, order[static_cast<size_t>(selected)].id, &Track::id);
            selection_.selected = it == list->tracks.end() ? -1 : static_cast<int>(it - list->tracks.begin());
        }
        if (confirmed) {
            env_.notify(std::string(lyren::tr("Playlist order saved")), "list-ordered");
        } else {
            env_.notify(r ? std::string(lyren::tr("Playlist order was not saved")) : lyren::trf("Action failed: {}", r.error()), "triangle-alert", true);
        }
        env_.redraw();
    }

    void Browser::delete_playlist(Card playlist) {
        spawn(library_.delete_playlist(std::move(playlist)));
    }

    void Browser::close_local_playlist(std::string_view card_id) {
        auto matches = [&](const Route &route) {
            return route.page == Page::local_playlist && route.card.id == card_id;
        };
        std::erase_if(history_, matches);
        if (matches(route_)) {
            if (!back()) {
                enter({.page = Page::recommend, .card = {.source = active_.source, .instance = active_.instance}}, -1, true);
            }
        }
        std::erase_if(forward_, matches);
        env_.redraw();
    }

    void Browser::choose(TrackView tracks, int i, bool range) {
        if (route_.page == Page::playlist && route_.list) {
            route_.list->ordering = false;
        }
        auto &s = selection_;
        ++s.revision;
        if (!s.choosing && tracks.row(s.selected) >= 0) {
            s.chosen.insert(key(tracks.source[s.selected]));
            s.anchor = s.selected;
        }
        s.choosing = true;
        const int anchor = range ? tracks.row(s.anchor) : -1;
        if (anchor >= 0) {
            for (int at = std::min(i, anchor); at <= std::max(i, anchor); ++at) {
                s.chosen.insert(key(tracks[static_cast<size_t>(at)]));
            }
        } else {
            auto id = key(tracks[static_cast<size_t>(i)]);
            if (!s.chosen.erase(id)) {
                s.chosen.insert(std::move(id));
            }
            s.anchor = tracks.source_index(i);
        }
        s.selected = tracks.source_index(i);
        env_.redraw();
    }

    void Browser::choose_all(TrackView tracks) {
        auto &s = selection_;
        if (route_.page == Page::playlist && route_.list) {
            route_.list->ordering = false;
        }
        s.choosing = true;
        ++s.revision;
        s.chosen.clear();
        s.chosen.reserve(tracks.size());
        for (const auto &track : tracks.rows()) {
            s.chosen.insert(key(track));
        }
        env_.redraw();
    }

    void Browser::on_library(const Library::Event &event) {
        using Kind = Library::Event::Kind;
        const SourceKey sk = event.source_key();
        const std::string sid = sk.id();
        auto card_matches = [&](const Card &c) {
            return c.source == sk.source && c.instance == sk.instance;
        };
        switch (event.kind) {
            case Kind::liked: {
                auto &list = built_in_lists_[source_view(sk)][static_cast<size_t>(page_meta(Page::liked).built_in_slot)];
                if (!list || !list->loaded) {
                    break;
                }
                auto &tracks = list->tracks;
                auto it = std::ranges::find_if(tracks, [&](const Track &x) {
                    return same(x, *event.track);
                });
                bool changed = false;
                if (event.on && it == tracks.end()) {
                    tracks.insert(tracks.begin(), *event.track);
                    changed = true;
                } else if (!event.on && it != tracks.end()) {
                    tracks.erase(it);
                    changed = true;
                }
                if (!changed) {
                    break;
                }
                ++list->version;
                if (list->playlist) {
                    list->playlist->count = static_cast<int>(tracks.size());
                }
                if (selection_.list == &tracks) {
                    reset_selection();
                }
                break;
            }
            case Kind::liked_stale: {
                auto &list = built_in_lists_[source_view(sk)][static_cast<size_t>(page_meta(Page::liked).built_in_slot)];
                if (list) {
                    list->stale = true;
                }
                if (route_.page == Page::liked && card_matches(route_.card) && route_.list) {
                    spawn(load_list(route_.list, Page::liked, {.source = sk.source, .instance = sk.instance}, !route_.list->tracks.empty()));
                }
                break;
            }
            case Kind::playlists: {
                const auto &playlists = library_.shelf(sk).playlists;
                auto sync = [&](std::string_view id, const std::shared_ptr<TrackList> &list, Card *card = nullptr) {
                    auto it = std::ranges::find(playlists, id, &Card::id);
                    if (it == playlists.end()) {
                        return;
                    }
                    if (card) {
                        *card = *it;
                    }
                    if (list && list->playlist) {
                        auto &info = *list->playlist;
                        if (!it->title.empty()) {
                            info.title = it->title;
                        }
                        if (!it->cover.empty()) {
                            info.cover = it->cover;
                        }
                        if (it->count_kind == Card::Count::songs) {
                            info.count = it->count;
                        }
                        if (it->hidden) {
                            info.hidden = it->hidden;
                        }
                        if (card) {
                            apply_playlist(*card, info);
                        }
                    }
                };
                for (const auto &entry : list_cache_.items) {
                    if (entry.source == sid && entry.list->playlist) {
                        sync(entry.id, entry.list);
                        if (event.playlist && entry.id == event.playlist->id) {
                            entry.list->stale = true;
                        }
                    }
                }
                each_route([&](Route &route) {
                    if (route.page == Page::playlist && card_matches(route.card)) {
                        sync(route.card.id, route.list, &route.card);
                    }
                });
                if (event.playlist && route_.page == Page::playlist && same(route_.card, *event.playlist) && route_.list && !route_.list->busy()) {
                    spawn(load_list(route_.list, Page::playlist, route_.card, !route_.list->tracks.empty()));
                }
                break;
            }
            case Kind::playlist_deleted: {
                const Card &playlist = *event.playlist;
                list_cache_.erase_if([&](const CachedList &entry) {
                    return entry.page == Page::playlist && entry.source == source_id(playlist.source, playlist.instance) && entry.id == playlist.id;
                });
                auto purge = [&](std::vector<Route> &stack) {
                    std::erase_if(stack, [&](const Route &route) {
                        return route.page == Page::playlist && same(route.card, playlist);
                    });
                };
                purge(history_);
                if (route_.page == Page::playlist && same(route_.card, playlist)) {
                    if (!back()) {
                        enter({.page = Page::recommend, .card = {.source = playlist.source, .instance = playlist.instance}}, -1, true);
                    }
                }
                purge(forward_);
                break;
            }
            case Kind::loaded: {
                auto &liked = built_in_lists_[source_view(sk)][static_cast<size_t>(page_meta(Page::liked).built_in_slot)];
                if (liked) {
                    liked->stale = true;
                }
                // A page that waited for the account loads now; an already-cached liked list refreshes in place.
                if (sk == active_) {
                    if (route_.page == Page::liked && route_.list && !route_.list->busy()) {
                        spawn(load_list(route_.list, Page::liked, {.source = sk.source, .instance = sk.instance}, !route_.list->tracks.empty()));
                    } else {
                        ensure();
                    }
                }
                break;
            }
            case Kind::left:
                if (sk == active_) {
                    reset_selection();
                }
                built_in_lists_.erase(source_view(sk));
                list_cache_.erase_if([&](const CachedList &entry) {
                    return entry.source == sid;
                });
                artist_cache_.erase_if([&](const CachedArtist &entry) {
                    return entry.source == sid;
                });
                each_route([&](Route &route) {
                    if (route.search) {
                        route.search->results.erase(source_view(sk));
                    }
                    if (!card_matches(route.card)) {
                        return;
                    }
                    route.list.reset();
                    route.artist.reset();
                    route.profile.reset();
                    // What was the account's own is nobody's now.
                    if (route.card.owned) {
                        route = {.page = Page::recommend, .card = {.source = sk.source, .instance = sk.instance}, .serial = ++serial_};
                    }
                });
                break;
            case Kind::signed_out:
                if (sk == active_) {
                    ensure();
                }
                break;
            case Kind::tracks_failed: {
                auto cached = cached_list(*event.playlist, Page::playlist, false);
                const bool visible = route_.page == Page::playlist && same(route_.card, *event.playlist);
                if (cached) {
                    if (visible || cached->tracks.empty()) {
                        cached->error = event.error;
                    } else {
                        cached->stale = true;
                    }
                }
                each_route([&](Route &route) {
                    if (route.page == Page::playlist && same(route.card, *event.playlist) && route.list && route.list != cached) {
                        route.list->error = event.error;
                    }
                });
                break;
            }
            case Kind::tracks: {
                const Card &playlist = *event.playlist;
                const auto &fresh = *event.fresh;
                // Of a selection that was only partly carried out, what failed stays picked.
                auto &s = selection_;
                const auto &asked = *event.requested;
                if (event.tag != 0 && s.choosing && s.revision == event.tag) {
                    std::unordered_map<std::string_view, int> actual;
                    actual.reserve(fresh.size());
                    for (const auto &track : fresh) {
                        actual.emplace(track.id, track.type);
                    }
                    auto done = [&](const Track &track) {
                        const auto it = actual.find(track.id);
                        return (it != actual.end() && it->second == track.type) == event.on;
                    };
                    if (!std::ranges::all_of(asked, done)) {
                        for (const auto &track : asked) {
                            if (done(track)) {
                                s.chosen.erase(key(track));
                            }
                        }
                        if (event.on) {
                            for (const auto &track : fresh) {
                                with_key(track, [&](std::string_view k) {
                                    s.chosen.erase(k);
                                });
                            }
                        }
                        ++s.revision;
                    }
                }
                // Every visit to the playlist shows the same songs.
                std::shared_ptr<TrackList> list = cached_list(playlist, Page::playlist, false);
                if (!list) {
                    each_route([&](Route &route) {
                        if (!list && route.page == Page::playlist && same(route.card, playlist)) {
                            list = route.list;
                        }
                    });
                }
                if (!list) {
                    list = cached_list(playlist, Page::playlist, true);
                    list->since = env_.now();
                } else if (!list_cache_.find(
                               [&](const CachedList &entry) {
                                   return entry.list == list;
                               },
                               false)) {
                    list_cache_.push({.source = source_id(playlist.source, playlist.instance), .page = Page::playlist, .id = playlist.id, .list = list});
                }
                ++list->gen;
                list->tracks = fresh;
                ++list->version;
                if (list->playlist) {
                    list->playlist->count = static_cast<int>(fresh.size());
                }
                list->succeed(env_.now(), false);
                if (s.list == &list->tracks) {
                    s.selected = s.anchor = -1;
                    StringHashSet remaining;
                    for (const auto &track : list->tracks) {
                        if (s.contains(track)) {
                            remaining.insert(key(track));
                        }
                    }
                    s.chosen = std::move(remaining);
                    ++s.revision;
                }
                each_route([&](Route &route) {
                    if (route.page == Page::playlist && same(route.card, playlist)) {
                        route.list = list;
                        route.card.count = static_cast<int>(list->tracks.size());
                    }
                });
                break;
            }
            case Kind::account:
            case Kind::radio_ready:
            case Kind::radio_exhausted:
                break;
        }
        env_.redraw();
    }

} // namespace lyren
