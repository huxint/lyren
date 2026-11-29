#include "sys/tray.hpp"

#include <systemd/sd-bus.h>

#include <cstring>
#include <string_view>

#include "core/log.hpp"

namespace lyren {

    namespace {
        constexpr const char *sni_path = "/StatusNotifierItem";
        constexpr const char *sni_iface = "org.kde.StatusNotifierItem";
        constexpr const char *watcher_bus = "org.kde.StatusNotifierWatcher";
        constexpr const char *watcher_path = "/StatusNotifierWatcher";
        constexpr const char *watcher_iface = "org.kde.StatusNotifierWatcher";
    } // namespace

    struct TrayCalls {
        static Tray &self(void *u) {
            return *static_cast<Tray *>(u);
        }

        static int activate(sd_bus_message *m, void *u, sd_bus_error *) {
            int32_t x = 0, y = 0;
            if (int r = sd_bus_message_read(m, "ii", &x, &y); r < 0) {
                return r;
            }
            if (self(u).h_.activate) {
                self(u).h_.activate();
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int secondary_activate(sd_bus_message *m, void *u, sd_bus_error *) {
            int32_t x = 0, y = 0;
            if (int r = sd_bus_message_read(m, "ii", &x, &y); r < 0) {
                return r;
            }
            if (self(u).h_.toggle) {
                self(u).h_.toggle();
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int context_menu(sd_bus_message *m, void *, sd_bus_error *) {
            int32_t x = 0, y = 0;
            if (int r = sd_bus_message_read(m, "ii", &x, &y); r < 0) {
                return r;
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int scroll(sd_bus_message *m, void *u, sd_bus_error *) {
            int32_t delta = 0;
            const char *orientation = nullptr;
            if (int r = sd_bus_message_read(m, "is", &delta, &orientation); r < 0) {
                return r;
            }
            if (self(u).h_.scroll) {
                const bool horiz = orientation && std::string_view(orientation) == "horizontal";
                self(u).h_.scroll(delta, horiz);
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int append_pixmap(sd_bus_message *m, const Tray::Pixmap &px) {
            int r = sd_bus_message_open_container(m, 'a', "(iiay)");
            if (r < 0) {
                return r;
            }
            if (px.width > 0 && px.height > 0 && px.argb.size() == static_cast<size_t>(px.width) * static_cast<size_t>(px.height) * 4) {
                r = sd_bus_message_open_container(m, 'r', "iiay");
                if (r >= 0) {
                    r = sd_bus_message_append(m, "ii", static_cast<int32_t>(px.width), static_cast<int32_t>(px.height));
                }
                if (r >= 0) {
                    r = sd_bus_message_append_array(m, 'y', px.argb.data(), px.argb.size());
                }
                if (r >= 0) {
                    r = sd_bus_message_close_container(m);
                }
            }
            return r < 0 ? r : sd_bus_message_close_container(m);
        }

        static int get(sd_bus *, const char *, const char *, const char *property, sd_bus_message *m, void *u, sd_bus_error *) {
            const Tray &t = self(u);
            const std::string_view p = property;
            if (p == "Category") {
                return sd_bus_message_append(m, "s", "ApplicationStatus");
            }
            if (p == "Id") {
                return sd_bus_message_append(m, "s", "lyren");
            }
            if (p == "Title") {
                return sd_bus_message_append(m, "s", t.title_.c_str());
            }
            if (p == "Status") {
                return sd_bus_message_append(m, "s", "Active");
            }
            if (p == "WindowId") {
                return sd_bus_message_append(m, "u", uint32_t{0});
            }
            if (p == "ItemIsMenu") {
                return sd_bus_message_append(m, "b", 0);
            }
            if (p == "IconName") {
                return sd_bus_message_append(m, "s", "lyren");
            }
            if (p == "IconPixmap") {
                return append_pixmap(m, t.icon_);
            }
            if (p == "OverlayIconName" || p == "AttentionIconName" || p == "AttentionMovieName" || p == "IconThemePath") {
                return sd_bus_message_append(m, "s", "");
            }
            if (p == "OverlayIconPixmap" || p == "AttentionIconPixmap") {
                return append_pixmap(m, {});
            }
            if (p == "ToolTip") {
                int r = sd_bus_message_open_container(m, 'r', "sa(iiay)ss");
                if (r >= 0) {
                    r = sd_bus_message_append(m, "s", "lyren");
                }
                if (r >= 0) {
                    r = append_pixmap(m, {});
                }
                if (r >= 0) {
                    r = sd_bus_message_append(m, "ss", t.title_.c_str(), t.subtitle_.c_str());
                }
                return r < 0 ? r : sd_bus_message_close_container(m);
            }
            return sd_bus_message_append(m, "s", "");
        }

        static int on_register_reply(sd_bus_message *m, void *u, sd_bus_error *) {
            Tray &t = self(u);
            if (t.register_slot_) {
                sd_bus_slot_unref(t.register_slot_);
                t.register_slot_ = nullptr;
            }
            if (sd_bus_message_is_method_error(m, nullptr)) {
                const sd_bus_error *e = sd_bus_message_get_error(m);
                log::debug("tray: StatusNotifierWatcher unavailable ({})", e && e->message ? e->message : "error");
            } else {
                log::debug("tray: registered StatusNotifierItem");
            }
            return 0;
        }

        static int on_watcher_owner(sd_bus_message *m, void *u, sd_bus_error *) {
            const char *name = nullptr, *old_owner = nullptr, *new_owner = nullptr;
            if (sd_bus_message_read(m, "sss", &name, &old_owner, &new_owner) < 0) {
                return 0;
            }
            if (name && std::string_view(name) == watcher_bus && new_owner && *new_owner) {
                self(u).register_with_watcher();
            }
            return 0;
        }
    };

    using TC = TrayCalls;
    static const sd_bus_vtable sni_vtable[] = {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD_WITH_NAMES("ContextMenu", "ii", SD_BUS_PARAM(x) SD_BUS_PARAM(y), "", , TC::context_menu, 0),
        SD_BUS_METHOD_WITH_NAMES("Activate", "ii", SD_BUS_PARAM(x) SD_BUS_PARAM(y), "", , TC::activate, 0),
        SD_BUS_METHOD_WITH_NAMES("SecondaryActivate", "ii", SD_BUS_PARAM(x) SD_BUS_PARAM(y), "", , TC::secondary_activate, 0),
        SD_BUS_METHOD_WITH_NAMES("Scroll", "is", SD_BUS_PARAM(delta) SD_BUS_PARAM(orientation), "", , TC::scroll, 0),
        SD_BUS_SIGNAL("NewTitle", "", 0),
        SD_BUS_SIGNAL("NewIcon", "", 0),
        SD_BUS_SIGNAL("NewToolTip", "", 0),
        SD_BUS_SIGNAL_WITH_NAMES("NewStatus", "s", SD_BUS_PARAM(status), 0),
        SD_BUS_PROPERTY("Category", "s", TC::get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_PROPERTY("Id", "s", TC::get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_PROPERTY("Title", "s", TC::get, 0, 0),
        SD_BUS_PROPERTY("Status", "s", TC::get, 0, 0),
        SD_BUS_PROPERTY("WindowId", "u", TC::get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_PROPERTY("ItemIsMenu", "b", TC::get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_PROPERTY("IconName", "s", TC::get, 0, 0),
        SD_BUS_PROPERTY("IconPixmap", "a(iiay)", TC::get, 0, 0),
        SD_BUS_PROPERTY("OverlayIconName", "s", TC::get, 0, 0),
        SD_BUS_PROPERTY("OverlayIconPixmap", "a(iiay)", TC::get, 0, 0),
        SD_BUS_PROPERTY("AttentionIconName", "s", TC::get, 0, 0),
        SD_BUS_PROPERTY("AttentionIconPixmap", "a(iiay)", TC::get, 0, 0),
        SD_BUS_PROPERTY("AttentionMovieName", "s", TC::get, 0, 0),
        SD_BUS_PROPERTY("IconThemePath", "s", TC::get, 0, 0),
        SD_BUS_PROPERTY("ToolTip", "(sa(iiay)ss)", TC::get, 0, 0),
        SD_BUS_VTABLE_END,
    };

    std::unique_ptr<Tray> Tray::create(Bus &bus, Handlers h, Pixmap icon) {
        if (!bus.get()) {
            return nullptr;
        }
        std::unique_ptr<Tray> tray(new Tray(bus, std::move(h), std::move(icon)));
        if (sd_bus_add_object_vtable(bus.get(), &tray->vtable_slot_, sni_path, sni_iface, sni_vtable, tray.get()) < 0) {
            return nullptr;
        }
        sd_bus_add_match(bus.get(), &tray->watcher_slot_,
                         "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/"
                         "DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.kde.StatusNotifierWatcher'",
                         TC::on_watcher_owner, tray.get());
        tray->register_with_watcher();
        bus.arm();
        return tray;
    }

    Tray::~Tray() {
        if (register_slot_) {
            sd_bus_slot_unref(register_slot_);
        }
        if (watcher_slot_) {
            sd_bus_slot_unref(watcher_slot_);
        }
        if (vtable_slot_) {
            sd_bus_slot_unref(vtable_slot_);
        }
    }

    void Tray::register_with_watcher() {
        if (!bus_.get()) {
            return;
        }
        const char *unique = nullptr;
        if (sd_bus_get_unique_name(bus_.get(), &unique) < 0 || !unique || !*unique) {
            return;
        }
        if (register_slot_) {
            sd_bus_slot_unref(register_slot_);
            register_slot_ = nullptr;
        }
        sd_bus_call_method_async(bus_.get(), &register_slot_, watcher_bus, watcher_path, watcher_iface, "RegisterStatusNotifierItem", TC::on_register_reply, this, "s", unique);
        bus_.arm();
    }

    void Tray::update_tooltip(std::string title, std::string subtitle) {
        if (title.empty()) {
            title = "Lyren";
        }
        if (title == title_ && subtitle == subtitle_) {
            return;
        }
        title_ = std::move(title);
        subtitle_ = std::move(subtitle);
        if (bus_.get()) {
            sd_bus_emit_signal(bus_.get(), sni_path, sni_iface, "NewTitle", "");
            sd_bus_emit_signal(bus_.get(), sni_path, sni_iface, "NewToolTip", "");
            bus_.arm();
        }
    }

} // namespace lyren
