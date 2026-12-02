#include "app/model/matcher.hpp"

#include <algorithm>
#include <cmath>
#include <coroutine>
#include <cstdint>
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
            for (const auto &a : track_artists(t)) {
                auto norm = normalize_key(strip_brackets(a.name));
                if (!norm.empty() && !std::ranges::contains(out, norm)) {
                    out.push_back(std::move(norm));
                }
            }
            if (out.empty()) {
                if (auto norm = normalize_key(strip_brackets(t.artist)); !norm.empty()) {
                    out.push_back(std::move(norm));
                }
            }
            return out;
        }
    } // namespace

    std::string match_query(const Track &target) {
        std::string q(trim(target.title));
        const auto artists = track_artists(target);
        if (!artists.empty() && !trim(artists.front().name).empty()) {
            if (!q.empty()) {
                q += ' ';
            }
            q += trim(artists.front().name);
        } else if (const auto a = trim(target.artist); !a.empty()) {
            if (!q.empty()) {
                q += ' ';
            }
            q += a;
        }
        return q;
    }

    MatchScore score_match(const Track &target, const Track &candidate) {
        // Never cross studio tracks with live, remix, instrumental, cover, or sped-up variants.
        if (version_flags(target.title, target.alias) != version_flags(candidate.title, candidate.alias)) {
            return {};
        }

        int duration_diff = 0;
        if (target.duration > 0 && candidate.duration > 0) {
            duration_diff = std::abs(static_cast<int>(target.duration) - static_cast<int>(candidate.duration));
            if (duration_diff > 6) {
                return {.acceptable = false, .score = 0, .duration_diff = duration_diff};
            }
        }

        const std::string t_full = normalize_key(target.title);
        const std::string c_full = normalize_key(candidate.title);
        const std::string t_base = normalize_key(strip_brackets(target.title));
        const std::string c_base = normalize_key(strip_brackets(candidate.title));
        const std::string t_key = t_base.empty() ? t_full : t_base;
        const std::string c_key = c_base.empty() ? c_full : c_base;
        if (t_key.empty() || c_key.empty()) {
            return {};
        }

        int score = 0;
        bool exact_title = false;
        if (!t_full.empty() && t_full == c_full) {
            score += 60;
            exact_title = true;
        } else if (t_key == c_key) {
            score += 52;
            exact_title = true;
        } else if (loose_contains(t_key, c_key)) {
            score += 34;
        } else {
            return {};
        }

        const auto t_artists = normalized_artists(target);
        const auto c_artists = normalized_artists(candidate);
        if (t_artists.empty()) {
            if (!exact_title) {
                return {};
            }
            score += 10;
        } else {
            if (c_artists.empty()) {
                return {};
            }
            const std::string c_joined = normalize_key(candidate.artist);
            const std::string t_joined = normalize_key(target.artist);
            size_t matched = 0;
            bool primary_matched = false;
            for (size_t i = 0; i < t_artists.size(); ++i) {
                const std::string &ta = t_artists[i];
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
            if (matched == 0 && !t_joined.empty()) {
                const bool reverse_hit = std::ranges::any_of(c_artists, [&](const std::string &ca) {
                    return ca.size() >= 2 && t_joined.contains(ca);
                });
                if (reverse_hit) {
                    matched = 1;
                }
            }
            if (matched == 0) {
                return {};
            }
            if (matched == t_artists.size() && t_artists.size() == c_artists.size()) {
                score += 40;
            } else if (primary_matched || matched * 2 >= t_artists.size()) {
                score += 30;
            } else {
                score += 20;
            }
        }

        if (!target.album.empty() && !candidate.album.empty()) {
            const std::string t_alb = normalize_key(strip_brackets(target.album));
            const std::string c_alb = normalize_key(strip_brackets(candidate.album));
            if (!t_alb.empty() && t_alb == c_alb) {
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
        int best_score = -1;
        std::optional<Track> best;
        for (const auto &cand : res->tracks) {
            if (const auto m = score_match(target, cand); m.acceptable && m.score > best_score) {
                best_score = m.score;
                best = cand;
            }
        }
        co_return best;
    }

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
        std::ranges::stable_partition(order, [&](const SourceKey &k) {
            return env.signed_in(k.source, k.instance);
        });

        for (const auto &key : order) {
            Provider &provider = env.provider(key.source, key.instance);
            auto res = co_await provider.search(query, SearchKind::tracks, 0, 10);
            if (!res || res->tracks.empty()) {
                continue;
            }
            std::vector<std::pair<int, size_t>> ranked;
            ranked.reserve(res->tracks.size());
            for (size_t i = 0; i < res->tracks.size(); ++i) {
                if (const auto m = score_match(target, res->tracks[i]); m.acceptable) {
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
                    co_return FallbackMatch{std::move(cand), std::move(*stream)};
                }
            }
        }
        co_return std::nullopt;
    }

    namespace {
        struct PlatformLyrics {
            std::optional<FallbackLyrics> match;
            bool word_timed = false;
            int quality = -1;
        };

        Task<PlatformLyrics> lookup_platform_lyrics(Env &env, SourceKey key, const std::string &query, const Track &target, bool need_word_timing) {
            Provider &provider = env.provider(key.source, key.instance);
            auto res = co_await provider.search(query, SearchKind::tracks, 0, 10);
            if (!res || res->tracks.empty()) {
                co_return PlatformLyrics{};
            }
            std::vector<std::pair<int, size_t>> ranked;
            ranked.reserve(res->tracks.size());
            for (size_t i = 0; i < res->tracks.size(); ++i) {
                const auto m = score_match(target, res->tracks[i]);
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

        struct LyricFanOut {
            std::vector<std::optional<PlatformLyrics>> slots;
            size_t remaining = 0;
            std::optional<FallbackLyrics> winner;
            bool done = false;
            std::coroutine_handle<> caller;

            std::coroutine_handle<> finish(size_t index, PlatformLyrics res) {
                slots[index] = std::move(res);
                --remaining;
                if (!done && slots[index]->word_timed && slots[index]->match) {
                    winner = std::move(slots[index]->match);
                    done = true;
                } else if (!done && remaining == 0) {
                    int best_q = -1;
                    for (auto &slot : slots) {
                        if (slot && slot->match && slot->quality > best_q) {
                            best_q = slot->quality;
                            winner = std::move(slot->match);
                        }
                    }
                    done = true;
                }
                return done && caller ? std::exchange(caller, {}) : std::noop_coroutine();
            }
        };

        struct LyricBranch {
            struct promise_type {
                LyricFanOut *state = nullptr;
                size_t index = 0;
                PlatformLyrics result;
                LyricBranch get_return_object() {
                    return LyricBranch{std::coroutine_handle<promise_type>::from_promise(*this)};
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
                void return_value(PlatformLyrics v) noexcept {
                    result = std::move(v);
                }
                void unhandled_exception() {
                    std::terminate();
                }
            };

            std::coroutine_handle<promise_type> h;
            explicit LyricBranch(std::coroutine_handle<promise_type> handle) noexcept
            : h(handle) {}
            LyricBranch(LyricBranch &&o) noexcept
            : h(std::exchange(o.h, {})) {}
            LyricBranch(const LyricBranch &) = delete;
            LyricBranch &operator=(const LyricBranch &) = delete;
            ~LyricBranch() {
                if (h) {
                    h.destroy();
                }
            }
            void start(LyricFanOut &state, size_t index) {
                h.promise().state = &state;
                h.promise().index = index;
                h.resume();
            }
        };

        LyricBranch run_lyric_branch(Task<PlatformLyrics> task) {
            co_return co_await std::move(task);
        }
    } // namespace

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

        LyricFanOut state;
        state.slots.resize(order.size());
        state.remaining = order.size();
        std::vector<LyricBranch> branches;
        branches.reserve(order.size());
        for (const auto &key : order) {
            branches.push_back(run_lyric_branch(lookup_platform_lyrics(env, key, query, target, need_word_timing)));
        }

        struct Wait {
            LyricFanOut &state;
            std::vector<LyricBranch> &branches;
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

} // namespace lyren
