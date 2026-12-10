#pragma once
#include <string>

#include "app/desktop_snap.hpp"
#include "app/state.hpp"
#include "app/view/part.hpp"

namespace lyren {

    // Compact mini player, floating on top via wlr-layer-shell (or an independent toplevel when unavailable).
    class MiniPlayer : public Part {
    public:
        static constexpr int width = 360;
        static constexpr int height = 136;

        MiniPlayer(Shell &shell, const SavedState &saved);

        bool dragging() const {
            return dragging_;
        }
        const std::string &output() const {
            return output_;
        }
        void set_output(std::string name);
        void cancel_drag() {
            dragging_ = false;
        }
        void save(SavedStateView &to) const;

        void draw(ui::Ui &ui, ui::Rect area);
        // Draws the floating card inside a full-output layer surface; returns the pointer input rect.
        ui::Rect draw_overlay(ui::Ui &ui, float surface_w, float surface_h);

    private:
        SeekState seek_;
        std::string lyric_cur_, lyric_prev_;
        double lyric_since_ = -10;
        float x_ = 0, y_ = 0;
        DesktopSnap snap_{DesktopAnchor::end, DesktopAnchor::end};
        std::string output_;
        bool dragging_ = false;
        float grab_x_ = 0, grab_y_ = 0;
    };

} // namespace lyren
