#pragma once
#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lyren {

    struct LyricWord {
        uint32_t start_ms, duration_ms; // exact service timestamps; up to 49 days
        uint32_t from, to;              // UTF-8 boundaries: 0 <= from <= to <= line.text.size()

        double time() const {
            return start_ms / 1000.0;
        }
        double duration() const {
            return duration_ms / 1000.0;
        }
    };
    static_assert(sizeof(LyricWord) == 16);

    enum class LyricAux : uint8_t {
        none,
        translation,
        romanization,
        both
    };

    enum class LyricAlign : uint8_t {
        center,
        left
    };

    struct LyricLine {
        double time; // finite, nonnegative seconds; lines are sorted in increasing time
        std::string text, translation, romanization;
        std::vector<LyricWord> words; // empty without word timing
    };

    // LRC with NetEase's JSON credit lines ({"t":ms,"c":[{"tx":...}]}); translation and romanization match by timestamp.
    // Word-timed lyrics (NetEase yrc: "[start,duration](start,duration,0)word…" in ms) replace the LRC lines when present.
    // Lines are sorted by time; empty ones are dropped.
    std::vector<LyricLine> parse_lyrics(std::string_view lrc, std::string_view translation = {}, std::string_view yrc = {}, std::string_view romanization = {});
    // QQ Music QRC once decoded: plain text or an XML wrapper whose LyricContent holds "[start,duration]word(start,duration)word…" lines
    // (ms, the word before its timing) among LRC tags. Translation and romanization are matched by timestamp like above.
    std::vector<LyricLine> parse_qrc(std::string_view qrc, std::string_view translation = {}, std::string_view romanization = {});
    // Uncompressed KRC: relative <offset,duration,0> word timing and optional Base64 translation/romanization payload.
    std::vector<LyricLine> parse_krc(std::string_view text);
    // LRC mixed with "[start,duration]text<start,duration>word…" absolute ms lines (Qishui).
    std::vector<LyricLine> parse_timed_lrc(std::string_view text);
    // Kuwo LRCx ("[kuwo:octal]" key with "<a,b>word" tags and "<0,0>translation" lines).
    std::vector<LyricLine> parse_kuwo(std::string_view text);

    // Index of the line playing at t, or -1 before the first.
    int lyric_at(const std::vector<LyricLine> &lines, double t);
    // Index of the last word of line started by t, or -1 before the first.
    int word_at(const LyricLine &line, double t);
    // True when any lyric line carries a translation.
    inline bool has_translation(std::span<const LyricLine> lines) {
        return std::ranges::any_of(lines, [](const LyricLine &line) {
            return !line.translation.empty();
        });
    }
    // True when any lyric line carries a romanization / transliteration.
    inline bool has_romanization(std::span<const LyricLine> lines) {
        return std::ranges::any_of(lines, [](const LyricLine &line) {
            return !line.romanization.empty();
        });
    }
    // True when any lyric line has per-word timestamps.
    inline bool has_word_timing(std::span<const LyricLine> lines) {
        return std::ranges::any_of(lines, [](const LyricLine &line) {
            return !line.words.empty();
        });
    }
    inline bool wants_translation(LyricAux aux) {
        return aux == LyricAux::translation || aux == LyricAux::both;
    }
    inline bool wants_romanization(LyricAux aux) {
        return aux == LyricAux::romanization || aux == LyricAux::both;
    }
    // Copies translation / romanization from source into target lines by timestamp when target lacks those tracks.
    void merge_lyric_aux(std::vector<LyricLine> &target, std::span<const LyricLine> source);
    // Plain text or LRC export of parsed lyrics.
    std::string format_lyrics_text(std::span<const LyricLine> lines, LyricAux aux = LyricAux::none);
    std::string format_lrc(std::span<const LyricLine> lines, LyricAux aux = LyricAux::none);

} // namespace lyren
