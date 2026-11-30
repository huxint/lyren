#pragma once
#include <doctest/doctest.h>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>

namespace lyren::test {
    class ScopedEnv {
    public:
        ScopedEnv(const char *name, const char *value)
        : name_(name) {
            if (const char *old = std::getenv(name)) {
                previous_ = old;
            }
            REQUIRE(setenv(name, value, 1) == 0);
        }
        ~ScopedEnv() {
            if (previous_) {
                setenv(name_, previous_->c_str(), 1);
            } else {
                unsetenv(name_);
            }
        }
        ScopedEnv(const ScopedEnv &) = delete;
        ScopedEnv &operator=(const ScopedEnv &) = delete;

    private:
        const char *name_;
        std::optional<std::string> previous_;
    };

    struct TempDir {
        std::filesystem::path path;
        TempDir() {
            auto pattern = (std::filesystem::temp_directory_path() / "lyren-test-XXXXXX").string();
            REQUIRE(::mkdtemp(pattern.data()) != nullptr);
            path = std::move(pattern);
        }
        ~TempDir() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    };
} // namespace lyren::test
