#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace lyren::paths {

    // Accepts a native path, ~/path, or a percent-encoded file URI.
    std::filesystem::path expand_user_path(std::string_view input);
    // Formats a native path as a percent-encoded RFC 8089 file:// URI.
    std::string file_uri(const std::filesystem::path &path);

    // XDG base directories with a "lyren" subdirectory; created on first use.
    std::filesystem::path config_dir();
    std::filesystem::path state_dir();
    std::filesystem::path cache_dir();
    inline constexpr const char *gnome_extension_uuid = "lyren-lyrics@huxint.github.io";

    // XDG_DATA_HOME (default ~/.local/share), without creating it or adding a subdirectory.
    std::filesystem::path data_home();
    // Exact directories owned by Lyren (without creating them), used for full uninstall cleanup.
    struct UserDataDirs {
        std::filesystem::path config;
        std::filesystem::path state;
        std::filesystem::path cache;
        std::filesystem::path gnome_extension;
    };
    UserDataDirs user_data_dirs();
    // Removes a file, directory tree, or symlink (unlinking symlinks without touching their target).
    // Returns true if the path was removed or did not exist.
    bool remove_path(const std::filesystem::path &path);
    // Removes all Lyren-owned directories (unlinking symlinks without deleting symlink targets).
    bool remove_user_data_dirs(const UserDataDirs &dirs);
    // XDG user export directories with a "Lyren" subdirectory (not created until written to).
    std::filesystem::path pictures_dir();
    std::filesystem::path music_dir();
    // Atomically creates a new unique timestamped file in dir using exclusive creation (never overwrites).
    // Returns the created filename on success, or an empty string on error.
    std::string save_unique_file(const std::filesystem::path &dir, std::string_view prefix, std::string_view ext, std::string_view bytes);
    // Atomically writes bytes to a temp sibling and renames it over path. Returns an empty string on success, or an error description.
    std::string atomic_write_file(const std::filesystem::path &path, std::string_view bytes);

} // namespace lyren::paths
