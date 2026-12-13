#pragma once
#include <functional>

#include "core/loop.hpp"
#include "ui/ui.hpp"

namespace lyren::ui {

    // When one surface draws. A change draws at the next chance, but never before the compositor's frame callback;
    // animation frames are capped at render.max_fps; a frame can also be due at a set time.
    class Frames {
    public:
        Frames(Loop &loop, std::move_only_function<bool()> frame_pending, std::move_only_function<void()> render);
        ~Frames();
        Frames(const Frames &) = delete;
        Frames &operator=(const Frames &) = delete;

        void request(bool pace_unpaced = false);
        void frame_done();
        void reset();
        // At the start of render: false when there is nothing to draw or the last frame is still on its way.
        bool begin();
        // At the end of render: schedules the next frame from what the UI asked for.
        void after(const Ui &ui, Clock::time_point frame_start, Clock::time_point epoch, int max_fps);

    private:
        void schedule();

        Loop &loop_;
        std::move_only_function<bool()> pending_;
        std::move_only_function<void()> render_;
        bool dirty_ = true, scheduled_ = false;
        Loop::TimerId pace_timer_ = 0, wake_timer_ = 0;
        Clock::time_point last_render_{};
        Clock::duration unpaced_period_{std::chrono::nanoseconds(1'000'000'000 / 120)};
    };

} // namespace lyren::ui
