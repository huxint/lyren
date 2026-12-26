#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "sys/bus.hpp"

namespace lyren {

    // What the desktop sees of the player.
    struct MprisState {
        enum class Status : uint8_t {
            stopped,
            playing,
            paused
        };
        Status status = Status::stopped;
        std::string track;                          // object path naming the track; empty without one
        std::string title, artist, album, art, url; // art: cover URL; url: share or file:// URL
        std::vector<std::string> artists;           // multi-artist array for xesam:artist
        double length = 0;                          // s
        double volume = 0;                          // the volume slider, 0..1
        double rate = 1.0;                          // playback speed, 0.5..2.0
        bool loop_one = false, shuffle = false;
        bool can_play = false, can_next = false, can_prev = false, can_seek = false;
    };

    // org.mpris.MediaPlayer2 at /org/mpris/MediaPlayer2: Plasma's media controls, media keys and the lock screen. The
    // same object takes lyren.Instance methods from CLI invocations.
    class Mpris {
    public:
        struct Handlers {
            std::move_only_function<void(std::string_view token)> raise; // empty token: MPRIS Raise, nothing to hand over
            std::move_only_function<void(std::span<const std::string> uris)> open_uris;
            std::move_only_function<void()> toggle_lyrics;
            std::move_only_function<void()> quit, play, pause, toggle, stop, next, previous;
            std::move_only_function<void(double)> seek; // absolute, s
            std::move_only_function<void(double)> volume;
            std::move_only_function<void(double)> rate;
            std::move_only_function<void(bool)> loop_one, shuffle;
            std::move_only_function<double()> position;
        };

        // Registers the object, then takes the well-known name; null when another process holds the name.
        static std::unique_ptr<Mpris> create(Bus &bus, Handlers h);
        ~Mpris() = default;
        Mpris(const Mpris &) = delete;
        Mpris &operator=(const Mpris &) = delete;

        // Announces the properties that differ from the last state.
        void update(const MprisState &s);
        void seeked(double position);

    private:
        friend struct MprisCalls;
        Mpris(Bus &bus, Handlers h)
        : bus_(bus),
          h_(std::move(h)) {}

        Bus &bus_;
        Handlers h_;
        MprisState state_;
        std::array<SdBusSlot, 3> slots_;
    };

    enum class RemoteCommand : uint8_t {
        toggle,
        next,
        previous,
        lyrics
    };

    // Sends a lightweight playback or desktop-lyrics command to an already-running Lyren instance.
    bool send_remote_command(Bus &bus, RemoteCommand cmd);

    // A second launch hands the launcher's activation token (and optional URIs) to the running lyren. True when one
    // answered.
    bool hand_over_to_running(Bus &bus, std::span<const std::string> uris = {});

    // True when an instance currently owns org.mpris.MediaPlayer2.lyren on the session bus.
    bool instance_running(Bus &bus);

} // namespace lyren
