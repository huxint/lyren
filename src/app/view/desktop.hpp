#pragma once
#include <array>
#include <cmath>
#include <string>
#include <vector>

#include "app/desktop_snap.hpp"
#include "app/state.hpp"
#include "app/view/part.hpp"

namespace lyren {

    // Lyrics on the desktop, outside the window: floating lines, or an island hanging from the top of the screen. The
    // overlay reserves no workspace and never takes keyboard focus.
    class DesktopLyrics : public Part {
    public:
        DesktopLyrics(Shell &shell, const SavedState &saved);

        bool enabled() const {
            return enabled_;
        }
        bool is_island() const {
            return is_island_;
        }
        // True once disabled and the exit fade has finished.
        bool overlay_closed() const {
            return !enabled_ && !overlay_closing_;
        }
        void set_enabled(bool enabled);
        void set_island(bool island);
        void save(SavedStateView &to) const;
        void invalidate_text_layout() {
            for (auto &text : island_.text) {
                text.wrapped.clear();
            }
        }
        // The overlay's content on a surface w by h; returns where it takes input.
        ui::Rect draw(ui::Ui &ui, float w, float h);
        // On the desktop a drag repositions the overlay. In settings it stays centered in the preview.
        ui::Rect island(ui::Ui &ui, ui::Rect area, bool movable);
        ui::Rect floating(ui::Ui &ui, ui::Rect area, bool movable);

    private:
        // The line on show and the one it replaced, for the change between them.
        struct ShownLine {
            std::string text, roma, trans;
            bool timed = false;
        };
        struct LineChange {
            ShownLine shown, prev;
            double since = -10, prev_since = -10;
        };
        struct FloatingLines {
            struct Pose {
                float y = 0, alpha = 0, scale = 1, focus = 0;
                Pose mix(Pose to, float k) const {
                    return {std::lerp(y, to.y, k), std::lerp(alpha, to.alpha, k), std::lerp(scale, to.scale, k), std::lerp(focus, to.focus, k)};
                }
            };
            std::array<ShownLine, 2> shown, prev;
            std::array<Pose, 2> pose, from; // row-relative positions survive promotion and interrupted transitions
            int line = -2;
            uint64_t serial = 0;
            bool advance = false;
            double since = -10;
            float duration = 620;
        };

        struct FloatingState {
            float x = 0, bottom = 48; // offset from centre, height above bottom
            DesktopSnap snap;
            bool locked = false, dragging = false, visible = false;
            float grab_x = 0, grab_y = 0;
            std::array<FloatingLines, 2> lines; // in the settings preview, and on the desktop
        };

        struct IslandText {
            LineChange line;
            float wrapped_width = 0;
            uint8_t wrapped_feat = 0;
            std::vector<std::string_view> wrapped; // slices of line.shown.text
        };

        struct IslandState {
            float x = 0, y = 10; // offset from centre and top edge
            DesktopSnap snap;
            bool moving = false, dragged = false;
            float grab_x = 0, grab_y = 0, from_x = 0, from_y = 0;
            bool seeking = false;
            float seek_v = 0;               // normalized song position, [0, 1]
            std::array<IslandText, 2> text; // in the settings preview, and on the desktop
        };

        // The lyrics to show and the time in them. With nothing playing, settings previews two sample lines, the first
        // of them half sung, so that its colours, size and alignment have words to act on.
        std::pair<const std::vector<LyricLine> &, double> shown_lyrics(bool movable);
        // Handles scroll-wheel volume adjustment on the overlay and draws a transient volume pill.
        void handle_scroll_volume(ui::Ui &ui, ui::Rect panel, bool enabled);
        void draw_volume_pill(ui::Ui &ui, float center, float y);
        // A line of floating lyrics, outlined; a word-timed live line lights up from color to rest as it is sung.
        void floating_text(ui::Ui &ui, float anchor, float baseline, std::string_view text, const LyricLine *live, double now, float size, float max_width, ui::Color color,
                           ui::Color rest, float focus, LyricAlign align = LyricAlign::center, uint8_t features = 0, float outline_scale = 1.f);

        bool enabled_ = false, is_island_ = false, overlay_closing_ = false;
        float overlay_alpha_ = 0.f;
        FloatingState floating_;
        IslandState island_;
        double volume_shown_at_ = -10, volume_first_at_ = -10;
        std::vector<ui::Painter::Lift> lyric_lifts_; // the wave under a word-timed line
        std::vector<LyricLine> sample_;
    };

} // namespace lyren
