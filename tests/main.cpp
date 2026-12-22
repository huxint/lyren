#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <print>
#include <string>
#include <utility>

int main(int argc, char **argv) {
    // Isolate all test binaries from the user's live XDG config, cache, and state directories,
    // even when invoked directly outside ctest or test_gfx.sh.
    std::string pattern = (std::filesystem::temp_directory_path() / "lyren-tests-XXXXXX").string();
    if (!::mkdtemp(pattern.data())) {
        std::println(stderr, "Could not create the temporary test directory");
        return EXIT_FAILURE;
    }
    const std::filesystem::path root(pattern);
    std::error_code ec;
    constexpr std::array homes{std::pair{"XDG_CONFIG_HOME", "config"}, std::pair{"XDG_CACHE_HOME", "cache"}, std::pair{"XDG_STATE_HOME", "state"}};
    for (const auto &[key, name] : homes) {
        const auto dir = root / name;
        if (!std::filesystem::create_directory(dir, ec) || ::setenv(key, dir.c_str(), 1) != 0) {
            std::println(stderr, "Could not isolate {} for tests", key);
            std::filesystem::remove_all(root, ec);
            return EXIT_FAILURE;
        }
    }

    doctest::Context context(argc, argv);
    const int res = context.run();

    std::filesystem::remove_all(root, ec);
    return res;
}
