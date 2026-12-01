#pragma once
#include <cstdint>

#include "app/view/part.hpp"

namespace lyren {

    // Custom Vulkan-rendered system tray right-click popup card, shown on a wlr-layer-shell overlay surface.
    class TrayMenu : public Part {
    public:
        enum class Action : uint8_t {
            none,
            dismiss,
            show_window,
            toggle_mini,
            quit,
        };

        explicit TrayMenu(Shell &shell)
        : Part(shell) {}

        // Starts a new popup session anchored around (anchor_x, anchor_y) in output-local logical px.
        void open(float anchor_x, float anchor_y, bool has_anchor, double now);
        // Restarts the open transition clock (used when the fallback anchor timer fires).
        void restart(double now) {
            opened_at_ = now;
        }

        Action draw(ui::Ui &ui, float w, float h);
        ui::Rect card_rect() const {
            return card_;
        }

    private:
        float anchor_x_ = 0, anchor_y_ = 0;
        bool has_anchor_ = false;
        double opened_at_ = -10;
        ui::Rect card_{};
        SeekState seek_;
    };

} // namespace lyren
