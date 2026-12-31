#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "app/env.hpp"
#include "app/model/fetch.hpp"
#include "app/model/library.hpp"
#include "app/model/social.hpp"
#include "core/string_map.hpp"

namespace lyren {

    enum class Page : uint8_t {
        recommend,
        daily,
        toplist,
        square,
        fm,
        radar,
        releases,
        settings,
        liked,
        recent,
        stats,
        pinned,
        cloud,
        collection,
        dislikes,
        local,
        local_playlist,
        playlist,
        album,
        artist,
        similar,
        search,
        profile
    };

    // A list in display order. Only actions that outlive the view need their own copy of the songs.
    struct TrackView {
        const std::vector<Track> &source;
        const std::vector<uint32_t> *order;

        TrackView(const std::vector<Track> &tracks, const std::vector<uint32_t> *indices = nullptr)
        : source(tracks),
          order(indices) {}
        size_t size() const {
            return order ? order->size() : source.size();
        }
        bool empty() const {
            return size() == 0;
        }
        int source_index(size_t row) const {
            return static_cast<int>(order ? (*order)[row] : row);
        }
        int row(int index) const {
            if (index < 0 || static_cast<size_t>(index) >= source.size()) {
                return -1;
            }
            if (!order) {
                return index;
            }
            const auto it = std::ranges::find(*order, static_cast<uint32_t>(index));
            return it == order->end() ? -1 : static_cast<int>(it - order->begin());
        }
        const Track &operator[](size_t i) const {
            return source[source_index(i)];
        }
        auto rows() const {
            return std::views::iota(size_t{0}, size()) | std::views::transform([view = *this](size_t i) -> const Track & {
                       return view[i];
                   });
        }
        std::vector<Track> copy() const {
            return order ? std::ranges::to<std::vector<Track>>(rows()) : source;
        }
    };

    // Where the listener is in the app: the platform, the page and the way back, the search, and what the page on
    // show needs loaded: its songs, its artist, its listener.
    class Browser {
    public:
        using DailySlot = std::chrono::local_time<std::chrono::hours>;

        // Songs behind a page, loaded when it is entered.
        struct TrackList : Fetch {
            std::vector<Track> tracks;
            uint64_t version = 0;
            AlbumInfo album;                             // album pages: the details; the tracks are above
            std::shared_ptr<PlaylistInfo> playlist;      // playlist pages: the details; the tracks are above
            std::optional<DailySlot> daily_slot;         // day-cycle stamp (00:00 / 06:00) for daily mix rollover
            uint64_t cloud_used = 0, cloud_total = 0;    // cloud drive pages: quota in bytes when reported
            bool ordering = false, saving_order = false; // a playlist being put in order by hand
        };
        // An artist's page: the head, songs and albums a page at a time, the introduction (intro holds only its status).
        struct Artist {
            std::optional<ArtistInfo> info;
            bool loading = false;
            bool newest = false;
            uint64_t songs_gen = 0;
            std::string error;
            int tab = 0;
            Listing songs, albums, intro;
            std::vector<std::pair<std::string, std::string>> sections;
        };
        // One search query and its results on each platform.
        struct Search {
            std::string query;
            int tab = 0;
            uint64_t serial = 0;
            SourceKey source{};
            SourceMap<std::array<Listing, 5>> results;
        };
        struct Suggestion {
            std::string text;
            std::string label;
            bool from_history = false;
            bool is_link = false;
            bool operator==(const Suggestion &) const = default;
        };
        struct Route {
            Page page = Page::recommend;
            Card card; // what a playlist-like page shows
            std::shared_ptr<TrackList> list;
            std::shared_ptr<Artist> artist;
            std::shared_ptr<Social::Page> profile;
            std::shared_ptr<Search> search;
            uint64_t serial = 0; // names this visit: what it scrolls starts from the top
        };
        // Rows picked in the track list on show, to act on together.
        struct Selection {
            int selected = -1, anchor = -1; // source indices, independent of the current filter and sort
            bool choosing = false;
            const std::vector<Track> *list = nullptr;
            StringHashSet chosen;
            uint64_t revision = 1;

            bool contains(const Track &track) const {
                return !chosen.empty() && with_key(track, [this](std::string_view k) {
                    return chosen.contains(k);
                });
            }
            // The picked songs of tracks, in its order.
            std::vector<Track> of(TrackView tracks) const;
        };

        Browser(Env &env, Library &library, Social &social, Source active, std::string instance = {});
        ~Browser();
        Browser(const Browser &) = delete;
        Browser &operator=(const Browser &) = delete;

        std::move_only_function<void()> on_change; // the platform on show changed

        Route &route() {
            return route_;
        }
        Source active() const {
            return active_.source;
        }
        const SourceKey &active_key() const {
            return active_;
        }
        std::string active_id() const {
            return active_.id();
        }
        Library::Shelf &shelf() {
            return library_.shelf(active_.source, active_.instance);
        }
        bool can_go_back() const {
            return !history_.empty();
        }
        bool can_go_forward() const {
            return !forward_.empty();
        }
        // Counts the times the listener went somewhere.
        uint64_t navigations() const {
            return navigations_;
        }
        std::chrono::year_month_day today() const {
            return std::chrono::year_month_day{std::chrono::floor<std::chrono::days>(*daily_slot_)};
        }

        // How the page on show came in: when, whether as a top-level peer switch, and from which side (1 forward, -1 back); the same for its tabs.
        struct CoverOrigin {
            float x = 0, y = 0, w = 0, h = 0;
            double at = -10;
            uint64_t serial = 0;
            bool round = false;
        };
        double entered = -10, tab_since = -10;
        int direction = 1, tab_direction = 1;
        bool peer_switch = false;

        const CoverOrigin &cover_origin() const {
            return cover_origin_;
        }

        bool supports(Page page, Source source, std::string_view instance = {}) const;
        static bool needs_login(Page page);
        void open(Page page);
        void open(Page page, const Card &card);
        void open(const Card &card); // the page for a card
        void open_card(const Card &card, float x, float y, float w, float h, bool round);
        void open_profile(Source source, std::string id, std::string name, std::string avatar);
        // False when the platform has no account signed in.
        bool open_own_profile();
        bool open_own_profile(SourceKey source);
        bool back();
        bool forward();
        void switch_platform(Source source, std::string instance = {});
        void on_source_removed(const SourceKey &key);
        void on_local_changed();
        // Loads what the page on show still lacks.
        void ensure();
        // Fills a platform's browse pages ahead of their first visit.
        void warm(SourceKey source);

        // Search.
        std::string query; // as typed
        int &search_tab() {
            return route_.search ? route_.search->tab : empty_tab_;
        }
        const std::string &searched() const {
            return route_.search ? route_.search->query : empty_query_;
        }
        uint64_t search_serial() const {
            return route_.search ? route_.search->serial : 0;
        }
        const SourceKey &search_source() const {
            return route_.search ? route_.search->source : active_;
        }
        void switch_search_source(Source source, std::string instance = {});
        Listing &results(int tab) {
            return route_.search ? route_.search->results[source_view(route_.search->source)][static_cast<size_t>(tab)] : empty_listing_;
        }
        void search();
        void search_on(Source source, std::string term, int tab = 0);
        // Search history and debounced live suggestions for the top search box.
        void update_suggestions(std::string_view input);
        const std::vector<Suggestion> &suggestions() const {
            return suggestions_;
        }
        uint64_t suggestions_serial() const {
            return suggestions_serial_;
        }
        void remove_search_history(std::string_view term);
        void clear_search_history();
        // Resolves an @mention on source: opens the matching listener profile if found, otherwise opens search.
        void open_mention(Source source, std::string name);
        void load_results(int tab, bool retry = false);

        // The songs, artist and listener of the page on show.
        const TrackList *peek_built_in(Page page, const SourceKey &source) const;
        const TrackList *peek_built_in(Page page) const {
            return peek_built_in(page, active_);
        }
        std::shared_ptr<TrackList> built_in(Page page, const SourceKey &source, bool create = true);
        std::shared_ptr<TrackList> cached_list(const Card &card, Page page, bool create = false);
        Task<void> load_list(std::shared_ptr<TrackList> list, Page page, Card card, bool background = false, bool prefetch = true);
        void reload_list();
        // Asks again for an artist whose page did not load.
        void reload_artist();
        void load_artist_tab(int tab, bool retry = false);
        void set_artist_song_sort(bool newest);
        // Replaces the cached profile on show with a fresh load.
        void reload_profile();
        // The song leaves the daily list at once; the one the service recommends instead takes its place.
        void dislike_daily(std::shared_ptr<TrackList> list, Track track);
        void remove_cloud_tracks(std::shared_ptr<TrackList> list, std::vector<Track> tracks, uint64_t selection_tag = 0);
        void add_to_playlist(std::vector<Track> tracks, Card playlist, uint64_t selection_tag = 0);
        void move_track(std::shared_ptr<TrackList> list, Card playlist, int from, int to);
        void delete_playlist(Card playlist);
        void close_local_playlist(std::string_view card_id);

        Selection &selection() {
            return selection_;
        }
        void choose(TrackView tracks, int i, bool range);
        void choose_all(TrackView tracks);
        void reset_selection() {
            const uint64_t next = selection_.revision + 1;
            selection_ = {.revision = next};
        }

    private:
        struct CachedList {
            std::string source;
            Page page = Page::playlist;
            std::string id;
            std::shared_ptr<TrackList> list;
        };
        struct CachedArtist {
            std::string source;
            std::string id;
            std::shared_ptr<Artist> artist;
        };
        struct PageMeta {
            bool needs_login = false;
            bool listed = false;
            int built_in_slot = -1;
            std::string_view title;
            std::string_view subtitle;
        };
        static constexpr PageMeta page_meta(Page page) {
            switch (page) {
                case Page::liked:
                    return {.needs_login = true, .listed = true, .built_in_slot = 0, .title = "Liked songs"};
                case Page::daily:
                    return {.needs_login = true, .listed = true, .built_in_slot = 1, .title = "Daily mix"};
                case Page::radar:
                    return {.listed = true, .built_in_slot = 2, .title = "Radar", .subtitle = "Favorites and new discoveries"};
                case Page::cloud:
                    return {.needs_login = true, .listed = true, .built_in_slot = 3, .title = "My cloud", .subtitle = "Songs uploaded to your cloud"};
                case Page::recent:
                    return {.title = "Recently played"};
                case Page::stats:
                    return {.title = "Listening stats", .subtitle = "Local listening across all platforms"};
                case Page::pinned:
                    return {.title = "Offline songs", .subtitle = "Cached locally for offline playback"};
                case Page::fm:
                case Page::collection:
                case Page::dislikes:
                    return {.needs_login = true};
                case Page::playlist:
                case Page::album:
                case Page::similar:
                    return {.listed = true};
                default:
                    return {};
            }
        }
        static constexpr bool is_resident_page(Page page) {
            switch (page) {
                case Page::local:
                case Page::local_playlist:
                case Page::settings:
                case Page::stats:
                case Page::pinned:
                    return true;
                default:
                    return false;
            }
        }
        static constexpr bool is_peer_page(Page page) {
            switch (page) {
                case Page::recommend:
                case Page::toplist:
                case Page::square:
                case Page::fm:
                case Page::liked:
                case Page::recent:
                case Page::collection:
                case Page::pinned:
                case Page::cloud:
                case Page::local:
                case Page::settings:
                    return true;
                default:
                    return false;
            }
        }
        static void trim_history(std::vector<Route> &stack);
        void refresh_clock();
        std::shared_ptr<Artist> cached_artist(const Card &card);
        void enter(Route route, int direction, bool history_step = false);
        Task<void> warm_catalog(SourceKey source);
        void on_library(const Library::Event &event);
        template <class F>
        void each_route(F &&visit);
        void start_search(SourceKey search_src, SourceKey card_src, std::string term, int tab);
        Task<void> fetch_results(std::shared_ptr<Search> session, uint64_t serial, int tab, SourceKey source, int offset);
        Task<void> fetch_suggestions(uint64_t gen, SourceKey source, std::string query);
        void rebuild_suggestions(std::string_view input);
        Task<void> resolve_mention(uint64_t gen, Source source, std::string name);
        Task<void> load_artist(std::shared_ptr<Artist> page, Card card);
        Task<void> fetch_artist(std::shared_ptr<Artist> page, Card card, int tab, int offset);
        Task<void> reorder(std::shared_ptr<TrackList> list, Card playlist, std::vector<Track> order, int selected, uint64_t account_gen);

        Env &env_;
        Library &library_;
        Social &social_;
        SourceKey active_;
        Route route_;
        std::vector<Route> history_, forward_;
        SourceMap<std::array<std::shared_ptr<TrackList>, 4>> built_in_lists_;
        LruCache<CachedList, 16> list_cache_;
        LruCache<CachedArtist, 12> artist_cache_;
        uint64_t serial_ = 0, navigations_ = 0;
        std::optional<DailySlot> daily_slot_;
        uint64_t search_gen_ = 0, mention_gen_ = 0;
        std::string suggest_input_;
        uint64_t suggest_gen_ = 0, suggest_history_serial_ = 0;
        SourceKey suggest_source_;
        Page suggest_page_ = Page::recommend;
        Loop::TimerId suggest_timer_ = 0;
        std::vector<std::string> remote_suggestions_;
        std::vector<Suggestion> suggestions_;
        uint64_t suggestions_serial_ = 0;
        std::string empty_query_;
        int empty_tab_ = 0;
        Listing empty_listing_;
        Selection selection_;
        std::optional<CoverOrigin> pending_origin_;
        CoverOrigin cover_origin_;
        SourceMap<Task<void>> warm_tasks_;
    };

} // namespace lyren
