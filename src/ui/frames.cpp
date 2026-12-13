#include "ui/frames.hpp"

#include <cmath>

namespace lyren::ui {

    Frames::Frames(Loop &loop, std::move_only_function<bool()> frame_pending, std::move_only_function<void()> render)
    : loop_(loop),
      pending_(std::move(frame_pending)),
      render_(std::move(render)) {}

    Frames::~Frames() {
        loop_.cancel(pace_timer_);
        loop_.cancel(wake_timer_);
    }

    void Frames::request(bool pace_unpaced) {
        dirty_ = true;
        if (scheduled_ || pending_()) {
            return;
        }
        // High-Hz pointer motion over static areas skips presenting (pending_() stays false); pace redundant
        // CPU rebuilds to unpaced_period_ while keeping clicks, keys, scrolls, and first motion immediate.
        if (pace_unpaced && last_render_ != Clock::time_point{}) {
            const auto due = last_render_ + unpaced_period_;
            if (Clock::now() < due) {
                if (!pace_timer_) {
                    pace_timer_ = loop_.at(due, [this] {
                        pace_timer_ = 0;
                        request();
                    });
                }
                return;
            }
        }
        if (pace_timer_) {
            loop_.cancel(pace_timer_);
            pace_timer_ = 0;
        }
        schedule();
    }

    void Frames::frame_done() {
        if (dirty_ && !scheduled_) {
            schedule();
        }
    }

    void Frames::reset() {
        dirty_ = false;
        last_render_ = {};
        loop_.cancel(pace_timer_);
        loop_.cancel(wake_timer_);
        pace_timer_ = wake_timer_ = 0;
    }

    void Frames::schedule() {
        scheduled_ = true;
        loop_.defer([this] {
            scheduled_ = false;
            render_();
        });
    }

    bool Frames::begin() {
        if (!dirty_ || pending_()) {
            return false;
        }
        dirty_ = false;
        last_render_ = Clock::now();
        loop_.cancel(pace_timer_);
        loop_.cancel(wake_timer_);
        pace_timer_ = wake_timer_ = 0;
        return true;
    }

    void Frames::after(const Ui &ui, Clock::time_point frame_start, Clock::time_point epoch, int max_fps) {
        constexpr auto unpaced_fallback = std::chrono::nanoseconds(1'000'000'000 / 120);
        unpaced_period_ = max_fps > 0 ? std::chrono::nanoseconds(1'000'000'000 / max_fps) : unpaced_fallback;
        if (ui.needs_redraw()) {
            request();
        } else if (ui.animating()) {
            // When the previous render skipped presenting an identical frame, no wl_surface_frame is in flight to
            // pace us; fall back to a timer instead of re-entering loop_.defer() in a tight spin.
            constexpr auto lead = std::chrono::nanoseconds(1'500'000);
            const auto period = max_fps > 0 ? std::chrono::nanoseconds(1'000'000'000 / max_fps) : (pending_() ? std::chrono::nanoseconds(0) : unpaced_fallback);
            const auto due = frame_start + (period > lead && pending_() ? period - lead : period);
            if (pending_() && Clock::now() >= due) {
                request();
            } else {
                const auto wake = std::max(due, Clock::now() + std::chrono::milliseconds(1));
                pace_timer_ = loop_.at(wake, [this] {
                    pace_timer_ = 0;
                    request();
                });
            }
        } else if (std::isfinite(ui.wake_at())) {
            auto at = epoch + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(ui.wake_at()));
            wake_timer_ = loop_.at(at, [this] {
                wake_timer_ = 0;
                request();
            });
        }
    }

} // namespace lyren::ui
