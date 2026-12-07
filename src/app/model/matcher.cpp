#include "app/model/matcher.hpp"

#include <algorithm>
#include <cmath>
#include <coroutine>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "core/string_map.hpp"
#include "core/utf8.hpp"

namespace lyren {

    namespace {
        enum VersionFlag : uint8_t {
            ver_live = 1 << 0,
            ver_remix = 1 << 1,
            ver_instrumental = 1 << 2,
            ver_cover = 1 << 3,
            ver_speed = 1 << 4,
        };

        bool is_ascii_alnum(unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        }

        bool contains_word(std::string_view haystack, std::string_view word) {
            size_t pos = 0;
            while ((pos = haystack.find(word, pos)) != haystack.npos) {
                const bool left_ok = pos == 0 || !is_ascii_alnum(static_cast<unsigned char>(haystack[pos - 1]));
                const size_t end = pos + word.size();
                const bool right_ok = end == haystack.size() || !is_ascii_alnum(static_cast<unsigned char>(haystack[end]));
                if (left_ok && right_ok) {
                    return true;
                }
                pos += word.size();
            }
            return false;
        }

        uint8_t version_flags(std::string_view title, std::string_view alias) {
            std::string combined = ascii_lower(title);
            if (!alias.empty()) {
                combined += ' ';
                combined += ascii_lower(alias);
            }
            uint8_t flags = 0;
            if (contains_word(combined, "live") || contains_word(combined, "concert") || contains_word(combined, "unplugged") || combined.contains("现场") ||
                combined.contains("演唱会")) {
                flags |= ver_live;
            }
            if (contains_word(combined, "remix") || contains_word(combined, "dj") || contains_word(combined, "mix") || contains_word(combined, "mashup") ||
                contains_word(combined, "bootleg") || combined.contains("电音版")) {
                flags |= ver_remix;
            }
            if (contains_word(combined, "instrumental") || contains_word(combined, "karaoke") || contains_word(combined, "off vocal") || contains_word(combined, "inst") ||
                combined.contains("伴奏") || combined.contains("纯音乐") || combined.contains("消音")) {
                flags |= ver_instrumental;
            }
            if (contains_word(combined, "cover") || combined.contains("翻唱")) {
                flags |= ver_cover;
            }
            if (contains_word(combined, "sped up") || contains_word(combined, "slowed") || contains_word(combined, "nightcore") || combined.contains("变速") ||
                combined.contains("加速版") || combined.contains("降调")) {
                flags |= ver_speed;
            }
            return flags;
        }

        // Removes bracketed qualifiers such as "(feat. X)", "（Live）", "[Remaster]".
        std::string strip_brackets(std::string_view input) {
            std::string out;
            out.reserve(input.size());
            int depth = 0;
            for (size_t i = 0; i < input.size();) {
                const std::string_view tail = input.substr(i);
                if (tail[0] == '(' || tail[0] == '[') {
                    ++depth;
                    ++i;
                    continue;
                }
                if (tail[0] == ')' || tail[0] == ']') {
                    depth = std::max(0, depth - 1);
                    ++i;
                    continue;
                }
                if (tail.starts_with("（") || tail.starts_with("【")) {
                    ++depth;
                    i += 3;
                    continue;
                }
                if (tail.starts_with("）") || tail.starts_with("】")) {
                    depth = std::max(0, depth - 1);
                    i += 3;
                    continue;
                }
                if (depth == 0) {
                    out.push_back(input[i]);
                }
                ++i;
            }
            return out;
        }

        // Strips ASCII punctuation/whitespace and common CJK punctuation, lowercasing ASCII.
        std::string normalize_key(std::string_view input) {
            static constexpr std::u32string_view cjk_punct = U"，。！？·’‘“”—～：；、　《》";
            std::string out;
            out.reserve(input.size());
            for (size_t i = 0; i < input.size();) {
                const auto c = static_cast<unsigned char>(input[i]);
                if (c < 0x80) {
                    if (is_ascii_alnum(c)) {
                        out.push_back(static_cast<char>(ascii_fold(c)));
                    }
                    ++i;
                } else {
                    const size_t start = i;
                    if (!cjk_punct.contains(utf8::decode(input, i))) {
                        out.append(input.substr(start, i - start));
                    }
                }
            }
            return out;
        }

        bool loose_contains(std::string_view a, std::string_view b) {
            if (a.empty() || b.empty()) {
                return false;
            }
            const auto [shorter, longer] = a.size() <= b.size() ? std::pair{a, b} : std::pair{b, a};
            if (!longer.contains(shorter)) {
                return false;
            }
            // Require meaningful overlap so single-letter titles do not match unrelated songs.
            const bool multi_byte = static_cast<unsigned char>(shorter[0]) >= 0x80;
            if (shorter.size() < (multi_byte ? 6uz : 3uz) && shorter.size() * 2 < longer.size()) {
                return false;
            }
            return shorter.size() * 5 >= longer.size() * 2;
        }

        std::vector<std::string> normalized_artists(const Track &t) {
            std::vector<std::string> out;
            for_each_track_artist(t, [&](std::string_view, std::string_view name) {
                auto norm = normalize_key(strip_brackets(name));
                if (!norm.empty() && !std::ranges::contains(out, norm)) {
                    out.push_back(std::move(norm));
                }
            });
            if (out.empty()) {
                if (auto norm = normalize_key(strip_brackets(t.artist)); !norm.empty()) {
                    out.push_back(std::move(norm));
                }
            }
            return out;
        }

        // Pre-normalized target metadata reused across all candidates in a search result.
        struct NormalizedTarget {
            uint8_t flags = 0;
            uint32_t duration = 0;
            std::string full_title;
            std::string title_key;
            std::vector<std::string> artists;
            std::string joined_artist;
            std::string album_key;

            explicit NormalizedTarget(const Track &t)
            : flags(version_flags(t.title, t.alias)),
              duration(t.duration),
              full_title(normalize_key(t.title)),
              artists(normalized_artists(t)),
              joined_artist(normalize_key(t.artist)),
              album_key(t.album.empty() ? std::string{} : normalize_key(strip_brackets(t.album))) {
                std::string base = normalize_key(strip_brackets(t.title));
                title_key = base.empty() ? full_title : std::move(base);
            }
        };

        MatchScore score_against(const NormalizedTarget &target, const Track &candidate) {
            // Never cross studio tracks with live, remix, instrumental, cover, or sped-up variants.
            if (target.flags != version_flags(candidate.title, candidate.alias)) {
                return {};
            }

            int duration_diff = 0;
            if (target.duration > 0 && candidate.duration > 0) {
                duration_diff = std::abs(static_cast<int>(target.duration) - static_cast<int>(candidate.duration));
                if (duration_diff > 6) {
                    return {.acceptable = false, .score = 0, .duration_diff = duration_diff};
                }
            }

            if (target.title_key.empty()) {
                return {};
            }
            const std::string c_full = normalize_key(candidate.title);
            const std::string c_base = normalize_key(strip_brackets(candidate.title));
            const std::string &c_key = c_base.empty() ? c_full : c_base;
            if (c_key.empty()) {
                return {};
            }

            int score = 0;
            bool exact_title = false;
            if (!target.full_title.empty() && target.full_title == c_full) {
                score += 60;
                exact_title = true;
            } else if (target.title_key == c_key) {
                score += 52;
                exact_title = true;
            } else if (loose_contains(target.title_key, c_key)) {
                score += 34;
            } else {
                return {};
            }

            const auto c_artists = normalized_artists(candidate);
            if (target.artists.empty()) {
                if (!exact_title) {
                    return {};
                }
                score += 10;
            } else {
                if (c_artists.empty()) {
                    return {};
                }
                const std::string c_joined = normalize_key(candidate.artist);
                size_t matched = 0;
                bool primary_matched = false;
                for (size_t i = 0; i < target.artists.size(); ++i) {
                    const std::string &ta = target.artists[i];
                    const bool hit = std::ranges::any_of(c_artists,
                                                         [&](const std::string &ca) {
                                                             return ta == ca || loose_contains(ta, ca);
                                                         }) ||
                                     (!c_joined.empty() && ta.size() >= 2 && c_joined.contains(ta));
                    if (hit) {
                        ++matched;
                        if (i == 0) {
                            primary_matched = true;
                        }
                    }
                }
                if (matched == 0 && !target.joined_artist.empty()) {
                    const bool reverse_hit = std::ranges::any_of(c_artists, [&](const std::string &ca) {
                        return ca.size() >= 2 && target.joined_artist.contains(ca);
                    });
                    if (reverse_hit) {
                        matched = 1;
                    }
                }
                if (matched == 0) {
                    return {};
                }
                if (matched == target.artists.size() && target.artists.size() == c_artists.size()) {
                    score += 40;
                } else if (primary_matched || matched * 2 >= target.artists.size()) {
                    score += 30;
                } else {
                    score += 20;
                }
            }

            if (!target.album_key.empty() && !candidate.album.empty()) {
                const std::string c_alb = normalize_key(strip_brackets(candidate.album));
                if (target.album_key == c_alb) {
                    score += 8;
                }
            }
            if (target.duration > 0 && candidate.duration > 0) {
                score += (6 - duration_diff) * 2;
            }
            if (!candidate.paid) {
                score += 4;
            }
            return {.acceptable = true, .score = score, .duration_diff = duration_diff};
        }

        // Races N platform lookup tasks concurrently; stops early as soon as on_slot sets done.
        template <class Slot, class Winner, class OnSlot>
        struct RaceState {
            std::vector<std::optional<Slot>> slots;
            size_t remaining = 0;
            std::optional<Winner> winner;
            bool done = false;
            std::coroutine_handle<> caller;
            OnSlot on_slot;

            std::coroutine_handle<> finish(size_t index, Slot res) {
                slots[index] = std::move(res);
                --remaining;
                if (!done) {
                    on_slot(*this, index);
                }
                return done && caller ? std::exchange(caller, {}) : std::noop_coroutine();
            }
        };

        template <class Slot, class State>
        struct RaceBranch {
            struct promise_type {
                State *state = nullptr;
                size_t index = 0;
                Slot result{};
                RaceBranch get_return_object() {
                    return RaceBranch{std::coroutine_handle<promise_type>::from_promise(*this)};
                }
                std::suspend_always initial_suspend() noexcept {
                    return {};
                }
                struct Final {
                    bool await_ready() noexcept {
                        return false;
                    }
                    std::coroutine_handle<> await_suspend(std::coroutine_handle<promise_type> h) noexcept {
                        auto &p = h.promise();
                        return p.state->finish(p.index, std::move(p.result));
                    }
                    void await_resume() noexcept {}
                };
                Final final_suspend() noexcept {
                    return {};
                }
                void return_value(Slot v) noexcept {
                    result = std::move(v);
                }
                void unhandled_exception() {
                    std::terminate();
                }
            };

            std::coroutine_handle<promise_type> h;
            explicit RaceBranch(std::coroutine_handle<promise_type> handle) noexcept
            : h(handle) {}
            RaceBranch(RaceBranch &&o) noexcept
            : h(std::exchange(o.h, {})) {}
            RaceBranch(const RaceBranch &) = delete;
            RaceBranch &operator=(const RaceBranch &) = delete;
            ~RaceBranch() {
                if (h) {
                    h.destroy();
                }
            }
            void start(State &state, size_t index) {
                h.promise().state = &state;
                h.promise().index = index;
                h.resume();
            }
        };

        template <class Slot, class State>
        RaceBranch<Slot, State> run_race_branch(Task<Slot> task) {
            co_return co_await std::move(task);
        }

        template <class Winner, class Slot, class OnSlot>
        Task<std::optional<Winner>> race_tasks(std::vector<Task<Slot>> tasks, OnSlot on_slot) {
            if (tasks.empty()) {
                co_return std::nullopt;
            }
            using State = RaceState<Slot, Winner, OnSlot>;
            State state{.slots = std::vector<std::optional<Slot>>(tasks.size()), .remaining = tasks.size(), .on_slot = std::move(on_slot)};
            std::vector<RaceBranch<Slot, State>> branches;
            branches.reserve(tasks.size());
            for (auto &task : tasks) {
                branches.push_back(run_race_branch<Slot, State>(std::move(task)));
            }
            struct Wait {
                State &state;
                std::vector<RaceBranch<Slot, State>> &branches;
                bool await_ready() const noexcept {
                    return false;
                }
                bool await_suspend(std::coroutine_handle<> h) {
                    for (size_t i = 0; i < branches.size() && !state.done; ++i) {
                        branches[i].start(state, i);
                    }
                    if (state.done) {
                        return false;
                    }
                    state.caller = h;
                    return true;
                }
                void await_resume() const noexcept {}
            };
            co_await Wait{state, branches};
            co_return std::move(state.winner);
        }
    } // namespace

    std::string match_query(const Track &target) {
        std::string q(trim(target.title));
        std::string_view first_artist;
        for_each_track_artist(target, [&](std::string_view, std::string_view name) {
            if (first_artist.empty()) {
                first_artist = trim(name);
            }
        });
        if (first_artist.empty()) {
            first_artist = trim(target.artist);
        }
        if (!first_artist.empty()) {
            if (!q.empty()) {
                q += ' ';
            }
            q += first_artist;
        }
        return q;
    }

    MatchScore score_match(const Track &target, const Track &candidate) {
        return score_against(NormalizedTarget(target), candidate);
    }

    Task<std::optional<Track>> find_best_match(Env &env, const Track &target, SourceKey target_source) {
        const std::string query = match_query(target);
        if (query.empty()) {
            co_return std::nullopt;
        }
        Provider *provider = env.providers.find(target_source.source, target_source.instance);
        if (!provider || !provider->capabilities.supports_search(SearchKind::tracks)) {
            co_return std::nullopt;
        }
        auto res = co_await provider->search(query, SearchKind::tracks, 0, 10);
        if (!res || res->tracks.empty()) {
            co_return std::nullopt;
        }
        const NormalizedTarget norm(target);
        int best_score = -1;
        std::optional<Track> best;
        for (const auto &cand : res->tracks) {
            if (const auto m = score_against(norm, cand); m.acceptable && m.score > best_score) {
                best_score = m.score;
                best = cand;
            }
        }
        co_return best;
    }

    namespace {
        struct PlatformStream {
            std::optional<FallbackMatch> match;
            bool signed_in = false;
        };

        Task<PlatformStream> lookup_platform_stream(Env &env, SourceKey key, const std::string &query, const NormalizedTarget &norm, Quality quality, bool skip_trials,
                                                    bool signed_in) {
            Provider &provider = env.provider(key.source, key.instance);
            auto res = co_await provider.search(query, SearchKind::tracks, 0, 10);
            if (!res || res->tracks.empty()) {
                co_return PlatformStream{.signed_in = signed_in};
            }
            std::vector<std::pair<int, size_t>> ranked;
            ranked.reserve(res->tracks.size());
            for (size_t i = 0; i < res->tracks.size(); ++i) {
                if (const auto m = score_against(norm, res->tracks[i]); m.acceptable) {
                    ranked.emplace_back(m.score, i);
                }
            }
            std::ranges::stable_sort(ranked, [](const auto &a, const auto &b) {
                return a.first > b.first;
            });
            const size_t tries = std::min<size_t>(ranked.size(), 2);
            for (size_t k = 0; k < tries; ++k) {
                Track cand = res->tracks[ranked[k].second];
                auto stream = co_await provider.stream(cand, quality);
                if (stream && !(stream->trial && skip_trials)) {
                    co_return PlatformStream{.match = FallbackMatch{std::move(cand), std::move(*stream)}, .signed_in = signed_in};
                }
            }
            co_return PlatformStream{.signed_in = signed_in};
        }

        struct PlatformLyrics {
            std::optional<FallbackLyrics> match;
            bool word_timed = false;
            int quality = -1;
        };

        Task<PlatformLyrics> lookup_platform_lyrics(Env &env, SourceKey key, const std::string &query, const NormalizedTarget &norm, bool need_word_timing) {
            Provider &provider = env.provider(key.source, key.instance);
            auto res = co_await provider.search(query, SearchKind::tracks, 0, 10);
            if (!res || res->tracks.empty()) {
                co_return PlatformLyrics{};
            }
            std::vector<std::pair<int, size_t>> ranked;
            ranked.reserve(res->tracks.size());
            for (size_t i = 0; i < res->tracks.size(); ++i) {
                const auto m = score_against(norm, res->tracks[i]);
                // Strict matching so cross-platform lyrics stay synchronized with the playing track.
                if (m.acceptable && m.score >= 70 && m.duration_diff <= 4) {
                    ranked.emplace_back(m.score, i);
                }
            }
            std::ranges::stable_sort(ranked, [](const auto &a, const auto &b) {
                return a.first > b.first;
            });
            PlatformLyrics best;
            const size_t tries = std::min<size_t>(ranked.size(), 2);
            for (size_t k = 0; k < tries; ++k) {
                Track cand = res->tracks[ranked[k].second];
                auto r = co_await provider.lyrics(cand);
                if (!r || r->empty()) {
                    continue;
                }
                if (has_word_timing(*r)) {
                    co_return PlatformLyrics{.match = FallbackLyrics{std::move(cand), std::move(*r)}, .word_timed = true, .quality = 0};
                }
                if (!need_word_timing) {
                    const int q = (has_translation(*r) ? 2 : 0) + (has_romanization(*r) ? 1 : 0);
                    if (!best.match || q > best.quality) {
                        best.match = FallbackLyrics{std::move(cand), std::move(*r)};
                        best.quality = q;
                    }
                }
            }
            co_return best;
        }
    } // namespace

    Task<std::optional<FallbackMatch>> find_fallback_stream(Env &env, const Track &target, Quality quality, bool skip_trials) {
        const std::string query = match_query(target);
        if (query.empty()) {
            co_return std::nullopt;
        }
        std::vector<SourceKey> order;
        for (const auto &entry : env.providers.entries()) {
            if (entry.source == target.source && entry.instance == target.instance) {
                continue;
            }
            if (!entry.provider->capabilities.supports_search(SearchKind::tracks)) {
                continue;
            }
            order.push_back({entry.source, entry.instance});
        }
        if (order.empty()) {
            co_return std::nullopt;
        }
        auto signed_in_end = std::ranges::stable_partition(order, [&](const SourceKey &k) {
                                 return env.signed_in(k.source, k.instance);
                             }).begin();
        const size_t signed_in_count = static_cast<size_t>(signed_in_end - order.begin());

        const NormalizedTarget norm(target);
        std::vector<Task<PlatformStream>> tasks;
        tasks.reserve(order.size());
        for (size_t i = 0; i < order.size(); ++i) {
            tasks.push_back(lookup_platform_stream(env, order[i], query, norm, quality, skip_trials, i < signed_in_count));
        }
        co_return co_await race_tasks<FallbackMatch>(std::move(tasks), [signed_in_count](auto &state, size_t index) {
            auto &slot = *state.slots[index];
            if (slot.match && slot.signed_in) {
                state.winner = std::move(slot.match);
                state.done = true;
                return;
            }
            const bool signed_in_done = std::ranges::all_of(std::span(state.slots).first(signed_in_count), [](const auto &s) {
                return s.has_value();
            });
            if (signed_in_done) {
                for (auto &s : state.slots) {
                    if (s && s->match) {
                        state.winner = std::move(s->match);
                        state.done = true;
                        return;
                    }
                }
            }
            if (state.remaining == 0) {
                state.done = true;
            }
        });
    }

    Task<std::optional<FallbackLyrics>> find_fallback_lyrics(Env &env, const Track &target, bool need_word_timing) {
        const std::string query = match_query(target);
        if (query.empty()) {
            co_return std::nullopt;
        }
        auto platform_rank = [](Source s) {
            switch (s) {
                case Source::qq:
                    return 0;
                case Source::netease:
                    return 1;
                case Source::kugou:
                    return 2;
                case Source::bodian:
                    return 3;
                case Source::qishui:
                    return 4;
                case Source::subsonic:
                    return 5;
                case Source::local:
                    return 6;
            }
            return 7;
        };
        std::vector<SourceKey> order;
        for (const auto &entry : env.providers.entries()) {
            if (entry.source == Source::local) {
                continue;
            }
            if (entry.source == target.source && entry.instance == target.instance) {
                continue;
            }
            if (!entry.provider->capabilities.supports_search(SearchKind::tracks)) {
                continue;
            }
            order.push_back({entry.source, entry.instance});
        }
        if (order.empty()) {
            co_return std::nullopt;
        }
        std::ranges::stable_sort(order, [&](const SourceKey &a, const SourceKey &b) {
            return platform_rank(a.source) < platform_rank(b.source);
        });

        const NormalizedTarget norm(target);
        std::vector<Task<PlatformLyrics>> tasks;
        tasks.reserve(order.size());
        for (const auto &key : order) {
            tasks.push_back(lookup_platform_lyrics(env, key, query, norm, need_word_timing));
        }
        co_return co_await race_tasks<FallbackLyrics>(std::move(tasks), [](auto &state, size_t index) {
            auto &slot = *state.slots[index];
            if (slot.word_timed && slot.match) {
                state.winner = std::move(slot.match);
                state.done = true;
            } else if (state.remaining == 0) {
                int best_q = -1;
                for (auto &s : state.slots) {
                    if (s && s->match && s->quality > best_q) {
                        best_q = s->quality;
                        state.winner = std::move(s->match);
                    }
                }
                state.done = true;
            }
        });
    }

} // namespace lyren
