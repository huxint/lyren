#include "app/model/social.hpp"

#include <algorithm>
#include <ranges>

#include "app/model/library.hpp"
#include "core/i18n.hpp"

namespace lyren {

    Social::Social(Env &env, Library &library)
    : env_(env),
      library_(library) {
        library.subscribe([this](const Library::Event &event) {
            if (event.kind == Library::Event::Kind::left) {
                const std::string sid = source_id(event.source, event.instance);
                if (event.instance.empty()) {
                    likes_.forget(event.source);
                    removals_.forget(event.source);
                    if (draft_.source == event.source) {
                        draft_ = {};
                    }
                }
                feeds_.erase(sid);
                own_pages_.erase(sid);
                other_pages_.erase_if([&](const std::shared_ptr<Page> &page) {
                    return page->who.source == event.source && page->who.instance == event.instance;
                });
            }
        });
    }

    template <class F>
    void Social::each_page(F &&visit) {
        std::erase_if(pages_, [](const std::weak_ptr<Page> &page) {
            return page.expired();
        });
        for (const auto &weak : pages_) {
            if (auto page = weak.lock()) {
                visit(page);
            }
        }
    }

    bool Social::is_own(const Card &who) const {
        return library_.own(who) || who.owned;
    }

    std::shared_ptr<Social::Page> Social::find_page(const Card &who, bool touch) {
        if (is_own(who)) {
            auto it = own_pages_.find(source_id(who.source, who.instance));
            return it != own_pages_.end() && it->second && it->second->who.id == who.id ? it->second : std::shared_ptr<Page>{};
        }
        auto *found = other_pages_.find(
            [&](const std::shared_ptr<Page> &page) {
                return page->who.source == who.source && page->who.id == who.id;
            },
            touch);
        return found ? *found : std::shared_ptr<Page>{};
    }

    std::inplace_vector<Social::Section, 6> Social::sections(const Card &who) const {
        const auto &caps = env_.provider(who).capabilities;
        const bool self = is_own(who);
        std::inplace_vector<Section, 6> out;
        if (self) {
            out.push_back(Section::overview);
        }
        if (caps.posts) {
            out.push_back(Section::posts);
        }
        if (caps.ranking) {
            out.push_back(Section::chart);
        }
        if (self ? caps.library : caps.profile_playlists) {
            out.push_back(Section::playlists);
        }
        if (self && (caps.collect_albums || caps.follow_artists)) {
            out.push_back(Section::collection);
        }
        if (caps.people) {
            out.push_back(Section::people);
        }
        return out;
    }

    std::shared_ptr<Social::Page> Social::create(Card who, const Page *previous, bool reloading) {
        const bool self = is_own(who);
        auto page = std::make_shared<Page>();
        page->who = std::move(who);
        page->since = page->section_since = env_.now();
        if (previous) {
            page->section = previous->section;
            page->posts_tab = previous->posts_tab;
            page->chart_tab = previous->chart_tab;
            page->collection_tab = previous->collection_tab;
            page->people_tab = previous->people_tab;
        }
        if (const auto parts = sections(page->who); !parts.empty() && (!previous || !std::ranges::contains(parts, page->section))) {
            page->section = parts.front();
        }
        each_page([](const auto &) {});
        pages_.push_back(page);
        if (self) {
            own_pages_[source_id(page->who.source, page->who.instance)] = page;
        } else {
            other_pages_.erase_if([&](const std::shared_ptr<Page> &cached) {
                return cached->who.source == page->who.source && cached->who.id == page->who.id;
            });
            other_pages_.push(page);
        }
        spawn(load_profile(page, reloading));
        if (previous && page->section == Section::chart && page->chart_tab != 0) {
            load_chart(page, page->chart_tab);
        }
        return page;
    }

    std::shared_ptr<Social::Page> Social::open(Card who) {
        const bool self = is_own(who);
        if (auto cached = find_page(who, true)) {
            if (!cached->loading && !cached->info && !cached->error.empty()) {
                return create(std::move(who), cached.get());
            }
            if (self) {
                const SourceKey sk{who.source, who.instance};
                library_.ensure_recent_plays(sk);
                if (cached->section == Section::collection) {
                    library_.ensure_collection(sk);
                }
            }
            return cached;
        }
        return create(std::move(who));
    }

    std::shared_ptr<Social::Page> Social::reload(Card who) {
        const bool self = is_own(who);
        auto existing = find_page(who, false);
        auto page = create(std::move(who), existing.get(), true);
        if (self) {
            if (page->section == Section::posts && page->posts_tab == 1) {
                reload_posts(page, true);
            }
            const SourceKey sk{page->who.source, page->who.instance};
            spawn(library_.load_recent_plays(sk, true));
            const auto &caps = env_.provider(sk).capabilities;
            if ((caps.collect_albums || caps.follow_artists) && env_.signed_in(sk)) {
                spawn(library_.load_collection(sk, true));
            }
        }
        return page;
    }

    void Social::show(const std::shared_ptr<Page> &page, Section section) {
        page->section = section;
        page->section_since = env_.now();
        if (section == Section::people) {
            load_people(page, page->people_tab != 0);
        } else if (section == Section::chart) {
            load_chart(page, page->chart_tab);
        } else if (section == Section::collection && is_own(page->who)) {
            const SourceKey sk{page->who.source, page->who.instance};
            const auto &tab = library_.shelf(sk).collection[page->collection_tab];
            if (!tab.loaded && !tab.loading && !tab.error.empty() && env_.signed_in(sk)) {
                spawn(library_.load_collection(sk, false));
            } else {
                library_.ensure_collection(sk);
            }
        }
        env_.redraw();
    }

    Task<void> Social::load_profile(std::shared_ptr<Page> page, bool reloading) {
        const Card &who = page->who;
        const SourceKey sk{who.source, who.instance};
        const auto &shelf = library_.shelf(sk);
        auto &provider = env_.provider(sk);
        const auto &caps = provider.capabilities;
        const bool self = is_own(who);
        const uint64_t account_gen = shelf.account_gen;
        page->loading = true;
        page->error.clear();
        if (const auto parts = sections(who); !parts.empty() && !std::ranges::contains(parts, page->section)) {
            page->section = parts.front();
        }
        if (caps.posts) {
            load_posts(page->posts, who.source, who.id);
        }
        if (caps.people) {
            load_people(page, false);
            if (page->section == Section::people && page->people_tab != 0) {
                load_people(page, true);
            }
        }
        if (caps.ranking) {
            load_chart(page, 0);
        }
        if (self && !reloading) {
            library_.ensure_recent_plays(sk);
            library_.ensure_collection(sk);
        }
        if (!self && caps.profile_playlists) {
            spawn(load_playlists(page));
        }
        // A platform without public listener pages may still supply detailed profile info for the signed-in account.
        if (!caps.profiles && !self) {
            page->loading = false;
            page->info = Profile{.id = who.id, .name = who.title, .avatar = who.cover};
            co_return;
        }
        const uint64_t revision = shelf.preference_gen;
        auto r = co_await provider.profile(who.id);
        if (account_gen != shelf.account_gen) {
            co_return;
        }
        page->loading = false;
        if (r) {
            if (!self) {
                const std::string_view uid = r->id.empty() ? std::string_view(who.id) : std::string_view(r->id);
                r->followed = library_.reconcile(who.source, Library::Preference::user, uid, r->followed, revision);
            }
            env_.prefetch(r->avatar, 256);
            page->info = std::move(*r);
        } else if (!caps.profiles) {
            page->info = Profile{.id = who.id, .name = who.title, .avatar = who.cover};
        } else {
            page->error = r.error();
        }
        env_.redraw();
    }

    void Social::load_people(std::shared_ptr<Page> page, bool fans) {
        People &list = page->people[fans];
        if (!list.open()) {
            return;
        }
        list.loading = true;
        spawn(fetch_people(std::move(page), fans));
    }

    Task<void> Social::fetch_people(std::shared_ptr<Page> page, bool fans) {
        const Source source = page->who.source;
        const auto &shelf = library_.shelf(source);
        const uint64_t account_gen = shelf.account_gen, revision = shelf.preference_gen;
        People &list = page->people[fans];
        auto r = co_await env_.provider(page->who).people(page->who.id, fans, list.cursor);
        list.loading = false;
        if (account_gen != shelf.account_gen) {
            co_return;
        }
        if (!r) {
            list.error = r.error();
            co_return env_.redraw();
        }
        for (auto &person : r->people) {
            person.followed = library_.reconcile(source, Library::Preference::user, person.id, person.followed, revision);
            env_.prefetch(person.avatar, 64);
        }
        list.append(std::move(r->people), std::move(r->cursor), r->more, env_.now(), r->total);
        env_.redraw();
    }

    void Social::load_chart(std::shared_ptr<Page> page, int tab) {
        Chart &chart = page->charts[static_cast<size_t>(tab)];
        if (chart.loading || chart.loaded) {
            return;
        }
        chart.loading = true;
        chart.error.clear();
        spawn(fetch_chart(std::move(page), tab));
    }

    Task<void> Social::fetch_chart(std::shared_ptr<Page> page, int tab) {
        auto r = co_await env_.provider(page->who).ranking(page->who.id, tab == 1);
        Chart &chart = page->charts[static_cast<size_t>(tab)];
        chart.loading = false;
        chart.loaded = true;
        chart.since = env_.now();
        if (r) {
            env_.prefetch(r->tracks);
            chart.ranking = std::move(*r);
        } else {
            chart.error = r.error();
        }
        // An empty week leaves the chart on the songs of all time.
        if (tab == 0 && chart.error.empty() && !chart.ranking.hidden && chart.ranking.tracks.empty()) {
            page->chart_tab = 1;
            load_chart(page, 1);
        }
        env_.redraw();
    }

    Task<void> Social::load_playlists(std::shared_ptr<Page> page) {
        Listing &listing = page->playlists;
        listing.loading = true;
        auto r = co_await env_.provider(page->who).user_playlists(page->who.id);
        listing.loading = false;
        listing.loaded = true;
        listing.next_offset = -1;
        listing.since = env_.now();
        if (!r) {
            listing.error = r.error();
            co_return env_.redraw();
        }
        std::vector<Card> cards;
        if (!r->first.id.empty()) {
            // A listener's liked playlist belongs with the ones they created, never with saved ones.
            r->first.owned = true;
            cards.push_back(std::move(r->first));
        }
        cards.append_range(std::views::as_rvalue(r->second));
        // Theirs come first. They are not the listener's to edit, whoever made them.
        std::ranges::stable_partition(cards, &Card::owned);
        page->created = static_cast<int>(std::ranges::count_if(cards, &Card::owned));
        for (auto &card : cards) {
            card.owned = false;
        }
        env_.prefetch(cards);
        listing.cards = std::move(cards);
        env_.redraw();
    }

    void Social::settle_likes(Source source, const std::vector<Post> &posts) {
        std::vector<const Post *> echoed;
        for (const auto &post : posts) {
            if (likes_.echoed(source, post.id, post.liked)) {
                echoed.push_back(&post);
            }
        }
        if (echoed.empty()) {
            return;
        }
        auto update = [&](const std::shared_ptr<Posts> &list) {
            if (!list) {
                return;
            }
            for (auto &cached : list->items) {
                for (const Post *post : echoed) {
                    if (cached.id == post->id) {
                        cached.liked = post->liked;
                        cached.likes = post->likes;
                        break;
                    }
                }
            }
        };
        each_page([&](const std::shared_ptr<Page> &page) {
            if (page->who.source == source) {
                update(page->posts);
            }
        });
        if (auto it = feeds_.find(source_id(source)); it != feeds_.end()) {
            update(it->second);
        }
    }

    void Social::load_posts(std::shared_ptr<Posts> list, Source source, std::string author) {
        if (!list->open()) {
            return;
        }
        list->loading = true;
        spawn(fetch_posts(std::move(list), source, std::move(author)));
    }

    Task<void> Social::fetch_posts(std::shared_ptr<Posts> list, Source source, std::string author) {
        const auto &shelf = library_.shelf(source);
        const uint64_t account_gen = shelf.account_gen;
        // Not a ?: chain: GCC 16 would start both tasks.
        Result<PostPage> r;
        if (author.empty()) {
            r = co_await env_.provider(source).feed(list->cursor);
        } else {
            r = co_await env_.provider(source).posts(author, list->cursor);
        }
        list->loading = false;
        if (account_gen != shelf.account_gen) {
            co_return;
        }
        if (!r) {
            list->error = r.error();
            co_return env_.redraw();
        }
        settle_likes(source, r->posts);
        for (const auto &post : r->posts) {
            env_.prefetch(post.author.avatar, 64);
            if (post.track) {
                env_.prefetch(post.track->cover, 64);
            }
        }
        list->append(std::move(r->posts), std::move(r->cursor), r->more, env_.now());
        env_.redraw();
    }

    std::shared_ptr<Social::Posts> Social::feed(Source source) {
        auto &feed = feeds_[source_id(source)];
        if (!feed) {
            feed = std::make_shared<Posts>();
        }
        return feed;
    }

    void Social::reload_posts(const std::shared_ptr<Page> &page, bool feed) {
        const Source source = page->who.source;
        // The requests under way keep the list they were made for.
        auto &list = feed ? feeds_[source_id(source, page->who.instance)] : page->posts;
        list = std::make_shared<Posts>();
        load_posts(list, source, feed ? std::string() : page->who.id);
        env_.redraw();
    }

    int Social::fans(Source source, const Profile &who) const {
        if (who.fans < 0) {
            return who.fans;
        }
        const bool now = library_.following(source, {.id = who.id, .followed = who.followed});
        return std::max(0, who.fans + (now == who.followed ? 0 : now ? 1 : -1));
    }

    int Social::count(const Page &page, bool of_fans) const {
        if (!page.info) {
            return page.people[of_fans].total;
        }
        const int n = of_fans ? fans(page.who.source, *page.info) : page.info->follows;
        return n >= 0 ? n : page.people[of_fans].total;
    }

    void Social::toggle_like(Source source, const Post &post) {
        if (!env_.signed_in(source)) {
            return env_.notify(lyren::trf("Sign in to {} to like posts", lyren::tr(platform(source).name)), "thumbs-up");
        }
        auto write = likes_.flip(source, post.id, post.liked, post.likes);
        if (!write) {
            return;
        }
        env_.redraw();
        spawn([](Social *self, Source source, Post post, Likes::Write write) -> Task<void> {
            auto r = co_await self->env_.provider(source).like_post(post, write.liked);
            if (!self->likes_.settle(source, post.id, write, r.has_value())) {
                co_return;
            }
            if (!r) {
                self->env_.notify(lyren::trf("Could not update the like: {}", lyren::tr(r.error())), "triangle-alert", true);
            }
            self->env_.redraw();
        }(this, source, post, *write));
    }

    void Social::remove(Source source, Post post) {
        const uint64_t ticket = removals_.begin(source, post.id);
        env_.redraw();
        spawn([](Social *self, Source source, Post post, uint64_t ticket) -> Task<void> {
            auto r = co_await self->env_.provider(source).delete_post(post.id);
            if (!self->removals_.end(source, post.id, ticket)) {
                co_return;
            }
            if (!r) {
                co_return self->env_.notify(lyren::trf("Could not delete the post: {}", lyren::tr(r.error())), "triangle-alert", true);
            }
            self->likes_.erase(source, post.id);
            self->env_.notify(std::string(lyren::tr("Post deleted")), "trash");
            // Out of every list that shows it.
            auto drop = [&](const std::shared_ptr<Posts> &list) {
                if (list && std::erase_if(list->items, [&](const Post &p) {
                        return p.id == post.id;
                    })) {
                    list->heights.ends.clear();
                    ++list->version;
                }
            };
            self->each_page([&](const std::shared_ptr<Page> &page) {
                if (page->who.source != source) {
                    return;
                }
                drop(page->posts);
                if (page->info && page->info->id == post.author.id && page->info->posts > 0) {
                    --page->info->posts;
                }
            });
            if (auto it = self->feeds_.find(source_id(source)); it != self->feeds_.end()) {
                drop(it->second);
            }
            self->env_.redraw();
        }(this, source, std::move(post), ticket));
    }

    bool Social::compose(Source source, std::optional<Track> track, std::optional<Post> forward) {
        if (!env_.signed_in(source)) {
            env_.notify(lyren::trf("Sign in to {} to post", lyren::tr(platform(source).name)), "user");
            return false;
        }
        if (draft_.sending) {
            env_.notify(std::string(lyren::tr("The last post is still sending")), "send");
            return false;
        }
        // Words already written stay for the next post of the same kind.
        if (draft_.source != source || draft_.forward.has_value() != forward.has_value()) {
            draft_.text.clear();
        }
        draft_.source = source;
        draft_.track = forward ? std::nullopt : std::move(track);
        draft_.forward = std::move(forward);
        draft_.focus = true;
        return true;
    }

    Task<void> Social::send() {
        Draft &draft = draft_;
        const Source source = draft.source;
        const auto &shelf = library_.shelf(source);
        const uint64_t account_gen = shelf.account_gen;
        draft.sending = true;
        Result<void> r;
        if (draft.forward) {
            r = co_await env_.provider(source).forward(*draft.forward, draft.text);
        } else {
            r = co_await env_.provider(source).share(draft.text, draft.track);
        }
        if (account_gen != shelf.account_gen) {
            co_return;
        }
        draft.sending = false;
        if (!r) {
            co_return env_.notify(lyren::trf("Could not post: {}", lyren::tr(r.error())), "triangle-alert", true);
        }
        draft.text.clear();
        draft.track.reset();
        draft.forward.reset();
        env_.notify(std::string(lyren::tr("Posted")), "circle-check");
        refresh_own(source);
    }

    void Social::refresh_own(Source source) {
        each_page([&](const std::shared_ptr<Page> &page) {
            if (page->who.source != source || !library_.own(page->who)) {
                return;
            }
            page->posts = std::make_shared<Posts>();
            load_posts(page->posts, source, page->who.id);
            spawn([](Social *self, std::shared_ptr<Page> page, uint64_t account_gen) -> Task<void> {
                auto r = co_await self->env_.provider(page->who).profile(page->who.id);
                if (account_gen != self->library_.shelf(page->who.source).account_gen) {
                    co_return;
                }
                if (r) {
                    page->info = std::move(*r);
                    self->env_.redraw();
                }
            }(this, page, library_.shelf(source).account_gen));
        });
        if (auto it = feeds_.find(source_id(source)); it != feeds_.end() && it->second) {
            it->second = std::make_shared<Posts>();
        }
        env_.redraw();
    }

} // namespace lyren
