#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "media/lyrics.hpp"
#include "sys/bus.hpp"
#include "sys/config.hpp"

namespace lyren {

    // Current CLOCK_MONOTONIC timestamp in microseconds (matches GLib.get_monotonic_time()).
    int64_t monotonic_us_now();

    struct LyricsClock {
        bool advancing = false; // true iff audio output is actively advancing (playing and not buffering)
        int64_t position_us = 0;
        double rate = 1.0;
        int64_t monotonic_us = 0;
    };

    struct LyricsBusState {
        struct Style {
            int32_t lines = 2;
            LyricAlign align = LyricAlign::center;
            double font_size = 30.0;
            std::string font_family;
            std::string sung_color;    // resolved "#rrggbbaa"
            std::string text_color;    // resolved "#rrggbbaa"
            std::string outline_color; // resolved "#rrggbbaa"
            std::string accent_color;  // resolved "#rrggbbaa"
            double opacity = 1.0;
            bool auto_hide = false;
            bool island_progress = true;
            bool island_translation = false;
            bool operator==(const Style &) const = default;
        };

        bool enabled = false;
        bool island = false;
        LyricAux aux = LyricAux::none;
        std::string title;
        std::string artist;
        int64_t duration_us = 0;
        bool liked = false;
        bool can_like = false;
        bool loading = false;
        int32_t offset_ms = 0;
        // Local change tokens (not exposed as D-Bus properties) used to detect track switches and line reloads.
        double track_at = 0;
        uint64_t lyrics_serial = 0;
        Style style;
        LyricsClock clock;
    };

    // lyren.Lyrics D-Bus interface on /org/mpris/MediaPlayer2: publishes structured lyrics
    // (including word-level timestamps) and monotonic clock anchors for external presenters
    // such as the GNOME Shell extension (which owns lyren.LyricsPresenter on the session bus).
    class LyricsBus {
    public:
        static constexpr const char *presenter_bus_name = "lyren.LyricsPresenter";

        struct Handlers {
            std::move_only_function<void(bool enabled)> set_enabled;
            std::move_only_function<void(bool island)> set_island;
            std::move_only_function<void()> cycle_aux;
            std::move_only_function<void()> toggle_like;
            std::move_only_function<void(int32_t delta_ms)> adjust_offset;
            std::move_only_function<void()> show_window;
            std::move_only_function<LyricsClock()> live_clock;
            std::move_only_function<void(bool available)> on_presenter_changed;
        };

        static std::unique_ptr<LyricsBus> create(Bus &bus, Handlers h);
        ~LyricsBus() = default;
        LyricsBus(const LyricsBus &) = delete;
        LyricsBus &operator=(const LyricsBus &) = delete;

        bool presenter_available() const {
            return presenter_available_;
        }
        bool presenter_pending() const {
            return presenter_pending_;
        }

        // Diffs against the last published state and emits PropertiesChanged only for changed properties.
        void update(const LyricsBusState &state, std::span<const LyricLine> lines);
        // Forces a Clock property change notification (e.g. immediately after an audio seek settles).
        void sync_clock(const LyricsClock &clock);
        // Emits Clock only if `clock` diverged from the extrapolated anchor (e.g. buffering stall/resume or drift).
        void check_clock(const LyricsClock &clock);

    private:
        friend struct LyricsBusCalls;
        LyricsBus(Bus &bus, Handlers h)
        : bus_(bus),
          h_(std::move(h)) {}

        void set_presenter_state(bool available, bool notify_always);

        Bus &bus_;
        Handlers h_;
        LyricsBusState state_;
        std::vector<LyricLine> lines_;
        bool lines_synced_ = false;
        bool emitting_ = false;
        bool presenter_available_ = false;
        bool presenter_pending_ = true;
        SdBusSlot slot_;
        SdBusSlot watcher_slot_;
        SdBusSlot check_slot_;
    };

} // namespace lyren
