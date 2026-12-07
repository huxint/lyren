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
        SeekState seek_;
        std::string lyric_cur_, lyric_prev_;
        double lyric_since_ = -10;
    };

} // namespace lyren
