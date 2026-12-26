#pragma once
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "app/view/part.hpp"
#include "audio/spool.hpp"

namespace lyren {

    // Bottom playback console: track info (or active sleep timer on stage) on the left, transport and progress string
    // in the middle, and playback/panel tools plus volume on the right. Immersive fullscreen keeps only secondary
    // lyrics and volume on the right.
    class PlayerBar : public Part {
    public:
        // The strip the window gives it, and the margin the console keeps inside the strip.
        static constexpr float height = 88, margin = 8;
        struct Layout {
            ui::Rect card;    // the console
            ui::Rect left;    // song info on pages; active sleep timer on the stage
            ui::Rect cover;   // the current song's cover
            ui::Rect caption; // its title and artist, the heart at their right end
            ui::Rect centre;  // the transport and the string
            ui::Rect tools;
        };
        static Layout layout(ui::Rect strip);

        explicit PlayerBar(Shell &shell)
        : Part(shell) {}

        // stage: how far the now-playing stage is up; chrome: visibility factor (fades during fullscreen idle).
        void draw(ui::Ui &ui, ui::Rect strip, float stage, float chrome = 1.f);
        // Display name of the active stream's granted quality tier, or the configured tier before a stream loads.
        std::string_view quality_label() const;
        // Opens the audio quality picker menu anchored at (x, y).
        void open_quality_menu(ui::Ui &ui, float x, float y);

    private:
        void stage_left(ui::Ui &ui, ui::Rect r, float stage);
        void transport(ui::Ui &ui, ui::Rect r);
        // The song as a string: played up to where it stands, plucked where it is let go. above: where the note about
        // the time under the pointer may stand, clear of the console.
        void string(ui::Ui &ui, ui::Rect r, float above, float stage);
        void tools(ui::Ui &ui, ui::Rect r, float stage);
        void open_sleep_menu(ui::Ui &ui, ui::Rect anchor);

        // Per-digit odometer state for the stage sleep countdown, indexed right-to-left so length shifts stay aligned.
        struct SleepRoller {
            static constexpr size_t max_slots = 12;
            struct Slot {
                char prev = '\0';
                double since = -10.0;
                float dir = -1.f;
            };
            std::array<char, max_slots> chars{};
            size_t len = 0;
            std::array<Slot, max_slots> slots{};
            int last_sec = -1;
            double last_seen = -10.0;

            void reset() {
                chars = {};
                len = 0;
                slots = {};
                last_sec = -1;
                last_seen = -10.0;
            }
        };

        bool dragging_ = false, dragged_ = false;
        float press_x_ = 0;
        float drag_v_ = 0; // normalized song position, [0, 1]
        std::vector<audio::Ranges::Span> buffered_;
        double pluck_time_ = -10;
        float pluck_at_ = 0;
        bool preview_shown_ = false;
        std::string preview_lyric_, preview_prev_;
        double preview_lyric_since_ = -10.0;
        SleepRoller sleep_roller_;
    };

} // namespace lyren
