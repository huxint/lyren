#include "sys/tray.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

#include "core/log.hpp"

namespace lyren {

    namespace {
        constexpr const char *sni_path = "/StatusNotifierItem";
        constexpr const char *sni_iface = "org.kde.StatusNotifierItem";
        constexpr const char *no_menu_path = "/NO_DBUSMENU";
        constexpr const char *menu_path = "/MenuBar";
        constexpr const char *menu_iface = "com.canonical.dbusmenu";
        constexpr const char *watcher_bus = "org.kde.StatusNotifierWatcher";
        constexpr const char *watcher_path = "/StatusNotifierWatcher";
        constexpr const char *watcher_iface = "org.kde.StatusNotifierWatcher";

        struct SdBusMsgDeleter {
            void operator()(sd_bus_message *m) const noexcept {
                sd_bus_message_unref(m);
            }
        };
        using SdBusMsg = std::unique_ptr<sd_bus_message, SdBusMsgDeleter>;

        enum class MenuId : int32_t {
            root = 0,
            open = 1,
            sep_top = 2,
            play = 3,
            prev = 4,
            next = 5,
            sep_mid = 6,
            lyrics = 7,
            sep_bot = 8,
            quit = 9,
        };

        constexpr int32_t raw_id(MenuId id) {
            return std::to_underlying(id);
        }

        constexpr std::array<int32_t, 9> menu_order{
            raw_id(MenuId::open),    raw_id(MenuId::sep_top), raw_id(MenuId::play),    raw_id(MenuId::prev), raw_id(MenuId::next),
            raw_id(MenuId::sep_mid), raw_id(MenuId::lyrics),  raw_id(MenuId::sep_bot), raw_id(MenuId::quit),
        };

        // Escape underscores so dbusmenu hosts do not consume them as mnemonics.
        std::string escape_mnemonic(std::string_view text) {
            std::string out;
            out.reserve(text.size());
            for (char c : text) {
                if (c == '_') {
                    out += "__";
                } else {
                    out += c;
                }
            }
            return out;
        }

        struct MenuItemInfo {
            std::string label;
            bool separator = false;
            bool enabled = true;
            bool checkable = false;
            bool checked = false;
        };

        bool describe_item(const Tray::MenuState &st, int32_t id, MenuItemInfo &out) {
            switch (static_cast<MenuId>(id)) {
                case MenuId::open:
                    out.label = st.track_label.empty() ? "Lyren" : escape_mnemonic(st.track_label);
                    return true;
                case MenuId::sep_top:
                case MenuId::sep_mid:
                case MenuId::sep_bot:
                    out.separator = true;
                    return true;
                case MenuId::play:
                    out.label = std::string(tr(st.playing ? "Pause" : "Play"));
                    out.enabled = st.has_track;
                    return true;
                case MenuId::prev:
                    out.label = std::string(tr("Previous"));
                    out.enabled = st.can_prev;
                    return true;
                case MenuId::next:
                    out.label = std::string(tr("Next"));
                    out.enabled = st.can_next;
                    return true;
                case MenuId::lyrics:
                    out.label = std::string(tr("Desktop lyrics"));
                    out.checkable = true;
                    out.checked = st.lyrics_enabled;
                    return true;
                case MenuId::quit:
                    out.label = std::string(tr("Quit"));
                    return true;
                default:
                    return false;
            }
        }

        // Single source of truth for dbusmenu item properties across GetLayout, GetGroupProperties, and GetProperty.
        template <class Emit>
        bool for_each_item_prop(const Tray::MenuState &st, int32_t id, Emit &&emit) {
            if (id == raw_id(MenuId::root)) {
                emit("children-display", "s", "submenu");
                return true;
            }
            MenuItemInfo info;
            if (!describe_item(st, id, info)) {
                return false;
            }
            emit("visible", "b", 1);
            if (info.separator) {
                emit("type", "s", "separator");
                return true;
            }
            emit("label", "s", info.label.c_str());
            emit("enabled", "b", static_cast<int>(info.enabled));
            if (info.checkable) {
                emit("toggle-type", "s", "checkmark");
                emit("toggle-state", "i", info.checked ? int32_t{1} : int32_t{0});
            }
            return true;
        }

        int read_string_list(sd_bus_message *m, std::vector<std::string> &out) {
            int r = sd_bus_message_enter_container(m, 'a', "s");
            if (r < 0) {
                return r;
            }
            const char *s = nullptr;
            while ((r = sd_bus_message_read_basic(m, 's', &s)) > 0) {
                if (s && *s) {
                    out.emplace_back(s);
                }
            }
            return r < 0 ? r : sd_bus_message_exit_container(m);
        }

        int append_item_props(sd_bus_message *reply, const Tray::MenuState &st, int32_t id, const std::vector<std::string> &filter) {
            int r = sd_bus_message_open_container(reply, 'a', "{sv}");
            for_each_item_prop(st, id, [&](const char *key, const char *type, auto value) {
                if (r >= 0 && (filter.empty() || std::ranges::contains(filter, std::string_view(key)))) {
                    r = sd_bus_message_append(reply, "{sv}", key, type, value);
                }
            });
            return r < 0 ? r : sd_bus_message_close_container(reply);
        }

        int append_layout_node(sd_bus_message *reply, const Tray::MenuState &st, int32_t id, int32_t depth, const std::vector<std::string> &filter) {
            int r = sd_bus_message_open_container(reply, 'r', "ia{sv}av");
            if (r >= 0) {
                r = sd_bus_message_append(reply, "i", id);
            }
            if (r >= 0) {
                r = append_item_props(reply, st, id, filter);
            }
            if (r >= 0) {
                r = sd_bus_message_open_container(reply, 'a', "v");
            }
            if (r >= 0 && id == raw_id(MenuId::root) && depth != 0) {
                const int32_t child_depth = depth < 0 ? -1 : depth - 1;
                for (int32_t cid : menu_order) {
                    if ((r = sd_bus_message_open_container(reply, 'v', "(ia{sv}av)")) < 0 || (r = append_layout_node(reply, st, cid, child_depth, filter)) < 0 ||
                        (r = sd_bus_message_close_container(reply)) < 0) {
                        break;
                    }
                }
            }
            if (r >= 0) {
                r = sd_bus_message_close_container(reply);
            }
            return r < 0 ? r : sd_bus_message_close_container(reply);
        }
    } // namespace

    struct TrayCalls {
        static Tray &self(void *u) {
            return *static_cast<Tray *>(u);
        }

        static void trigger_menu_item(Tray &t, int32_t id) {
            switch (static_cast<MenuId>(id)) {
                case MenuId::open:
                    if (t.h_.show) {
                        t.h_.show();
                    } else if (t.h_.activate) {
                        t.h_.activate();
                    }
                    break;
                case MenuId::play:
                    if (t.menu_state_.has_track && t.h_.toggle) {
                        t.h_.toggle();
                    }
                    break;
                case MenuId::prev:
                    if (t.menu_state_.can_prev && t.h_.previous) {
                        t.h_.previous();
                    }
                    break;
                case MenuId::next:
                    if (t.menu_state_.can_next && t.h_.next) {
                        t.h_.next();
                    }
                    break;
                case MenuId::lyrics:
                    if (t.h_.toggle_lyrics) {
                        t.h_.toggle_lyrics();
                    }
                    break;
                case MenuId::quit:
                    if (t.h_.quit) {
                        t.h_.quit();
                    }
                    break;
                default:
                    break;
            }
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

        static int context_menu(sd_bus_message *m, void *u, sd_bus_error *) {
            int32_t x = 0, y = 0;
            if (int r = sd_bus_message_read(m, "ii", &x, &y); r < 0) {
                return r;
            }
            if (self(u).h_.context_menu) {
                self(u).h_.context_menu(x, y);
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
                self(u).h_.scroll(delta, orientation && std::string_view(orientation) == "horizontal");
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int append_pixmap(sd_bus_message *m, const Tray::Pixmap &px) {
            int r = sd_bus_message_open_container(m, 'a', "(iiay)");
            if (r >= 0 && px.width > 0 && px.height > 0 && px.argb.size() == static_cast<size_t>(px.width) * static_cast<size_t>(px.height) * 4) {
                if ((r = sd_bus_message_open_container(m, 'r', "iiay")) >= 0 && (r = sd_bus_message_append(m, "ii", int32_t{px.width}, int32_t{px.height})) >= 0 &&
                    (r = sd_bus_message_append_array(m, 'y', px.argb.data(), px.argb.size())) >= 0) {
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
            if (p == "Id" || p == "IconName") {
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
            if (p == "Menu") {
                return sd_bus_message_append(m, "o", t.expose_menu_ ? menu_path : no_menu_path);
            }
            if (p == "IconPixmap") {
                return append_pixmap(m, t.icon_);
            }
            if (p == "OverlayIconPixmap" || p == "AttentionIconPixmap") {
                return append_pixmap(m, {});
            }
            if (p == "ToolTip") {
                int r = sd_bus_message_open_container(m, 'r', "sa(iiay)ss");
                if (r >= 0 && (r = sd_bus_message_append(m, "s", "lyren")) >= 0 && (r = append_pixmap(m, {})) >= 0) {
                    r = sd_bus_message_append(m, "ss", t.title_.c_str(), t.subtitle_.c_str());
                }
                return r < 0 ? r : sd_bus_message_close_container(m);
            }
            return sd_bus_message_append(m, "s", "");
        }

        // com.canonical.dbusmenu methods and properties.
        static int menu_get_layout(sd_bus_message *m, void *u, sd_bus_error *) {
            int32_t parent_id = 0, depth = -1;
            std::vector<std::string> props;
            if (int r = sd_bus_message_read(m, "ii", &parent_id, &depth); r < 0) {
                return r;
            }
            if (int r = read_string_list(m, props); r < 0) {
                return r;
            }
            SdBusMsg reply;
            if (int r = sd_bus_message_new_method_return(m, std::out_ptr(reply)); r < 0) {
                return r;
            }
            const Tray &t = self(u);
            int r = sd_bus_message_append(reply.get(), "u", t.menu_revision_);
            if (r >= 0) {
                r = append_layout_node(reply.get(), t.menu_state_, parent_id, depth, props);
            }
            if (r >= 0) {
                r = sd_bus_send(t.bus_.get(), reply.get(), nullptr);
            }
            return r < 0 ? r : 1;
        }

        static int menu_get_group_properties(sd_bus_message *m, void *u, sd_bus_error *) {
            const int32_t *ids = nullptr;
            size_t ids_bytes = 0;
            if (int r = sd_bus_message_read_array(m, 'i', reinterpret_cast<const void **>(&ids), &ids_bytes); r < 0) {
                return r;
            }
            std::vector<std::string> props;
            if (int r = read_string_list(m, props); r < 0) {
                return r;
            }
            SdBusMsg reply;
            if (int r = sd_bus_message_new_method_return(m, std::out_ptr(reply)); r < 0) {
                return r;
            }
            const Tray &t = self(u);
            const size_t n = ids_bytes / sizeof(int32_t);
            // Per com.canonical.dbusmenu, an empty id list requests properties for all items.
            const std::span<const int32_t> target = n > 0 ? std::span<const int32_t>{ids, n} : std::span<const int32_t>{menu_order};
            int r = sd_bus_message_open_container(reply.get(), 'a', "(ia{sv})");
            for (int32_t item_id : target) {
                if (r < 0) {
                    break;
                }
                if ((r = sd_bus_message_open_container(reply.get(), 'r', "ia{sv}")) >= 0 && (r = sd_bus_message_append(reply.get(), "i", item_id)) >= 0 &&
                    (r = append_item_props(reply.get(), t.menu_state_, item_id, props)) >= 0) {
                    r = sd_bus_message_close_container(reply.get());
                }
            }
            if (r >= 0) {
                r = sd_bus_message_close_container(reply.get());
            }
            if (r >= 0) {
                r = sd_bus_send(t.bus_.get(), reply.get(), nullptr);
            }
            return r < 0 ? r : 1;
        }

        static int menu_get_property(sd_bus_message *m, void *u, sd_bus_error *err) {
            int32_t id = 0;
            const char *name = nullptr;
            if (int r = sd_bus_message_read(m, "is", &id, &name); r < 0) {
                return r;
            }
            const std::string_view key = name ? name : "";
            bool found = false;
            int reply_r = 0;
            const bool valid = for_each_item_prop(self(u).menu_state_, id, [&](const char *prop, const char *type, auto value) {
                if (!found && key == prop) {
                    found = true;
                    reply_r = sd_bus_reply_method_return(m, "v", type, value);
                }
            });
            if (!valid) {
                return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "Unknown menu item");
            }
            return found ? reply_r : sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "Unknown menu property");
        }

        static int menu_event(sd_bus_message *m, void *u, sd_bus_error *) {
            int32_t id = 0;
            const char *event_id = nullptr;
            uint32_t ts = 0;
            if (int r = sd_bus_message_read(m, "is", &id, &event_id); r < 0) {
                return r;
            }
            if (int r = sd_bus_message_skip(m, "v"); r < 0) {
                return r;
            }
            if (int r = sd_bus_message_read(m, "u", &ts); r < 0) {
                return r;
            }
            if (event_id && std::string_view(event_id) == "clicked") {
                trigger_menu_item(self(u), id);
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int menu_event_group(sd_bus_message *m, void *u, sd_bus_error *) {
            if (int r = sd_bus_message_enter_container(m, 'a', "(isvu)"); r < 0) {
                return r;
            }
            int r = 0;
            while ((r = sd_bus_message_enter_container(m, 'r', "isvu")) > 0) {
                int32_t id = 0;
                const char *event_id = nullptr;
                uint32_t ts = 0;
                if ((r = sd_bus_message_read(m, "is", &id, &event_id)) < 0 || (r = sd_bus_message_skip(m, "v")) < 0 || (r = sd_bus_message_read(m, "u", &ts)) < 0 ||
                    (r = sd_bus_message_exit_container(m)) < 0) {
                    return r;
                }
                if (event_id && std::string_view(event_id) == "clicked") {
                    trigger_menu_item(self(u), id);
                }
            }
            if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0) {
                return r;
            }
            return sd_bus_reply_method_return(m, "ai", 0);
        }

        static int menu_about_to_show(sd_bus_message *m, void *, sd_bus_error *) {
            int32_t id = 0;
            if (int r = sd_bus_message_read(m, "i", &id); r < 0) {
                return r;
            }
            return sd_bus_reply_method_return(m, "b", 0);
        }

        static int menu_about_to_show_group(sd_bus_message *m, void *, sd_bus_error *) {
            if (int r = sd_bus_message_skip(m, "ai"); r < 0) {
                return r;
            }
            return sd_bus_reply_method_return(m, "aiai", 0, 0);
        }

        static int menu_get_prop(sd_bus *, const char *, const char *, const char *property, sd_bus_message *m, void *, sd_bus_error *) {
            const std::string_view p = property;
            if (p == "Version") {
                return sd_bus_message_append(m, "u", uint32_t{3});
            }
            if (p == "TextDirection") {
                return sd_bus_message_append(m, "s", "ltr");
            }
            if (p == "Status") {
                return sd_bus_message_append(m, "s", "normal");
            }
            return sd_bus_message_append(m, "as", 0); // IconThemePath
        }

        static int on_register_reply(sd_bus_message *m, void *u, sd_bus_error *) {
            Tray &t = self(u);
            t.register_slot_.reset();
            if (sd_bus_message_is_method_error(m, nullptr)) {
                const sd_bus_error *e = sd_bus_message_get_error(m);
                log::debug("tray: StatusNotifierWatcher unavailable ({})", e && e->message ? e->message : "error");
            } else {
                log::debug("tray: registered StatusNotifierItem");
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
        SD_BUS_PROPERTY("Menu", "o", TC::get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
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

    static const sd_bus_vtable dbusmenu_vtable[] = {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD("GetLayout", "iias", "u(ia{sv}av)", TC::menu_get_layout, 0),
        SD_BUS_METHOD("GetGroupProperties", "aias", "a(ia{sv})", TC::menu_get_group_properties, 0),
        SD_BUS_METHOD("GetProperty", "is", "v", TC::menu_get_property, 0),
        SD_BUS_METHOD("Event", "isvu", "", TC::menu_event, 0),
        SD_BUS_METHOD("EventGroup", "a(isvu)", "ai", TC::menu_event_group, 0),
        SD_BUS_METHOD("AboutToShow", "i", "b", TC::menu_about_to_show, 0),
        SD_BUS_METHOD("AboutToShowGroup", "ai", "aiai", TC::menu_about_to_show_group, 0),
        SD_BUS_SIGNAL("ItemsPropertiesUpdated", "a(ia{sv})a(ias)", 0),
        SD_BUS_SIGNAL("LayoutUpdated", "ui", 0),
        SD_BUS_SIGNAL("ItemActivationRequested", "iu", 0),
        SD_BUS_PROPERTY("Version", "u", TC::menu_get_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_PROPERTY("TextDirection", "s", TC::menu_get_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_PROPERTY("Status", "s", TC::menu_get_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_PROPERTY("IconThemePath", "as", TC::menu_get_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_VTABLE_END,
    };

    std::unique_ptr<Tray> Tray::create(Bus &bus, Handlers h, Pixmap icon, bool expose_menu) {
        if (!bus.get()) {
            return nullptr;
        }
        std::unique_ptr<Tray> tray(new Tray(bus, std::move(h), std::move(icon), expose_menu));
        if (sd_bus_add_object_vtable(bus.get(), std::out_ptr(tray->sni_slot_), sni_path, sni_iface, sni_vtable, tray.get()) < 0) {
            return nullptr;
        }
        if (expose_menu && sd_bus_add_object_vtable(bus.get(), std::out_ptr(tray->menu_slot_), menu_path, menu_iface, dbusmenu_vtable, tray.get()) < 0) {
            return nullptr;
        }
        tray->watcher_slot_ = bus.watch_owner(watcher_bus, [t = tray.get()](std::string_view, std::string_view new_owner) {
            if (!new_owner.empty()) {
                t->register_with_watcher();
            }
        });
        tray->register_with_watcher();
        bus.arm();
        return tray;
    }

    void Tray::register_with_watcher() {
        if (!bus_.get()) {
            return;
        }
        const char *unique = nullptr;
        if (sd_bus_get_unique_name(bus_.get(), &unique) < 0 || !unique || !*unique) {
            return;
        }
        sd_bus_call_method_async(bus_.get(), std::out_ptr(register_slot_), watcher_bus, watcher_path, watcher_iface, "RegisterStatusNotifierItem", TC::on_register_reply, this, "s",
                                 unique);
        bus_.arm();
    }

    void Tray::set_tooltip(std::string title, std::string subtitle) {
        if (title.empty()) {
            title = "Lyren";
        }
        if (title == title_ && subtitle == subtitle_) {
            return;
        }
        title_ = std::move(title);
        subtitle_ = std::move(subtitle);
        if (!bus_.get()) {
            return;
        }
        sd_bus_emit_signal(bus_.get(), sni_path, sni_iface, "NewTitle", "");
        sd_bus_emit_signal(bus_.get(), sni_path, sni_iface, "NewToolTip", "");
        bus_.arm();
    }

    void Tray::set_menu_state(MenuState state) {
        const Language lang = language();
        if (state == menu_state_ && lang == menu_lang_) {
            return;
        }
        menu_state_ = std::move(state);
        menu_lang_ = lang;
        if (!expose_menu_ || !bus_.get()) {
            return;
        }
        ++menu_revision_;
        sd_bus_emit_signal(bus_.get(), menu_path, menu_iface, "LayoutUpdated", "ui", menu_revision_, raw_id(MenuId::root));
        bus_.arm();
    }

} // namespace lyren
