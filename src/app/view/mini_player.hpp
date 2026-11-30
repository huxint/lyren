#pragma once
#include "app/view/part.hpp"

namespace lyren {

    // Compact regular-window player for keeping playback controls tucked in a screen corner.
    class MiniPlayer : public Part {
    public:
        static constexpr int width = 360;
        static constexpr int height = 136;

        explicit MiniPlayer(Shell &shell)
        : Part(shell) {}

        void draw(ui::Ui &ui, ui::Rect area);

    private:
        bool dragging_ = false;
        float drag_v_ = 0;
    };

} // namespace lyren
