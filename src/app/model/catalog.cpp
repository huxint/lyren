#include <algorithm>
#include <ranges>

#include "app/model/library.hpp"
#include "core/i18n.hpp"

// What a platform offers whoever is listening: recommendations, charts, the playlist square, new releases, the radio,
// and the albums and artists the account keeps.
namespace lyren {

    // Keep the service's continuation independent of the number of visible rows.
    void Library::arrived(Listing &listing, Result<Batch> batch, bool prefetch) {
        listing.loading = false;
        if (!batch) {
            listing.error = batch.error();
            return;
        }
        if (!listing.loaded) {
            listing.since = env_.now();
        }
        listing.loaded = true;
        if (prefetch) {
            env_.prefetch(batch->tracks);
            env_.prefetch(batch->cards);
        }
        listing.next_offset = batch->next_offset;
        auto append_unique = [&](auto &dst, auto &src) {
            if (src.empty()) {
                return;
            }
            if (dst.empty() && !listing.more() && src.size() <= 32) {
                dst.reserve(src.size());
                for (auto &item : src) {
                    if (std::ranges::none_of(dst, [&](const auto &row) {
                            return same(row, item);
                        })) {
                        dst.push_back(std::move(item));
                    }
                }
                return;
            }
            if (listing.seen.empty()) {
                listing.seen.reserve(src.size());
            }
            std::erase_if(src, [&](const auto &item) {
                return !listing.seen.insert(key(item)).second;
            });
            if (dst.empty()) {
                dst = std::move(src);
            } else {
                dst.append_range(std::views::as_rvalue(src));
            }
        };
        append_unique(listing.tracks, batch->tracks);
        append_unique(listing.cards, batch->cards);
        if (!listing.more()) {
            listing.seen = StringHashSet{};
        }
        listing.total = listing.more() ? std::max(batch->total, static_cast<int>(listing.size())) : static_cast<int>(listing.size());
    }

    Task<void> Library::load_cards(SourceKey source, Listing Shelf::*listing, Task<Result<std::vector<Card>>> request, bool prefetch) {
        Shelf &lib = shelf(source);
        const uint64_t gen = lib.account_gen;
        (lib.*listing).loading = true;
        auto result = co_await std::move(request);
        if (gen != lib.account_gen) {
            co_return;
        }
        Listing fresh;
        arrived(fresh, std::move(result).transform([](std::vector<Card> cards) {
            return Batch{.cards = std::move(cards)};
        }),
                prefetch);
        lib.*listing = std::move(fresh);
        env_.redraw();
    }

    Task<void> Library::load_recommended(SourceKey source, bool prefetch) {
        auto req = env_.provider(source).recommended_playlists();
        return load_cards(std::move(source), &Shelf::recommended, std::move(req), prefetch);
    }

    Task<void> Library::load_toplists(SourceKey source, bool prefetch) {
        auto req = env_.provider(source).toplists();
        return load_cards(std::move(source), &Shelf::toplists, std::move(req), prefetch);
    }

    Task<void> Library::load_daily_lists(SourceKey source, bool prefetch) {
        Shelf &lib = shelf(source);
        const uint64_t gen = lib.gen;
        auto r = co_await env_.provider(source).features.daily.playlists();
        if (gen != lib.gen || !r) {
            co_return;
        }
        lib.daily_lists = std::move(*r);
        if (prefetch) {
            env_.prefetch(lib.daily_lists);
        }
        lib.daily_since = env_.now();
        env_.redraw();
    }

    Task<void> Library::load_categories(SourceKey source) {
        Shelf &lib = shelf(source);
        lib.categories_loading = true;
        auto r = co_await env_.provider(source).categories();
        lib.categories_loading = false;
        if (r) {
            lib.categories = std::move(*r);
        }
        env_.redraw();
    }

    void Library::set_category(SourceKey source, Category category) {
        Shelf &lib = shelf(source);
        if (category.id == lib.category.id) {
            return;
        }
        lib.category = std::move(category);
        ++lib.square_gen;
        lib.square = {};
        lib.square_since = env_.now();
        load_square(std::move(source));
    }

    void Library::set_square_sort(SourceKey source, bool newest) {
        Shelf &lib = shelf(source);
        if (lib.square_newest == newest) {
            return;
        }
        lib.square_newest = newest;
        ++lib.square_gen;
        lib.square = {};
        lib.square_since = env_.now();
        load_square(std::move(source));
    }

    void Library::load_square(SourceKey source, bool prefetch) {
        Shelf &lib = shelf(source);
        // A first page that failed is asked for again; later pages wait for their retry.
        if (!lib.square.open(!lib.square.loaded)) {
            return;
        }
        lib.square.loading = true;
        lib.square.error.clear();
        spawn(fetch_square(std::move(source), lib.square_gen, lib.category.id, lib.square.next_offset, lib.square_newest, prefetch));
    }

    Task<void> Library::fetch_square(SourceKey source, uint64_t gen, std::string category, int offset, bool newest, bool prefetch) {
        auto r = co_await env_.provider(source).square(std::move(category), offset, newest);
        Shelf &lib = shelf(source);
        if (gen != lib.square_gen) {
            co_return;
        }
        arrived(lib.square, std::move(r), prefetch);
        env_.redraw();
    }

    void Library::set_release_category(SourceKey source, int category) {
        Shelf &lib = shelf(source);
        const int tab = lib.release_tab;
        lib.release_category[tab] = category;
        ++lib.release_gen[tab];
        lib.releases[tab] = {};
        load_releases(std::move(source));
    }

    void Library::load_releases(SourceKey source, bool prefetch) {
        Shelf &lib = shelf(source);
        const auto &all_cats = env_.provider(source).release_categories;
        if (all_cats[lib.release_tab].empty() && !all_cats[1 - lib.release_tab].empty()) {
            lib.release_tab = 1 - lib.release_tab;
        }
        const int tab = lib.release_tab;
        Listing &listing = lib.releases[tab];
        const auto &categories = all_cats[tab];
        if (!listing.open(!listing.loaded) || categories.empty()) {
            return;
        }
        listing.loading = true;
        listing.error.clear();
        const auto &category = categories[std::min(static_cast<size_t>(lib.release_category[tab]), categories.size() - 1)];
        spawn(fetch_releases(std::move(source), tab, lib.release_gen[tab], category.id, listing.next_offset, prefetch));
    }

    Task<void> Library::fetch_releases(SourceKey source, int tab, uint64_t gen, std::string category, int offset, bool prefetch) {
        // Not a ?: chain: with co_await in its branches GCC 16 also starts the tasks of branches not taken.
        Result<Batch> r;
        if (tab == 0) {
            auto songs = co_await env_.provider(source).new_songs(std::move(category));
            r = std::move(songs).transform([](std::vector<Track> tracks) {
                const int total = static_cast<int>(tracks.size());
                return Batch{.tracks = std::move(tracks), .total = total};
            });
        } else {
            r = co_await env_.provider(source).new_albums(std::move(category), offset);
        }
        Shelf &lib = shelf(source);
        if (gen != lib.release_gen[tab]) {
            co_return;
        }
        arrived(lib.releases[tab], std::move(r), prefetch);
        env_.redraw();
    }

    void Library::ensure_collection(SourceKey source, bool prefetch) {
        if (!env_.signed_in(source)) {
            return;
        }
        const auto &caps = env_.provider(source).capabilities;
        if (!caps.collect_albums && !caps.follow_artists) {
            return;
        }
        const Shelf &lib = shelf(source);
        if (lib.collection[0].loading || lib.collection[1].loading) {
            return;
        }
        const bool ready = lib.collection[0].loaded && lib.collection[1].loaded && lib.collection[0].error.empty() && lib.collection[1].error.empty();
        const double now = env_.now();
        if (now >= lib.collection_retry_at && (!ready || now - lib.collection_at >= 60.0)) {
            spawn(load_collection(std::move(source), false, prefetch));
        }
    }

    Task<void> Library::load_collection(SourceKey source, bool force, bool prefetch) {
        Shelf &lib = shelf(source);
        const uint64_t gen = ++lib.collection_gen, revision = lib.preference_gen;
        for (auto &listing : lib.collection) {
            listing.loading = true;
        }
        auto collect = [](Provider &provider, bool artists) -> Task<Result<std::vector<Card>>> {
            if (artists && provider.capabilities.follow_artists) {
                co_return co_await provider.followed_artists();
            }
            if (!artists && provider.capabilities.collect_albums) {
                co_return co_await provider.collected_albums();
            }
            co_return std::vector<Card>{};
        };
        Provider &provider = env_.provider(source);
        auto [albums, artists] = co_await both(collect(provider, false), collect(provider, true));
        if (gen != lib.collection_gen) {
            co_return;
        }
        auto batch = [](std::vector<Card> cards) {
            return Batch{.cards = std::move(cards)};
        };
        std::array<Result<Batch>, 2> results{std::move(albums).transform(batch), std::move(artists).transform(batch)};
        bool all_ok = true;
        // A reload does not replay the cards' entrance, and a transient failure keeps cached cards intact.
        for (int i = 0; i < 2; ++i) {
            auto &slot = lib.collection[i];
            if (!results[i]) {
                all_ok = false;
                slot.loading = false;
                if (!slot.loaded) {
                    slot.error = results[i].error();
                } else if (force) {
                    env_.notify(std::format("{}: {}", lyren::tr("Could not load this"), lyren::tr(results[i].error())), "triangle-alert", true);
                }
                continue;
            }
            Listing fresh;
            arrived(fresh, std::move(results[i]), prefetch);
            if (slot.loaded) {
                fresh.since = slot.since;
            }
            slot = std::move(fresh);
            reconcile_all(source, i == 0 ? Preference::album : Preference::artist, revision);
        }
        if (all_ok) {
            lib.collection_at = env_.now();
            lib.collection_retry_at = -1e9;
        } else if (!force) {
            lib.collection_retry_at = env_.now() + 15.0;
        }
        env_.redraw();
    }

    void Library::ensure_recent_plays(SourceKey source) {
        if (!env_.signed_in(source) || !env_.provider(source).features.recent_plays) {
            return;
        }
        const auto &recent = shelf(source).recent_plays;
        if (recent.busy()) {
            return;
        }
        if (!recent.loaded || (!recent.error.empty() && recent.tracks.empty())) {
            spawn(load_recent_plays(std::move(source), true));
        } else if (recent.due(env_.now(), 60.0, 10.0)) {
            spawn(load_recent_plays(std::move(source), false));
        }
    }

    Task<void> Library::load_recent_plays(SourceKey source, bool force) {
        Shelf &lib = shelf(source);
        auto &recent = lib.recent_plays;
        if (!env_.signed_in(source) || !env_.provider(source).features.recent_plays) {
            co_return;
        }
        const bool background = !force && recent.loaded && !recent.tracks.empty();
        const uint64_t gen = ++recent.gen, account_gen = lib.account_gen;
        recent.pending_plays.clear();
        recent.pending_settled = false;
        recent.begin(background);
        auto r = co_await env_.provider(source).features.recent_plays();
        if (gen != recent.gen || account_gen != lib.account_gen) {
            co_return;
        }
        auto pending = std::move(recent.pending_plays);
        const bool settled = std::exchange(recent.pending_settled, false);
        if (r) {
            const bool had_tracks = !recent.tracks.empty();
            recent.succeed(env_.now(), !had_tracks);
            recent.stale = settled;
            for (const auto &track : pending | std::views::reverse) {
                std::erase_if(*r, [&](const Track &x) {
                    return same(x, track);
                });
                r->insert(r->begin(), track);
            }
            if (r->size() > 200) {
                r->resize(200);
            }
            recent.tracks = std::move(*r);
            ++recent.version;
            env_.prefetch(recent.tracks);
        } else {
            recent.fail(r.error(), env_.now(), background);
        }
        env_.redraw();
    }

    void Library::note_cloud_play(const Track &track, bool settled) {
        Shelf &lib = shelf(track.source, track.instance);
        auto &recent = lib.recent_plays;
        if (recent.busy()) {
            if (!settled) {
                std::erase_if(recent.pending_plays, [&](const Track &x) {
                    return same(x, track);
                });
                recent.pending_plays.insert(recent.pending_plays.begin(), track);
                if (recent.pending_plays.size() > 200) {
                    recent.pending_plays.pop_back();
                }
            } else {
                recent.pending_settled = true;
            }
        }
        if (!recent.loaded) {
            return;
        }
        if (!settled) {
            const bool was_empty = recent.tracks.empty();
            std::erase_if(recent.tracks, [&](const Track &x) {
                return same(x, track);
            });
            recent.tracks.insert(recent.tracks.begin(), track);
            ++recent.version;
            if (recent.tracks.size() > 200) {
                recent.tracks.pop_back();
            }
            if (was_empty) {
                recent.since = env_.now();
            }
            env_.redraw();
        } else {
            recent.stale = true;
        }
    }

    void Library::set_radio_mode(SourceKey source, int mode_index, bool auto_play) {
        const auto &modes = env_.provider(source).radio_modes;
        if (mode_index < 0 || static_cast<size_t>(mode_index) >= modes.size()) {
            return;
        }
        Shelf &lib = shelf(source);
        if (lib.radio_mode == mode_index && (!lib.radio.empty() || lib.radio_loading)) {
            return;
        }
        lib.radio_mode = mode_index;
        ++lib.radio_gen;
        lib.radio.clear();
        lib.radio_pos = 0;
        lib.radio_pending = auto_play;
        lib.radio_error.clear();
        lib.radio_since = env_.now();
        env_.redraw();
        spawn(load_radio(std::move(source)));
    }

    Task<void> Library::load_radio(SourceKey source, bool prefetch) {
        Shelf &lib = shelf(source);
        const uint64_t gen = ++lib.radio_gen;
        lib.radio_loading = true;
        struct LoadingGuard {
            Shelf *s;
            uint64_t g;
            ~LoadingGuard() {
                if (s && s->radio_gen == g) {
                    s->radio_loading = false;
                }
            }
        } guard{&lib, gen};
        lib.radio_error.clear();
        std::string mode;
        const auto &modes = env_.provider(source).radio_modes;
        if (!modes.empty()) {
            const size_t idx = lib.radio_mode >= 0 && static_cast<size_t>(lib.radio_mode) < modes.size() ? static_cast<size_t>(lib.radio_mode) : 0;
            mode = std::string(modes[idx].id);
        }
        auto r = co_await env_.provider(source).fm(mode);
        if (gen != lib.radio_gen) {
            co_return;
        }
        guard.s = nullptr;
        lib.radio_loading = false;
        const bool pending = std::exchange(lib.radio_pending, false);
        const size_t before = lib.radio.size();
        if (r) {
            if (prefetch) {
                env_.prefetch(*r);
            }
            lib.radio.append_range(std::views::as_rvalue(*r));
        } else {
            lib.radio_error = r.error();
            if (pending) {
                env_.notify(lyren::trf("Playback failed: {}", r.error()), "triangle-alert", true);
            }
        }
        if (pending) {
            if (lib.radio.size() > before) {
                lib.radio_pos = static_cast<int>(before);
                lib.radio_since = env_.now();
                emit({.kind = Event::Kind::radio_ready, .source = source.source, .instance = source.instance});
            } else {
                emit({.kind = Event::Kind::radio_exhausted, .source = source.source, .instance = source.instance});
            }
        }
        env_.redraw();
    }

    bool Library::advance_radio(SourceKey source) {
        Shelf &lib = shelf(source);
        if (lib.radio_pos + 1 >= static_cast<int>(lib.radio.size()) && !lib.radio_loading) {
            // Ask for the next batch now; if the provider answers immediately, we advance below.
            spawn(load_radio(source));
        }
        const int count = static_cast<int>(lib.radio.size());
        if (lib.radio_pos + 1 < count) {
            ++lib.radio_pos;
            constexpr int max_radio_behind = 64;
            constexpr int keep_radio_behind = 32;
            if (lib.radio_pos > max_radio_behind) {
                const int drop = lib.radio_pos - keep_radio_behind;
                lib.radio.erase(lib.radio.begin(), lib.radio.begin() + drop);
                lib.radio_pos -= drop;
            }
            lib.radio_pending = false;
            if (lib.radio_pos + 2 >= static_cast<int>(lib.radio.size()) && !lib.radio_loading) {
                spawn(load_radio(source));
            }
            lib.radio_since = env_.now();
            return true;
        }
        lib.radio_pending = lib.radio_loading;
        return false;
    }

    bool Library::rewind_radio(SourceKey source) {
        Shelf &lib = shelf(source);
        if (lib.radio_pos <= 0) {
            return false;
        }
        --lib.radio_pos;
        lib.radio_pending = false;
        lib.radio_since = env_.now();
        return true;
    }

    void Library::dislike_radio(Track track) {
        SourceKey sk{track.source, track.instance};
        const uint64_t gen = shelf(sk).gen;
        spawn([](Library *self, SourceKey sk, Track track, uint64_t gen) -> Task<void> {
            auto r = co_await self->env_.provider(sk).fm_trash(track);
            if (gen != self->shelf(sk).gen) {
                co_return;
            }
            if (!r) {
                co_return self->env_.notify(lyren::trf("Could not dislike this song: {}", r.error()), "triangle-alert", true);
            }
            if (self->env_.provider(sk).features.exclusions.list) {
                spawn(self->load_dislikes(sk, DislikeKind::song));
            }
            self->env_.notify(std::string(lyren::tr("You will hear fewer songs like this")), "thumbs-down");
        }(this, std::move(sk), std::move(track), gen));
    }

} // namespace lyren
