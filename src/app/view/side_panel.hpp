#pragma once
#include <cstdint>
#include <vector>

#include "app/view/part.hpp"

namespace lyren {

    // The panel beside the page and the stage: the play queue, or the comments on something.
    class SidePanel : public Part {
    public:
        enum class Kind : uint8_t {
            none,
            queue,
            comments
        };

        explicit SidePanel(Shell &shell)
        : Part(shell) {}

        Kind kind() const {
            return panel_;
        }
        static float width(Kind kind, float window_w = 1e9f);
        // The kind on show again, or none, closes it.
        void show(Kind kind);
        void toggle(Kind kind) {
            show(panel_ == kind ? Kind::none : kind);
        }
        // slot: the space beside the page, which grows as the panel slides in; stage: how far the stage is up.
        void draw(ui::Ui &ui, ui::Rect slot, float stage);

    private:
        struct RowMotion {
            ui::Spring y;
            ui::Spring x;
            float held_y = 0;
            int index;
            double delay_until = 0;
        };

        void queue(ui::Ui &ui, ui::Rect r);

        Kind panel_ = Kind::none, panel_last_ = Kind::queue, panel_from_ = Kind::none; // last: the one drawn while it closes
        double panel_time_ = -10;
        int drag_from_ = -1, drag_slot_ = -1, settle_idx_ = -1;
        bool dragging_ = false;
        float drag_press_y_ = 0, drag_grab_y_ = 0;
        float drag_y_ = 0, drag_last_y_ = 0, drag_vel_ = 0;
        ui::Spring drag_lift_;
        int last_current_ = -1;
        ui::Spring current_y_;
        bool current_gliding_ = false;
        double queue_last_frame_ = 0;
        uint64_t queue_version_ = 0;
        std::vector<RowMotion> row_motion_; // visible rows and those involved in a drag or the current highlight, in index order
    };

} // namespace lyren
