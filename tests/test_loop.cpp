#include <doctest/doctest.h>

#include <sys/eventfd.h>
#include <unistd.h>

#include <thread>
#include <memory>
#include <vector>

#include "core/loop.hpp"
#include "core/task.hpp"

using namespace lyren;

TEST_CASE("posted deferred and timed work can transfer exclusive ownership") {
    Loop loop;
    int result = 0;
    std::thread::id ran_on;
    auto value = std::make_unique<int>(42);
    std::thread sender([&loop, &result, &ran_on, value = std::move(value)]() mutable {
        loop.post([&loop, &result, &ran_on, value = std::move(value)]() mutable {
            ran_on = std::this_thread::get_id();
            loop.defer([&loop, &result, value = std::move(value)]() mutable {
                loop.after(1ms, [&loop, &result, value = std::move(value)] {
                    result = *value;
                    loop.quit();
                });
            });
        });
    });
    sender.join();
    loop.run();
    CHECK(result == 42);
    CHECK(ran_on == std::this_thread::get_id());
}

TEST_CASE("concurrent posts and posts from a running callback all reach the loop exactly once") {
    Loop loop;
    constexpr int producers = 4, count = 500;
    int completed = 0;
    auto finish = [&] {
        if (++completed == producers * count * 2) {
            loop.quit();
        }
    };
    std::vector<std::jthread> threads;
    for (int p = 0; p < producers; ++p) {
        threads.emplace_back([&] {
            for (int i = 0; i < count; ++i) {
                loop.post([&] {
                    finish();
                    loop.post(finish);
                });
            }
        });
    }
    auto timeout = loop.after(3s, [&] {
        loop.quit();
    });
    loop.run();
    loop.cancel(timeout);
    threads.clear();
    CHECK(completed == producers * count * 2);
}

TEST_CASE("cancelling the earliest timer does not wake the loop at its old deadline") {
    Loop loop;
    int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    int wakeups = 0;
    loop.set_poll_hook({.fd = fd, .after = [&](bool) {
                            ++wakeups;
                        }});
    auto cancelled = loop.at(Clock::now() - 1s, [] {});
    loop.after(100ms, [&] {
        loop.quit();
    });
    loop.cancel(cancelled);
    loop.run();
    close(fd);
    CHECK(wakeups == 1);
}

TEST_CASE("quitting in the before-poll hook cancels the prepared read without waiting") {
    Loop loop;
    int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    bool prepared = false, waited = false;
    loop.set_poll_hook({.fd = fd,
                        .before =
                            [&] {
                                prepared = true;
                                loop.quit();
                            },
                        .after =
                            [&](bool readable) {
                                CHECK_FALSE(readable);
                                prepared = false;
                            }});
    loop.after(20ms, [&] {
        waited = true;
    });
    loop.run();
    close(fd);
    CHECK_FALSE(prepared);
    CHECK_FALSE(waited);
}

TEST_CASE("destroying suspended tasks cancels sleep and both branches cleanly") {
    Loop loop;
    bool woke_a = false, woke_b = false;
    int destroyed = 0;
    struct Guard {
        int &n;
        ~Guard() {
            ++n;
        }
    };
    auto make_branch = [&](bool &woke) -> Task<int> {
        Guard g{destroyed};
        co_await lyren::sleep{loop, 1ns};
        woke = true;
        co_return 1;
    };
    {
        auto joined = both(make_branch(woke_a), make_branch(woke_b));
        joined.await_suspend({}).resume();
        CHECK(destroyed == 0);
    }
    CHECK(destroyed == 2);
    loop.after(1ns, [&] {
        loop.quit();
    });
    loop.run();
    CHECK_FALSE(woke_a);
    CHECK_FALSE(woke_b);
}
