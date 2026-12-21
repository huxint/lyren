#pragma once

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

} // namespace lyren::ui
