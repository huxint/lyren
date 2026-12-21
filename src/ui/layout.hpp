#pragma once
#include <algorithm>

#include "ui/ui.hpp"

namespace lyren::ui {

    // Dead-band breakpoint switch: prevents layout ping-pong while dragging a window across a threshold.
    struct Hysteresis {
        bool active = false;
        bool initialized = false;

        bool update(float value, float threshold, float band = 12.f, bool below = false, bool reset = false) {
            if (reset || !initialized) {
                initialized = true;
                active = below ? (value < threshold) : (value >= threshold);
            } else if (value >= threshold + band) {
                active = !below;
            } else if (value < threshold - band) {
                active = below;
            }
            return active;
        }

        void reset() {
            initialized = false;
        }
    };

    // Zero-allocation horizontal cursor over a Rect for aligned button bars and headers.
    struct HStack {
        Rect r;
        float gap = 0.f;

        Rect take_left(float w) {
            Rect s = cut_left(r, w);
            cut_left(r, gap);
            return s;
        }
        Rect take_right(float w) {
            Rect s = cut_right(r, w);
            cut_right(r, gap);
            return s;
        }
        Rect rest() const {
            return r;
        }
    };

    // Zero-allocation vertical cursor over a Rect for stacked sections and forms.
    struct VStack {
        Rect r;
        float gap = 0.f;

        Rect take_top(float h) {
            Rect s = cut_top(r, h);
            cut_top(r, gap);
            return s;
        }
        Rect take_bottom(float h) {
            Rect s = cut_bottom(r, h);
            cut_bottom(r, gap);
            return s;
        }
        Rect rest() const {
            return r;
        }
    };

} // namespace lyren::ui
