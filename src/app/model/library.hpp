#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/env.hpp"
#include "app/model/fetch.hpp"
#include "core/string_map.hpp"

namespace lyren {

    // What the listener keeps on each platform and what the platform offers them: the account, its playlists, likes,
    // follows and collections, and the pages the platform fills (recommendations, charts, the square, releases, radio).
    // Whatever the listener changes shows at once and is written behind; the service's answer settles it.
    class Library {
    public:
        // What can be kept or let go with one switch.
        enum class Preference : uint8_t {
            song,
            artist,
            album,
            playlist,
            user
        };
        struct DislikeList : Fetch {
            std::vector<Dislike> items;
            StringHashSet pending; // being written
        };
        struct RecentPlays : Fetch {
            std::vector<Track> tracks;
            std::vector<Track> pending_plays;
            bool pending_settled = false;
        };
        // One writer per resource. Further clicks change the desired value while the current request finishes.
        struct Edit {
            bool value = false, confirmed = false, pending = false;
            uint64_t revision = 0;
            Track track;
            Card card;
        };
        // One platform's account and cached pages.
        struct Shelf {
            std::optional<Account> account;
            // gen disowns loads of the account's data, account_gen everything asked on behalf of the account that was
            // signed in; preference_gen orders reads against the writes they may have missed.
            uint64_t gen = 0, account_gen = 0, preference_gen = 0, playlist_gen = 0;
            std::array<StringMap<Edit>, 5> preferences;
            StringHashSet playlist_writes; // playlists being changed; "" while one is created
            std::vector<Card> playlists, daily_lists;
            double daily_since = -10;
            Card liked; // the playlist behind the liked songs
            StringHashSet liked_ids;
            bool playlists_loaded = false;
            std::string error; // why the account's data did not load

            Listing recommended, toplists;
            std::array<Listing, 2> releases; // songs, albums
            std::array<int, 2> release_category{};
            std::array<uint64_t, 2> release_gen{};
            Categories categories;
            bool categories_loading = false;
            Category category;
            bool square_newest = false;
            Listing square;
            uint64_t square_gen = 0;
            double square_since = -10;
            std::array<Listing, 2> collection; // albums, artists
            uint64_t collection_gen = 0;
            double collection_at = -1e9, collection_retry_at = -1e9;
            std::array<std::shared_ptr<DislikeList>, 3> dislikes;
            RecentPlays recent_plays;

            std::vector<Track> radio;
            int radio_mode = 0;
            int radio_pos = 0;
            uint64_t radio_gen = 0;
            bool radio_loading = false;
            bool radio_pending = false; // waiting for the next batch after reaching the end
            std::string radio_error;
            double radio_since = -10; // when the radio moved on

            // Where the listener left this platform's tabbed pages.
            int release_tab = 0, recent_tab = 0, collection_tab = 0, dislike_tab = 0;
        };
        // Told to the parts that keep copies of what changed.
        struct Event {
            enum class Kind : uint8_t {
                account,          // another account is signed in on the platform
                loaded,           // the account's playlists and likes arrived
                left,             // the account is gone and its data with it
                signed_out,       // the service has been told
                liked,            // a song joined or left the liked songs
                liked_stale,      // the liked songs changed on the service in ways only a reload shows
                playlists,        // the account's playlists changed
                playlist_deleted, // a playlist deletion was confirmed by the service
                tracks,           // a playlist's songs changed: fresh is what it holds now, requested what was asked
                tracks_failed,    // a playlist's songs may have changed, and reading them back failed
                radio_ready,      // the next radio songs arrived while waiting at the end of a batch
                radio_exhausted   // the requested batch failed or contained no more songs
            };
            Kind kind;
            Source source;
            std::string_view instance;
            const Track *track = nullptr;
            const Card *playlist = nullptr;
            const std::vector<Track> *fresh = nullptr, *requested = nullptr;
            bool on = false; // liked: joined; tracks: added
            uint64_t tag = 0;
            std::string_view error;

            SourceKey source_key() const {
                return {source, std::string(instance)};
            }
            bool matches(const SourceKey &k) const {
                return source == k.source && instance == k.instance;
            }
        };

        explicit Library(Env &env);
        Library(const Library &) = delete;
        Library &operator=(const Library &) = delete;

        void subscribe(std::move_only_function<void(const Event &)> listener) {
            listeners_.push_back(std::move(listener));
        }

        Shelf &shelf(Source source, std::string_view instance = {}) {
            if (instance.empty()) {
                auto &slot = builtin_shelves_[valid_source(source) ? static_cast<size_t>(source) : 0];
                if (!slot) {
                    slot = std::make_unique<Shelf>();
                }
                return *slot;
            }
            return shelf(source_id(source, instance));
        }
        const Shelf &shelf(Source source, std::string_view instance = {}) const {
            if (instance.empty()) {
                const auto &slot = builtin_shelves_[valid_source(source) ? static_cast<size_t>(source) : 0];
                return slot ? *slot : empty_shelf();
            }
            return shelf(source_id(source, instance));
        }
        Shelf &shelf(const SourceKey &k) {
            return shelf(k.source, k.instance);
        }
        const Shelf &shelf(const SourceKey &k) const {
            return shelf(k.source, k.instance);
        }
        Shelf &shelf(std::string_view id) {
            if (!id.contains(':')) {
                if (const auto s = parse_source(id)) {
                    return shelf(*s);
                }
            }
            auto it = shelves_.find(id);
            if (it == shelves_.end()) {
                it = shelves_.emplace(std::string(id), std::make_unique<Shelf>()).first;
            }
            return *it->second;
        }
        const Shelf &shelf(std::string_view id) const {
            if (!id.contains(':')) {
                if (const auto s = parse_source(id)) {
                    return shelf(*s);
                }
            }
            if (auto it = shelves_.find(id); it != shelves_.end()) {
                return *it->second;
            }
            return empty_shelf();
        }
        // The listener card is the signed-in account's own.
        bool own(const Card &listener) const {
            const auto &account = shelf(listener.source, listener.instance).account;
            return account && account->id == listener.id;
        }

        // The account.
        Task<void> load(SourceKey source, bool prefetch = true);
        void reset(SourceKey source);
        Task<void> sign_out(SourceKey source);

        // Likes, follows and collections.
        bool liked(const Track &t) const {
            return shelf(t.source, t.instance).liked_ids.contains(t.id);
        }
        // When the song was last liked, for the heart's pop; long ago otherwise.
        double liked_at(const Track &t) const {
            return pop_key_ && pop_key_->source == t.source && pop_key_->instance == t.instance && pop_id_ == t.id ? pop_time_ : -10;
        }
        // A local edit takes precedence over the collection and the state reported by the detail page.
        std::optional<bool> kept(const SourceKey &source, Preference kind, std::string_view id, std::optional<bool> reported) const;
        bool following(const SourceKey &source, const Person &person) const {
            return *kept(source, Preference::user, person.id, person.followed);
        }
        void toggle_like(Track track);
        void set_followed(Card artist, bool on);
        void set_collected(Card card, bool on);
        void toggle_follow_user(SourceKey source, const Person &person);
        // A read that began at revision came back with value: it stands unless a write has happened since. Returns
        // what to show.
        bool reconcile(const SourceKey &source, Preference kind, std::string_view id, bool value, uint64_t revision);
        void reconcile_all(const SourceKey &source, Preference kind, uint64_t revision);
        // The liked songs as just read from the service.
        void set_liked(const SourceKey &source, const std::vector<Track> &tracks, uint64_t revision);

        // Playlists.
        bool writing(const SourceKey &source, std::string_view playlist) const {
            return shelf(source).playlist_writes.contains(playlist);
        }
        // One write per playlist at a time; false, with a note, when it cannot start.
        bool begin_write(const Card &playlist);
        void finish_write(const Card &playlist);
        Task<bool> refresh_playlists(SourceKey source, uint64_t account_gen);
        Task<void> create_playlist(SourceKey source, std::string name, bool hidden, std::vector<Track> tracks);
        Task<void> update_playlist(Card playlist, PlaylistUpdate update);
        Task<void> delete_playlist(Card playlist);
        // Adds the songs to the playlist or takes them out, then reads it back: the service's list decides the outcome.
        Task<void> edit_playlist(Card playlist, std::vector<Track> tracks, bool add, uint64_t tag = 0);

        // Recommendations the listener turned down.
        Task<void> load_dislikes(SourceKey source, DislikeKind kind);
        void set_dislike(Dislike item, bool on);

        // What the platform offers.
        Task<void> load_recommended(SourceKey source, bool prefetch = true);
        Task<void> load_toplists(SourceKey source, bool prefetch = true);
        Task<void> load_daily_lists(SourceKey source, bool prefetch = true);
        Task<void> load_categories(SourceKey source);
        void set_category(SourceKey source, Category category);
        void set_square_sort(SourceKey source, bool newest);
        void load_square(SourceKey source, bool prefetch = true);
        void set_release_category(SourceKey source, int category);
        void load_releases(SourceKey source, bool prefetch = true);
        void ensure_collection(SourceKey source, bool prefetch = true);
        Task<void> load_collection(SourceKey source, bool force = true, bool prefetch = true);
        void ensure_recent_plays(SourceKey source);
        Task<void> load_recent_plays(SourceKey source, bool force = false);
        void note_cloud_play(const Track &track, bool settled);
        void set_radio_mode(SourceKey source, int mode_index, bool auto_play = false);
        Task<void> load_radio(SourceKey source);
        // The radio moves on to its next song, fetching more as the end nears. False while waiting for the next batch.
        bool advance_radio(SourceKey source);
        // Fewer songs like this one on the radio.
        void dislike_radio(Track track);

        // Appends a page to a listing.
        void arrived(Listing &listing, Result<Batch> batch, bool prefetch = true);

    private:
        static const Shelf &empty_shelf() {
            static const Shelf empty;
            return empty;
        }
        void emit(const Event &event);
        void apply(const SourceKey &source, Preference kind, const Edit &edit);
        bool reconcile_one(const SourceKey &source, Preference kind, Edit &edit, bool value, uint64_t revision);
        void set(SourceKey source, Preference kind, Track track, Card card, bool on);
        Task<void> write(SourceKey source, Preference kind, std::string id, uint64_t account_gen);
        void apply_playlists(const SourceKey &source, std::pair<Card, std::vector<Card>> playlists, uint64_t revision, bool prefetch = true);
        Task<void> load_cards(SourceKey source, Listing Shelf::*listing, Task<Result<std::vector<Card>>> request, bool prefetch = true);
        Task<void> fetch_square(SourceKey source, uint64_t gen, std::string category, int offset, bool newest, bool prefetch);
        Task<void> fetch_releases(SourceKey source, int tab, uint64_t gen, std::string category, int offset, bool prefetch);

        Env &env_;
        mutable std::array<std::unique_ptr<Shelf>, source_kinds.size()> builtin_shelves_;
        mutable StringMap<std::unique_ptr<Shelf>> shelves_;
        std::vector<std::move_only_function<void(const Event &)>> listeners_;
        std::optional<SourceKey> pop_key_; // the song liked last, and when
        std::string pop_id_;
        double pop_time_ = -10;
    };

} // namespace lyren
