#include "sys/gnome_extension.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <ranges>
#include <system_error>
#include <utility>

#include "core/i18n.hpp"
#include "core/log.hpp"
#include "sys/paths.hpp"

namespace lyren {

    namespace {
        constexpr const char *ext_obj_path = "/org/gnome/Shell/Extensions";
        constexpr const char *ext_iface = "org.gnome.Shell.Extensions";

        // GNOME Shell ExtensionState values (misc/extensionUtils.js).
        constexpr int ext_state_active = 1;
        constexpr int ext_state_inactive = 2;
        constexpr int ext_state_error = 3;
        constexpr int ext_state_out_of_date = 4;
        constexpr int ext_state_initialized = 6;
        constexpr int ext_state_uninstalled = 99;

        bool read_variant_int(sd_bus_message *m, int &out) {
            const char *contents = nullptr;
            if (sd_bus_message_peek_type(m, nullptr, &contents) <= 0 || !contents) {
                sd_bus_message_skip(m, "v");
                return false;
            }
            const std::string_view sig(contents);
            if (sig == "d") {
                double v = 0;
                if (sd_bus_message_read(m, "v", "d", &v) > 0) {
                    out = static_cast<int>(std::lround(v));
                    return true;
                }
            } else if (sig == "i") {
                int32_t v = 0;
                if (sd_bus_message_read(m, "v", "i", &v) > 0) {
                    out = v;
                    return true;
                }
            } else if (sig == "u") {
                uint32_t v = 0;
                if (sd_bus_message_read(m, "v", "u", &v) > 0) {
                    out = static_cast<int>(v);
                    return true;
                }
            } else {
                sd_bus_message_skip(m, "v");
            }
            return false;
        }

        bool file_matches(const std::filesystem::path &path, std::string_view expected) {
            std::error_code ec;
            if (std::filesystem::file_size(path, ec) != expected.size() || ec) {
                return false;
            }
            std::ifstream in(path, std::ios::binary);
            if (!in) {
                return false;
            }
            std::string actual(expected.size(), '\0');
            return in.read(actual.data(), static_cast<std::streamsize>(actual.size())) && actual == expected;
        }
    } // namespace

    struct GnomeExtCalls {
        static GnomeExtension &self(void *u) {
            return *static_cast<GnomeExtension *>(u);
        }

        static int on_name_has_owner(sd_bus_message *m, void *u, sd_bus_error *) {
            GnomeExtension &e = self(u);
            e.check_slot_.reset();
            int has = 0;
            if (!sd_bus_message_is_method_error(m, nullptr)) {
                sd_bus_message_read(m, "b", &has);
            }
            e.set_shell_available(has != 0);
            return 0;
        }

        static int on_state_changed(sd_bus_message *, void *u, sd_bus_error *) {
            GnomeExtension &e = self(u);
            if (e.shell_available_) {
                e.refresh();
            }
            return 0;
        }

        static int on_get_info(sd_bus_message *m, void *u, sd_bus_error *) {
            GnomeExtension &e = self(u);
            e.query_slot_.reset();
            if (sd_bus_message_is_method_error(m, nullptr)) {
                e.apply_shell_state(false, 0, {});
                return 0;
            }
            bool known = false;
            int state = 0;
            std::string err;
            if (sd_bus_message_enter_container(m, 'a', "{sv}") > 0) {
                while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                    known = true;
                    const char *k = nullptr;
                    sd_bus_message_read_basic(m, 's', &k);
                    const std::string_view key = k ? k : "";
                    if (key == "state") {
                        read_variant_int(m, state);
                    } else if (key == "error") {
                        const char *s = nullptr;
                        if (sd_bus_message_read(m, "v", "s", &s) > 0 && s) {
                            err = s;
                        }
                    } else {
                        sd_bus_message_skip(m, "v");
                    }
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
            }
            e.apply_shell_state(known, state, std::move(err));
            return 0;
        }

        static int on_enable_reply(sd_bus_message *m, void *u, sd_bus_error *, bool from_install) {
            GnomeExtension &e = self(u);
            e.action_slot_.reset();
            e.busy_ = false;
            int ok = 0;
            const bool dbus_err = sd_bus_message_is_method_error(m, nullptr) || sd_bus_message_read(m, "b", &ok) < 0;
            if (!dbus_err && ok) {
                e.set_pending_enable(false);
                e.status_ = GnomeExtension::Status::enabled;
                e.error_detail_.clear();
                if (e.h_.on_toggled) {
                    e.h_.on_toggled(true);
                }
                e.refresh();
                return 0;
            }
            if (from_install) {
                // On Wayland, GNOME Shell only discovers newly added extension directories on session start.
                e.set_pending_enable(true);
                e.status_ = GnomeExtension::Status::relogin;
                e.notify(std::string(tr("GNOME Shell extension installed; log out and back in to activate")));
                e.notify_change();
                return 0;
            }
            e.notify(std::string(tr("Failed to enable GNOME Shell extension")), true);
            e.refresh();
            return 0;
        }

        static int on_enable_install(sd_bus_message *m, void *u, sd_bus_error *err) {
            return on_enable_reply(m, u, err, true);
        }

        static int on_enable_direct(sd_bus_message *m, void *u, sd_bus_error *err) {
            return on_enable_reply(m, u, err, false);
        }

        static int on_disable_reply(sd_bus_message *m, void *u, sd_bus_error *) {
            GnomeExtension &e = self(u);
            e.action_slot_.reset();
            e.busy_ = false;
            if (sd_bus_message_is_method_error(m, nullptr)) {
                e.notify(std::string(tr("Failed to disable GNOME Shell extension")), true);
            } else if (e.h_.on_toggled) {
                e.h_.on_toggled(false);
            }
            e.refresh();
            return 0;
        }

        static int on_uninstall_reply(sd_bus_message *, void *u, sd_bus_error *) {
            GnomeExtension &e = self(u);
            e.action_slot_.reset();
            e.busy_ = false;
            e.remove_user_files();
            if (e.h_.on_toggled) {
                e.h_.on_toggled(false);
            }
            e.notify(std::string(tr("GNOME Shell extension uninstalled")));
            e.refresh();
            return 0;
        }
    };

    using GC = GnomeExtCalls;

    std::unique_ptr<GnomeExtension> GnomeExtension::create(Bus &bus, Handlers h, std::filesystem::path install_root, std::string bus_name) {
        if (!bus.get()) {
            return nullptr;
        }
        const bool custom_root = !install_root.empty();
        if (!custom_root) {
            install_root = paths::data_home() / "gnome-shell" / "extensions";
        }
        std::filesystem::path ext_dir = install_root / std::string(uuid);
        std::filesystem::path pending_flag = custom_root ? (install_root / ".lyren-pending-enable") : (paths::state_dir() / "gnome-extension-pending");

        std::unique_ptr<GnomeExtension> ext(new GnomeExtension(bus, std::move(h), std::move(ext_dir), std::move(pending_flag), std::move(bus_name)));
        ext->scan_disk();

        ext->owner_slot_ = bus.watch_owner(ext->bus_name_, [p = ext.get()](std::string_view, std::string_view new_owner) {
            p->check_slot_.reset();
            p->set_shell_available(!new_owner.empty());
        });

        const std::string rule = std::format("type='signal',path='{}',interface='{}',member='ExtensionStateChanged',arg0='{}'", ext_obj_path, ext_iface, uuid);
        sd_bus_add_match_async(bus.get(), std::out_ptr(ext->state_sig_slot_), rule.c_str(), GC::on_state_changed, nullptr, ext.get());

        if (sd_bus_call_method_async(bus.get(), std::out_ptr(ext->check_slot_), "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                                     GC::on_name_has_owner, ext.get(), "s", ext->bus_name_.c_str()) < 0) {
            ext->set_shell_available(false);
        }
        bus.arm();
        return ext;
    }

    void GnomeExtension::scan_disk() {
        std::error_code ec;
        const auto st = std::filesystem::status(ext_dir_, ec);
        on_disk_ = !ec && std::filesystem::is_directory(st) && std::filesystem::is_regular_file(ext_dir_ / "metadata.json", ec);
        outdated_ = false;
        if (!on_disk_) {
            return;
        }
        for (const auto &f : gnome_extension_files()) {
            if (!file_matches(ext_dir_ / std::string(f.name), f.content)) {
                outdated_ = true;
                break;
            }
        }
    }

    std::string GnomeExtension::write_files() {
        std::error_code ec;
        // If a developer previously symlinked the extension directory, replace the symlink rather than overwriting the source tree.
        if (std::filesystem::is_symlink(std::filesystem::symlink_status(ext_dir_, ec))) {
            std::filesystem::remove(ext_dir_, ec);
        }
        std::filesystem::create_directories(ext_dir_, ec);
        if (ec) {
            return ec.message();
        }
        const auto files = gnome_extension_files();
        for (const auto &f : files) {
            if (std::string err = paths::atomic_write_file(ext_dir_ / std::string(f.name), f.content); !err.empty()) {
                return err;
            }
        }
        // Remove stale files left over from older versions of the extension.
        for (const auto &entry : std::filesystem::directory_iterator(ext_dir_, ec)) {
            const std::string name = entry.path().filename().string();
            const bool keep = std::ranges::any_of(files, [&](const EmbeddedExtensionFile &f) {
                return f.name == name;
            });
            if (!keep) {
                std::filesystem::remove_all(entry.path(), ec);
            }
        }
        return {};
    }

    void GnomeExtension::remove_user_files() {
        std::error_code ec;
        if (std::filesystem::is_symlink(std::filesystem::symlink_status(ext_dir_, ec))) {
            std::filesystem::remove(ext_dir_, ec);
        } else {
            std::filesystem::remove_all(ext_dir_, ec);
        }
    }

    void GnomeExtension::set_pending_enable(bool on) {
        std::error_code ec;
        if (on) {
            std::filesystem::create_directories(pending_flag_.parent_path(), ec);
            paths::atomic_write_file(pending_flag_, "1");
        } else {
            std::filesystem::remove(pending_flag_, ec);
        }
    }

    bool GnomeExtension::has_pending_enable() const {
        std::error_code ec;
        return std::filesystem::exists(pending_flag_, ec);
    }

    void GnomeExtension::set_shell_available(bool available) {
        shell_available_ = available;
        if (!available) {
            query_slot_.reset();
            action_slot_.reset();
            busy_ = false;
            status_ = Status::unavailable;
            error_detail_.clear();
            notify_change();
            return;
        }
        refresh();
    }

    void GnomeExtension::apply_shell_state(bool known, int state, std::string err) {
        scan_disk();
        error_detail_ = std::move(err);
        if (!known || state == ext_state_uninstalled) {
            status_ = on_disk_ ? Status::relogin : Status::not_installed;
            notify_change();
            return;
        }
        if (state == ext_state_active) {
            set_pending_enable(false);
            status_ = Status::enabled;
            notify_change();
            return;
        }
        if (state == ext_state_error || state == ext_state_out_of_date) {
            set_pending_enable(false);
            status_ = Status::error;
            notify_change();
            return;
        }
        // Inactive / initialized: if the user just installed before re-logging in, auto-enable once now.
        status_ = Status::disabled;
        notify_change();
        if (has_pending_enable() && !busy_) {
            set_pending_enable(false);
            call_enable(false);
        }
    }

    void GnomeExtension::refresh() {
        scan_disk();
        if (!shell_available_ || !bus_.get()) {
            status_ = Status::unavailable;
            notify_change();
            return;
        }
        query_slot_.reset();
        if (sd_bus_call_method_async(bus_.get(), std::out_ptr(query_slot_), bus_name_.c_str(), ext_obj_path, ext_iface, "GetExtensionInfo", GC::on_get_info, this, "s",
                                     std::string(uuid).c_str()) < 0) {
            apply_shell_state(false, 0, {});
            return;
        }
        bus_.arm();
    }

    void GnomeExtension::install() {
        if (!shell_available_ || busy_) {
            return;
        }
        const bool was_updating = status_ == Status::enabled && outdated_;
        if (std::string err = write_files(); !err.empty()) {
            log::warn("gnome extension install failed: {}", err);
            notify(trf("Failed to install GNOME Shell extension: {}", err), true);
            return;
        }
        scan_disk();
        if (was_updating) {
            // Active ESM modules in GNOME Shell Wayland only reload on next login.
            notify(std::string(tr("GNOME Shell extension updated; takes effect after re-login")));
            notify_change();
            return;
        }
        call_enable(true);
    }

    void GnomeExtension::set_enabled(bool on) {
        if (!shell_available_ || busy_) {
            return;
        }
        if (on) {
            if (!on_disk_ && (status_ == Status::not_installed || status_ == Status::relogin)) {
                install();
                return;
            }
            if (on_disk_ && outdated_) {
                write_files();
                scan_disk();
            }
            call_enable(false);
        } else {
            set_pending_enable(false);
            call_disable();
        }
    }

    void GnomeExtension::uninstall() {
        if (!shell_available_ || busy_) {
            return;
        }
        set_pending_enable(false);
        if (status_ == Status::relogin || status_ == Status::not_installed) {
            remove_user_files();
            if (h_.on_toggled) {
                h_.on_toggled(false);
            }
            notify(std::string(tr("GNOME Shell extension uninstalled")));
            refresh();
            return;
        }
        call_uninstall();
    }

    void GnomeExtension::call_enable(bool from_install) {
        if (!bus_.get()) {
            return;
        }
        busy_ = true;
        notify_change();
        action_slot_.reset();
        const sd_bus_message_handler_t cb = from_install ? GC::on_enable_install : GC::on_enable_direct;
        if (sd_bus_call_method_async(bus_.get(), std::out_ptr(action_slot_), bus_name_.c_str(), ext_obj_path, ext_iface, "EnableExtension", cb, this, "s",
                                     std::string(uuid).c_str()) < 0) {
            busy_ = false;
            notify(std::string(tr("Failed to enable GNOME Shell extension")), true);
            notify_change();
            return;
        }
        bus_.arm();
    }

    void GnomeExtension::call_disable() {
        if (!bus_.get()) {
            return;
        }
        busy_ = true;
        notify_change();
        action_slot_.reset();
        if (sd_bus_call_method_async(bus_.get(), std::out_ptr(action_slot_), bus_name_.c_str(), ext_obj_path, ext_iface, "DisableExtension", GC::on_disable_reply, this, "s",
                                     std::string(uuid).c_str()) < 0) {
            busy_ = false;
            notify(std::string(tr("Failed to disable GNOME Shell extension")), true);
            notify_change();
            return;
        }
        bus_.arm();
    }

    void GnomeExtension::call_uninstall() {
        if (!bus_.get()) {
            return;
        }
        busy_ = true;
        notify_change();
        action_slot_.reset();
        if (sd_bus_call_method_async(bus_.get(), std::out_ptr(action_slot_), bus_name_.c_str(), ext_obj_path, ext_iface, "UninstallExtension", GC::on_uninstall_reply, this, "s",
                                     std::string(uuid).c_str()) < 0) {
            busy_ = false;
            remove_user_files();
            refresh();
            return;
        }
        bus_.arm();
    }

    void GnomeExtension::notify_change() {
        if (h_.on_change) {
            h_.on_change();
        }
    }

    void GnomeExtension::notify(std::string msg, bool is_error) {
        if (h_.on_notice) {
            h_.on_notice(std::move(msg), is_error);
        }
    }

    void GnomeExtension::uninstall_sync(Bus &bus, std::string_view bus_name) {
        if (!bus.get() || bus_name.empty()) {
            return;
        }
        const std::string dest(bus_name);
        const std::string id(uuid);
        sd_bus_set_method_call_timeout(bus.get(), 2'000'000);
        sd_bus_call_method(bus.get(), dest.c_str(), ext_obj_path, ext_iface, "UninstallExtension", nullptr, nullptr, "s", id.c_str());
    }

} // namespace lyren
