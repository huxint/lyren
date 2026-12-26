#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "sys/bus.hpp"

namespace lyren {

    struct EmbeddedExtensionFile {
        std::string_view name;
        std::string_view content;
    };

    // Embedded files from contrib/gnome-shell/lyren-lyrics@huxint.github.io (generated at build time).
    std::span<const EmbeddedExtensionFile> gnome_extension_files();

    // Manages the bundled GNOME Shell desktop lyrics extension on sessions without wlr-layer-shell:
    // installs/updates/removes files under $XDG_DATA_HOME/gnome-shell/extensions/ and controls
    // enable/disable/uninstall via the org.gnome.Shell.Extensions D-Bus interface.
    class GnomeExtension {
    public:
        static constexpr std::string_view uuid = "lyren-lyrics@huxint.github.io";

        enum class Status : uint8_t {
            unavailable,   // org.gnome.Shell.Extensions is not on the session bus
            not_installed, // extension is neither on disk nor known to GNOME Shell
            relogin,       // files installed on disk, awaiting GNOME Shell restart (Wayland first install)
            disabled,      // recognized by GNOME Shell, currently disabled
            enabled,       // recognized by GNOME Shell, currently active
            error,         // GNOME Shell reported a load or runtime error
        };

        struct Handlers {
            std::move_only_function<void()> on_change;
            std::move_only_function<void(std::string message, bool is_error)> on_notice;
            std::move_only_function<void(bool active)> on_toggled;
        };

        // `install_root` and `bus_name` default to the user GNOME extensions directory and org.gnome.Shell.Extensions;
        // tests pass overrides for isolated D-Bus/filesystem verification.
        static std::unique_ptr<GnomeExtension> create(Bus &bus, Handlers h, std::filesystem::path install_root = {}, std::string bus_name = "org.gnome.Shell.Extensions");
        ~GnomeExtension() = default;
        GnomeExtension(const GnomeExtension &) = delete;
        GnomeExtension &operator=(const GnomeExtension &) = delete;

        bool available() const {
            return shell_available_;
        }
        Status status() const {
            return status_;
        }
        bool busy() const {
            return busy_;
        }
        bool outdated() const {
            return outdated_;
        }
        bool installed_in_user_dir() const {
            return on_disk_;
        }
        const std::string &error_detail() const {
            return error_detail_;
        }

        void refresh();
        void install();
        void set_enabled(bool on);
        void uninstall();
        // Best-effort synchronous UninstallExtension call on shutdown/purge so GNOME Shell drops its enabled-extensions entry.
        static void uninstall_sync(Bus &bus, std::string_view bus_name = "org.gnome.Shell.Extensions");

    private:
        friend struct GnomeExtCalls;
        GnomeExtension(Bus &bus, Handlers h, std::filesystem::path ext_dir, std::filesystem::path pending_flag, std::string bus_name)
        : bus_(bus),
          h_(std::move(h)),
          ext_dir_(std::move(ext_dir)),
          pending_flag_(std::move(pending_flag)),
          bus_name_(std::move(bus_name)) {}

        void scan_disk();
        std::string write_files();
        void remove_user_files();
        void set_pending_enable(bool on);
        bool has_pending_enable() const;
        void set_shell_available(bool available);
        void apply_shell_state(bool known, int state, std::string err);
        void call_enable(bool from_install);
        void call_disable();
        void call_uninstall();
        void notify_change();
        void notify(std::string msg, bool is_error = false);

        Bus &bus_;
        Handlers h_;
        std::filesystem::path ext_dir_;
        std::filesystem::path pending_flag_;
        std::string bus_name_;
        Status status_ = Status::unavailable;
        std::string error_detail_;
        bool shell_available_ = false;
        bool on_disk_ = false;
        bool outdated_ = false;
        bool busy_ = false;

        SdBusSlot owner_slot_;
        SdBusSlot check_slot_;
        SdBusSlot state_sig_slot_;
        SdBusSlot query_slot_;
        SdBusSlot action_slot_;
    };

} // namespace lyren
