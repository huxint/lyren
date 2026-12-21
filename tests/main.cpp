#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>
#include <string>

int main(int argc, char **argv) {
    // Isolate all test binaries from the user's live XDG config, cache, and state directories,
    // even when invoked directly outside ctest or test_gfx.sh.
    std::string pattern = (std::filesystem::temp_directory_path() / "lyren-tests-XXXXXX").string();
    std::filesystem::path root;
    if (::mkdtemp(pattern.data()) != nullptr) {
        root = pattern;
        const auto cfg = root / "config", cache = root / "cache", state = root / "state";
        std::error_code ec;
        std::filesystem::create_directories(cfg, ec);
        std::filesystem::create_directories(cache, ec);
        std::filesystem::create_directories(state, ec);
        ::setenv("XDG_CONFIG_HOME", cfg.c_str(), 1);
        ::setenv("XDG_CACHE_HOME", cache.c_str(), 1);
        ::setenv("XDG_STATE_HOME", state.c_str(), 1);
    }

    doctest::Context context(argc, argv);
    const int res = context.run();

    if (!root.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
    return res;
}
