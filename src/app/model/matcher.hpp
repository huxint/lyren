#pragma once
#include <optional>
#include <string>

#include "app/env.hpp"
#include "media/provider.hpp"
#include "media/types.hpp"

namespace lyren {

    // Confidence of matching a candidate track from another platform against a target track.
    struct MatchScore {
        bool acceptable = false;
        int score = 0;
        int duration_diff = 0; // absolute seconds difference when both durations are known
    };

    struct FallbackMatch {
        Track track;
        Stream stream;
    };

    struct FallbackLyrics {
        Track track;
        std::vector<LyricLine> lines;
    };

    struct LyricCandidate {
        Track track;
        std::vector<LyricLine> lines;
        bool word_timed = false;
        bool has_translation = false;
        bool has_romanization = false;
    };

    // Compact search query for cross-platform lookup ("<title> <primary artist>").
    std::string match_query(const Track &target);

    // Scores candidate against target using title, artist overlap, version qualifiers, and duration tolerance (<= 6 s).
    MatchScore score_match(const Track &target, const Track &candidate);

    // Finds the highest-scoring acceptable match on a specific target platform.
    Task<std::optional<Track>> find_best_match(Env &env, const Track &target, SourceKey target_source);

    // Searches other registered platforms for a playable stream matching target.
    Task<std::optional<FallbackMatch>> find_fallback_stream(Env &env, const Track &target, Quality quality, bool skip_trials);

    // Strictly matches target on other online platforms to fill missing lyrics or upgrade to word-timed lyrics.
    Task<std::optional<FallbackLyrics>> find_fallback_lyrics(Env &env, const Track &target, bool need_word_timing);

    // Searches all online platforms for selectable lyric candidates matching target.
    Task<std::vector<LyricCandidate>> find_lyric_candidates(Env &env, const Track &target);

} // namespace lyren
