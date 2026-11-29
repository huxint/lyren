#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

#include "core/task.hpp"

using namespace lyren;

namespace {

    template <class T>
    Task<Result<T>> later(Loop &loop, Result<T> result) {
        co_await lyren::sleep{loop, 1ms};
        co_return result;
    }

    template <class T>
    Task<void> collect(Loop &loop, Task<Result<T>> task, Result<T> &out) {
        out = co_await std::move(task);
        loop.quit();
    }

} // namespace

TEST_CASE("ok() unwraps move-only values, short-circuits errors, and destroys coroutine locals") {
    struct Guard {
        int &destroyed;
        ~Guard() {
            ++destroyed;
        }
    };
    Loop loop;
    int destroyed = 0;
    std::vector<int> order;

    auto pipeline = [&](bool fail_first, bool fail_void) -> Task<Result<std::unique_ptr<int>>> {
        Guard g{destroyed};
        auto a =
            co_await ok(co_await later(loop, fail_first ? Result<std::unique_ptr<int>>{std::unexpected("first failed")} : Result<std::unique_ptr<int>>{std::make_unique<int>(20)}));
        order.push_back(1);
        co_await ok(co_await later(loop, fail_void ? Result<void>{std::unexpected("void failed")} : Result<void>{}));
        const int b = co_await ok(Result<int>{22});
        *a += b;
        order.push_back(2);
        co_return a;
    };

    SUBCASE("success path preserves order, move-only ownership, and local cleanup") {
        Result<std::unique_ptr<int>> out = std::unexpected("pending");
        spawn(collect(loop, pipeline(false, false), out));
        loop.run();
        REQUIRE(out);
        CHECK(**out == 42);
        CHECK(order == std::vector{1, 2});
        CHECK(destroyed == 1);
    }

    SUBCASE("error in value step short-circuits and destroys locals") {
        Result<std::unique_ptr<int>> out = std::unexpected("pending");
        spawn(collect(loop, pipeline(true, false), out));
        loop.run();
        REQUIRE_FALSE(out);
        CHECK(out.error() == "first failed");
        CHECK(order.empty());
        CHECK(destroyed == 1);
    }

    SUBCASE("error in void step short-circuits and destroys locals") {
        Result<std::unique_ptr<int>> out = std::unexpected("pending");
        spawn(collect(loop, pipeline(false, true), out));
        loop.run();
        REQUIRE_FALSE(out);
        CHECK(out.error() == "void failed");
        CHECK(order == std::vector{1});
        CHECK(destroyed == 1);
    }

    SUBCASE("a named task releases its locals before the caller handles the error") {
        auto observe = [&]() -> Task<void> {
            auto task = pipeline(true, false);
            const auto result = co_await task;
            CHECK_FALSE(result);
            CHECK(destroyed == 1);
            loop.quit();
        };
        spawn(observe());
        loop.run();
    }

    SUBCASE("short-circuit works inside both()") {
        Result<std::pair<Result<std::unique_ptr<int>>, Result<std::unique_ptr<int>>>> out = std::unexpected("pending");
        auto run_both = [&]() -> Task<Result<std::pair<Result<std::unique_ptr<int>>, Result<std::unique_ptr<int>>>>> {
            co_return co_await both(pipeline(true, false), pipeline(false, false));
        };
        spawn(collect(loop, run_both(), out));
        loop.run();
        REQUIRE(out);
        CHECK_FALSE(out->first);
        CHECK(out->first.error() == "first failed");
        REQUIRE(out->second);
        CHECK(**out->second == 42);
        CHECK(destroyed == 2);
    }
}
