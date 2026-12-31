#include "app/model/matcher.hpp"

#include <algorithm>
#include <cmath>
#include <coroutine>
#include <cstdint>
#include <inplace_vector>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "core/string_map.hpp"
#include "core/utf8.hpp"
#include "local/local.hpp"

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

        bool eq_ci(std::string_view raw, std::string_view lower) {
            if (raw.size() != lower.size()) {
                return false;
            }
            for (size_t i = 0; i < raw.size(); ++i) {
                if (ascii_fold(static_cast<unsigned char>(raw[i])) != static_cast<unsigned char>(lower[i])) {
                    return false;
                }
            }
            return true;
        }

        // Single-pass scan for version qualifiers (exact word-boundary match for ASCII keywords + CJK tags).
        uint8_t version_flags_one(std::string_view s) {
            uint8_t flags = 0;
            const size_t n = s.size();
            for (size_t i = 0; i < n;) {
                const auto c = static_cast<unsigned char>(s[i]);
                if (c < 0x80) {
                    if (!is_ascii_alnum(c)) {
                        ++i;
                        continue;
                    }
                    const size_t start = i++;
                    while (i < n && is_ascii_alnum(static_cast<unsigned char>(s[i]))) {
                        ++i;
                    }
                    const std::string_view w = s.substr(start, i - start);
                    const unsigned char c0 = ascii_fold(c);
                    switch (w.size()) {
                        case 2:
                            if (c0 == 'd' && ascii_fold(static_cast<unsigned char>(w[1])) == 'j') {
                                flags |= ver_remix;
                            }
                            break;
                        case 3:
                            if (c0 == 'm' && eq_ci(w, "mix")) {
                                flags |= ver_remix;
                            } else if (c0 == 'o' && eq_ci(w, "off") && i + 6 <= n && s[i] == ' ' && eq_ci(s.substr(i + 1, 5), "vocal") &&
                                       (i + 6 == n || !is_ascii_alnum(static_cast<unsigned char>(s[i + 6])))) {
                                flags |= ver_instrumental;
                            }
                            break;
                        case 4:
                            if (c0 == 'l' && eq_ci(w, "live")) {
                                flags |= ver_live;
                            } else if (c0 == 'i' && eq_ci(w, "inst")) {
                                flags |= ver_instrumental;
                            } else if (c0 == 's' && eq_ci(w, "sped") && i + 3 <= n && s[i] == ' ' && eq_ci(s.substr(i + 1, 2), "up") &&
                                       (i + 3 == n || !is_ascii_alnum(static_cast<unsigned char>(s[i + 3])))) {
                                flags |= ver_speed;
                            }
                            break;
                        case 5:
                            if (c0 == 'c' && eq_ci(w, "cover")) {
                                flags |= ver_cover;
                            } else if (c0 == 'r' && eq_ci(w, "remix")) {
                                flags |= ver_remix;
                            }
                            break;
                        case 6:
                            if (c0 == 'm' && eq_ci(w, "mashup")) {
                                flags |= ver_remix;
                            } else if (c0 == 's' && eq_ci(w, "slowed")) {
                                flags |= ver_speed;
                            }
                            break;
                        case 7:
                            if (c0 == 'c' && eq_ci(w, "concert")) {
                                flags |= ver_live;
                            } else if (c0 == 'b' && eq_ci(w, "bootleg")) {
                                flags |= ver_remix;
                            } else if (c0 == 'k' && eq_ci(w, "karaoke")) {
                                flags |= ver_instrumental;
                            }
                            break;
                        case 9:
                            if (c0 == 'u' && eq_ci(w, "unplugged")) {
                                flags |= ver_live;
                            } else if (c0 == 'n' && eq_ci(w, "nightcore")) {
                                flags |= ver_speed;
                            }
                            break;
                        case 12:
                            if (c0 == 'i' && eq_ci(w, "instrumental")) {
                                flags |= ver_instrumental;
                            }
                            break;
                        default:
                            break;
                    }
                    continue;
                }
                const std::string_view tail = s.substr(i);
                if (c >= 0xe4 && c <= 0xe9 && tail.size() >= 6) {
                    if (tail.starts_with("现场") || tail.starts_with("演唱会")) {
                        flags |= ver_live;
                    } else if (tail.starts_with("电音版")) {
                        flags |= ver_remix;
                    } else if (tail.starts_with("伴奏") || tail.starts_with("纯音乐") || tail.starts_with("消音")) {
                        flags |= ver_instrumental;
                    } else if (tail.starts_with("翻唱")) {
                        flags |= ver_cover;
                    } else if (tail.starts_with("变速") || tail.starts_with("加速版") || tail.starts_with("降调")) {
                        flags |= ver_speed;
                    }
                }
                // Advance to next UTF-8 codepoint.
                i += (c < 0xe0) ? 2 : (c < 0xf0) ? 3 : 4;
                if (i > n) {
                    break;
                }
            }
            return flags;
        }

        uint8_t version_flags(std::string_view title, std::string_view alias) {
            return version_flags_one(title) | version_flags_one(alias);
        }

        // Single-pass normalizer: optionally strips bracketed qualifiers, strips ASCII/CJK punctuation, lowercases ASCII.
        void normalize_into(std::string &out, std::string_view input, bool strip_br = false) {
            static constexpr std::u32string_view cjk_punct = U"，。！？·’‘“”—～：；、　《》";
            out.clear();
            int depth = 0;
            for (size_t i = 0; i < input.size();) {
                const auto c = static_cast<unsigned char>(input[i]);
                if (strip_br) {
                    if (c == '(' || c == '[') {
                        ++depth;
                        ++i;
                        continue;
                    }
                    if (c == ')' || c == ']') {
                        depth = std::max(0, depth - 1);
                        ++i;
                        continue;
                    }
                    if (c == 0xef && i + 2 < input.size()) {
                        const std::string_view tri = input.substr(i, 3);
                        if (tri == "（" || tri == "【") {
                            ++depth;
                            i += 3;
                            continue;
                        }
                        if (tri == "）" || tri == "】") {
                            depth = std::max(0, depth - 1);
                            i += 3;
                            continue;
                        }
                    }
                    if (depth > 0) {
                        ++i;
                        continue;
                    }
                }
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

        // Packed normalized artist list in a single contiguous buffer + span offsets (1 alloc max, zero per-artist allocs).
        struct ArtistBag {
            struct Span {
                uint32_t offset, len;
            };
            static_assert(std::is_trivially_copyable_v<Span> && std::is_trivially_default_constructible_v<Span>);

            std::string buf;
            std::inplace_vector<Span, 12> spans;

            bool empty() const {
                return spans.empty();
            }
            size_t size() const {
                return spans.size();
            }
            std::string_view at(size_t i) const {
                return std::string_view(buf).substr(spans[i].offset, spans[i].len);
            }
        };

        void fill_normalized_artists(ArtistBag &out, const Track &t, std::string &scratch) {
            out.buf.clear();
            out.spans.clear();
            auto push_unique = [&](std::string_view raw) {
                if (out.spans.size() >= out.spans.capacity()) {
                    return;
                }
                normalize_into(scratch, raw, true);
                if (scratch.empty()) {
                    return;
                }
                for (size_t i = 0; i < out.spans.size(); ++i) {
                    if (out.at(i) == scratch) {
                        return;
                    }
                }
                const auto off = static_cast<uint32_t>(out.buf.size());
                out.buf.append(scratch);
                out.spans.push_back({off, static_cast<uint32_t>(scratch.size())});
            };
            for_each_track_artist(t, [&](std::string_view, std::string_view name) {
                push_unique(name);
            });
            if (out.empty()) {
                push_unique(t.artist);
            }
        }

        // Pre-normalized target metadata reused across all candidates in a search result.
        struct NormalizedTarget {
            uint8_t flags = 0;
            uint32_t duration = 0;
            std::string full_title;
            std::string title_key;
            ArtistBag artists;
            std::string joined_artist;
            std::string album_key;

            NormalizedTarget() = default;
            explicit NormalizedTarget(const Track &t) {
                std::string scratch;
                assign(t, version_flags(t.title, t.alias), scratch);
            }

            void assign(const Track &t, uint8_t target_flags, std::string &scratch) {
                flags = target_flags;
                duration = t.duration;
                normalize_into(full_title, t.title, false);
                normalize_into(title_key, t.title, true);
                if (title_key.empty()) {
                    title_key = full_title;
                }
                fill_normalized_artists(artists, t, scratch);
                normalize_into(joined_artist, t.artist, false);
                if (t.album.empty()) {
                    album_key.clear();
                } else {
                    normalize_into(album_key, t.album, true);
                }
            }
        };

        struct MatchScratch {
            std::string full;
            std::string base;
            std::string joined;
            std::string scratch;
            ArtistBag artists;
        };

        MatchScore score_against(const NormalizedTarget &target, const Track &candidate, MatchScratch &sc, uint8_t cand_flags) {
            if (candidate.entitlement == Entitlement::unplayable) {
                return {};
            }
            int duration_diff = 0;
            if (target.duration > 0 && candidate.duration > 0) {
                const uint32_t diff = target.duration > candidate.duration ? target.duration - candidate.duration : candidate.duration - target.duration;
                if (diff > 6) {
                    return {.acceptable = false, .score = 0, .duration_diff = static_cast<int>(std::min<uint32_t>(diff, std::numeric_limits<int>::max()))};
                }
                duration_diff = static_cast<int>(diff);
            }

            // Never cross studio tracks with live, remix, instrumental, cover, or sped-up variants.
            if (target.flags != cand_flags) {
                return {};
            }

            if (target.title_key.empty()) {
                return {};
            }
            normalize_into(sc.full, candidate.title, false);
            normalize_into(sc.base, candidate.title, true);
            const std::string &c_key = sc.base.empty() ? sc.full : sc.base;
            if (c_key.empty()) {
                return {};
            }

            int score = 0;
            bool exact_title = false;
            if (!target.full_title.empty() && target.full_title == sc.full) {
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

            fill_normalized_artists(sc.artists, candidate, sc.scratch);
            if (target.artists.empty()) {
                if (!exact_title) {
                    return {};
                }
                score += 10;
            } else {
                if (sc.artists.empty()) {
                    return {};
                }
                normalize_into(sc.joined, candidate.artist, false);
                size_t matched = 0;
                bool primary_matched = false;
                for (size_t i = 0; i < target.artists.size(); ++i) {
                    const std::string_view ta = target.artists.at(i);
                    bool hit = (!sc.joined.empty() && ta.size() >= 2 && sc.joined.contains(ta));
                    for (size_t j = 0; !hit && j < sc.artists.size(); ++j) {
                        const std::string_view ca = sc.artists.at(j);
                        hit = ta == ca || loose_contains(ta, ca);
                    }
                    if (hit) {
                        ++matched;
                        if (i == 0) {
                            primary_matched = true;
                        }
                    }
                }
                if (matched == 0 && !target.joined_artist.empty()) {
                    for (size_t j = 0; j < sc.artists.size(); ++j) {
                        const std::string_view ca = sc.artists.at(j);
                        if (ca.size() >= 2 && target.joined_artist.contains(ca)) {
                            matched = 1;
                            break;
                        }
                    }
                }
                if (matched == 0) {
                    return {};
                }
                if (matched == target.artists.size() && target.artists.size() == sc.artists.size()) {
                    score += 40;
                } else if (primary_matched || matched * 2 >= target.artists.size()) {
                    score += 30;
                } else {
                    score += 20;
                }
            }

            if (!target.album_key.empty() && !candidate.album.empty()) {
                normalize_into(sc.scratch, candidate.album, true);
                if (target.album_key == sc.scratch) {
                    score += 8;
                }
            }
            if (target.duration > 0 && candidate.duration > 0) {
                score += (6 - duration_diff) * 2;
            }
            if (candidate.entitlement == Entitlement::free) {
                score += 4;
            } else if (candidate.entitlement == Entitlement::vip) {
                score += 2;
            }
            return {.acceptable = true, .score = score, .duration_diff = duration_diff};
        }

        MatchScore score_against(const NormalizedTarget &target, const Track &candidate, MatchScratch &sc) {
            return score_against(target, candidate, sc, version_flags(candidate.title, candidate.alias));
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
        if (target.duration > 0 && candidate.duration > 0) {
            const uint32_t diff = target.duration > candidate.duration ? target.duration - candidate.duration : candidate.duration - target.duration;
            if (diff > 6) {
                return {.acceptable = false, .score = 0, .duration_diff = static_cast<int>(std::min<uint32_t>(diff, std::numeric_limits<int>::max()))};
            }
        }
        const uint8_t tf = version_flags(target.title, target.alias);
        const uint8_t cf = version_flags(candidate.title, candidate.alias);
        if (tf != cf) {
            return {};
        }
        thread_local NormalizedTarget norm;
        thread_local MatchScratch sc;
        norm.assign(target, tf, sc.scratch);
        return score_against(norm, candidate, sc, cf);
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
        MatchScratch sc;
        int best_score = -1;
        std::optional<Track> best;
        for (const auto &cand : res->tracks) {
            if (const auto m = score_against(norm, cand, sc); m.acceptable && m.score > best_score) {
                best_score = m.score;
                best = cand;
            }
        }
        co_return best;
    }

    namespace {
        std::inplace_vector<size_t, 2> top_matches(const NormalizedTarget &norm, std::span<const Track> tracks, bool strict = false) {
            std::inplace_vector<std::pair<int, size_t>, 16> ranked;
            MatchScratch sc;
            for (size_t i = 0; i < tracks.size() && ranked.size() < ranked.capacity(); ++i) {
                const auto m = score_against(norm, tracks[i], sc);
                if (m.acceptable && (!strict || (m.score >= 70 && m.duration_diff <= 4))) {
                    ranked.emplace_back(m.score, i);
                }
            }
            std::ranges::stable_sort(ranked, [](const auto &a, const auto &b) {
                return a.first > b.first;
            });
            std::inplace_vector<size_t, 2> out;
            for (size_t k = 0; k < std::min<size_t>(ranked.size(), out.capacity()); ++k) {
                out.push_back(ranked[k].second);
            }
            return out;
        }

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
            for (size_t idx : top_matches(norm, res->tracks)) {
                Track cand = res->tracks[idx];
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
            PlatformLyrics best;
            // Strict matching so cross-platform lyrics stay synchronized with the playing track.
            for (size_t idx : top_matches(norm, res->tracks, true)) {
                Track cand = res->tracks[idx];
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
        const NormalizedTarget norm(target);
        if (target.source != Source::local && env.local && !env.local->empty()) {
            int offset = 0;
            do {
                const Batch res = env.local->search(query, SearchKind::tracks, offset, 100);
                for (size_t idx : top_matches(norm, res.tracks)) {
                    Track cand = res.tracks[idx];
                    if (auto stream = co_await env.local->stream(cand)) {
                        co_return FallbackMatch{std::move(cand), std::move(*stream)};
                    }
                }
                offset = res.next_offset;
            } while (offset >= 0);
        }
        std::vector<SourceKey> order;
        for (const auto &entry : env.providers.entries()) {
            if (entry.source == target.source && entry.instance == target.instance) {
                continue;
            }
            if (!entry.provider->capabilities.supports_search(SearchKind::tracks)) {
                continue;
            }
            if (entry.source == Source::subsonic && !entry.provider->logged_in()) {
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
                default:
                    return 6;
            }
        };
        std::vector<SourceKey> order;
        for (const auto &entry : env.providers.entries()) {
            if (entry.source == target.source && entry.instance == target.instance) {
                continue;
            }
            if (!entry.provider->capabilities.supports_search(SearchKind::tracks)) {
                continue;
            }
            if (entry.source == Source::subsonic && !entry.provider->logged_in()) {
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

    Task<std::vector<LyricCandidate>> find_lyric_candidates(Env &env, const Track &target) {
        const std::string query = match_query(target);
        std::vector<SourceKey> sources;
        for (const auto &entry : env.providers.entries()) {
            if (entry.source == Source::subsonic && !entry.provider->logged_in()) {
                continue;
            }
            if (!entry.provider->capabilities.supports_search(SearchKind::tracks) && !(entry.source == target.source && entry.instance == target.instance)) {
                continue;
            }
            sources.push_back({entry.source, entry.instance});
        }
        const NormalizedTarget norm(target);
        auto fetch_for_source = [&](SourceKey sk) -> Task<std::vector<LyricCandidate>> {
            std::vector<LyricCandidate> found;
            Provider &provider = env.provider(sk.source, sk.instance);
            std::vector<Track> to_try;
            if (sk.source == target.source && sk.instance == target.instance && !target.id.empty()) {
                to_try.push_back(target);
            }
            if (!query.empty() && provider.capabilities.supports_search(SearchKind::tracks)) {
                if (auto res = co_await provider.search(query, SearchKind::tracks, 0, 6); res && !res->tracks.empty()) {
                    std::vector<std::pair<int, size_t>> ranked;
                    MatchScratch sc;
                    for (size_t i = 0; i < res->tracks.size(); ++i) {
                        if (same(res->tracks[i], target)) {
                            continue;
                        }
                        if (const auto m = score_against(norm, res->tracks[i], sc); m.acceptable && m.score >= 55 && m.duration_diff <= 8) {
                            ranked.emplace_back(m.score, i);
                        }
                    }
                    std::ranges::stable_sort(ranked, [](const auto &a, const auto &b) {
                        return a.first > b.first;
                    });
                    const size_t cap = to_try.empty() ? 2 : 1;
                    for (size_t k = 0; k < std::min(ranked.size(), cap); ++k) {
                        to_try.push_back(std::move(res->tracks[ranked[k].second]));
                    }
                }
            }
            for (auto &cand : to_try) {
                auto r = co_await provider.lyrics(cand);
                if (!r || r->empty()) {
                    continue;
                }
                const bool wt = has_word_timing(*r);
                const bool tr_has = has_translation(*r);
                const bool rm_has = has_romanization(*r);
                found.push_back({.track = std::move(cand), .lines = std::move(*r), .word_timed = wt, .has_translation = tr_has, .has_romanization = rm_has});
            }
            co_return found;
        };
        std::vector<Task<std::vector<LyricCandidate>>> tasks;
        tasks.reserve(sources.size() + (target.source == Source::local && env.local && !target.id.empty() ? 1 : 0));
        if (target.source == Source::local && env.local && !target.id.empty()) {
            tasks.push_back([](local::LocalLibrary *local, Track self) -> Task<std::vector<LyricCandidate>> {
                std::vector<LyricCandidate> found;
                if (auto r = co_await local->lyrics(self); r && !r->empty()) {
                    const bool wt = has_word_timing(*r);
                    const bool tr_has = has_translation(*r);
                    const bool rm_has = has_romanization(*r);
                    found.push_back({.track = std::move(self), .lines = std::move(*r), .word_timed = wt, .has_translation = tr_has, .has_romanization = rm_has});
                }
                co_return found;
            }(env.local, target));
        }
        for (const auto &sk : sources) {
            tasks.push_back(fetch_for_source(sk));
        }
        auto batches = co_await when_all(std::move(tasks));
        std::vector<LyricCandidate> out;
        for (auto &batch : batches) {
            out.append_range(std::views::as_rvalue(batch));
        }
        std::ranges::stable_sort(out, [&](const LyricCandidate &a, const LyricCandidate &b) {
            const bool a_self = same(a.track, target);
            const bool b_self = same(b.track, target);
            if (a_self != b_self) {
                return a_self > b_self;
            }
            if (a.word_timed != b.word_timed) {
                return a.word_timed > b.word_timed;
            }
            const int aq = (a.has_translation ? 2 : 0) + (a.has_romanization ? 1 : 0);
            const int bq = (b.has_translation ? 2 : 0) + (b.has_romanization ? 1 : 0);
            return aq > bq;
        });
        co_return out;
    }

} // namespace lyren
