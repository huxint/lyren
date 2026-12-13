#pragma once
#include <sys/epoll.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <flat_map>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace lyren {

    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;

    // Single-threaded epoll loop. Everything except post() must be called from the loop thread.
    class Loop {
    public:
        using FdHandler = std::move_only_function<void(uint32_t events)>;
        using TimerId = uint64_t;

        Loop();
        ~Loop();
        Loop(const Loop &) = delete;
        Loop &operator=(const Loop &) = delete;

        void watch(int fd, uint32_t events, FdHandler fn);
        void modify_watch(int fd, uint32_t events);
        void unwatch(int fd);

        TimerId at(Clock::time_point when, std::move_only_function<void() &> fn);
        TimerId after(Clock::duration d, std::move_only_function<void() &> fn) {
            return at(Clock::now() + d, std::move(fn));
        }
        void cancel(TimerId id);

        // Runs fn on the loop thread; safe to call from any thread.
        void post(std::move_only_function<void() &> fn);
        // Runs fn once before the loop next sleeps.
        void defer(std::move_only_function<void() &> fn);

        // For wl_display: before() runs right before sleeping (prepare_read + flush); after(readable) runs after
        // waking or cancelling the wait, before any other handler, so a prepared read is never held while handlers run.
        struct PollHook {
            int fd = -1;
            std::move_only_function<void() &> before;
            std::move_only_function<void(bool readable)> after;
        };
        void set_poll_hook(PollHook hook);
        void set_poll_hook_write(bool want_write);

        void run();
        void quit() {
            running_ = false;
        }

    private:
        struct TimerEntry {
            Clock::time_point when;
            TimerId id;
            bool operator>(const TimerEntry &o) const noexcept {
                return when > o.when;
            }
        };

        void prune_timers();
        void arm_timer();
        void run_timers();
        void run_posted();

        int epoll_;
        int timerfd_;
        int eventfd_;
        bool running_ = false;
        uint32_t dispatching_ = 0;
        std::flat_map<int, std::unique_ptr<FdHandler>> watches_;
        std::vector<std::unique_ptr<FdHandler>> dead_watches_;
        std::vector<TimerEntry> timer_heap_;
        std::unordered_map<TimerId, std::move_only_function<void() &>> timers_;
        Clock::time_point armed_deadline_ = Clock::time_point::max();
        TimerId next_timer_ = 1;
        std::vector<std::move_only_function<void() &>> deferred_;
        std::vector<std::move_only_function<void() &>> deferred_scratch_;
        std::mutex post_mutex_;
        std::vector<std::move_only_function<void() &>> posted_;
        std::vector<std::move_only_function<void() &>> posted_scratch_;
        std::array<epoll_event, 16> events_{};
        PollHook hook_;
        bool hook_write_ = false;
    };

} // namespace lyren
