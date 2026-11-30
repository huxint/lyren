#include "sys/tray.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <span>
#include <string_view>
#include <utility>

#include "core/log.hpp"

namespace lyren {

    namespace {
        constexpr const char *sni_path = "/StatusNotifierItem";
        constexpr const char *sni_iface = "org.kde.StatusNotifierItem";
        constexpr const char *menu_path = "/MenuBar";
        constexpr const char *menu_iface = "com.canonical.dbusmenu";
        constexpr const char *watcher_bus = "org.kde.StatusNotifierWatcher";
        constexpr const char *watcher_path = "/StatusNotifierWatcher";
        constexpr const char *watcher_iface = "org.kde.StatusNotifierWatcher";

        enum MenuId : int32_t {
            menu_root = 0,
            menu_play_pause = 1,
            menu_previous = 2,
            menu_next = 3,
            menu_sep_controls = 4,
            menu_desktop_lyrics = 5,
            menu_mini_player = 6,
            menu_sep_window = 7,
            menu_show_window = 8,
            menu_quit = 9,
        };

        constexpr std::array<int32_t, 9> menu_items{
            menu_play_pause, menu_previous, menu_next, menu_sep_controls, menu_desktop_lyrics, menu_mini_player, menu_sep_window, menu_show_window, menu_quit,
        };

        bool valid_menu_id(int32_t id) {
            return id == menu_root || std::ranges::contains(menu_items, id);
        }

        // DBusMenu treats '_' as a mnemonic prefix; double literal underscores.
        std::string escape_label(std::string_view text) {
            std::string out;
            out.reserve(text.size());
            for (char ch : text) {
                if (ch == '_') {
                    out.push_back('_');
                }
                out.push_back(ch);
            }
            return out;
        }

        struct MenuItemProps {
            bool is_root = false;
            bool is_sep = false;
            std::string label;
            const char *icon = nullptr;
            bool enabled = true;
            bool has_toggle = false;
            int32_t toggle_state = 0;

            bool operator==(const MenuItemProps &) const = default;
        };

        // Single source of truth for DBusMenu item properties, used by GetLayout, GetGroupProperties, GetProperty, and ItemsPropertiesUpdated.
        MenuItemProps item_props(const Tray::State &s, int32_t id) {
            MenuItemProps p;
            switch (id) {
                case menu_root:
                    p.is_root = true;
                    break;
                case menu_play_pause:
                    p.label = escape_label(tr(s.playing ? "Pause" : "Play"));
                    p.icon = s.playing ? "media-playback-pause" : "media-playback-start";
                    p.enabled = s.has_track;
                    break;
                case menu_previous:
                    p.label = escape_label(tr("Previous"));
                    p.icon = "media-skip-backward";
                    p.enabled = s.can_prev;
                    break;
                case menu_next:
                    p.label = escape_label(tr("Next"));
                    p.icon = "media-skip-forward";
                    p.enabled = s.can_next;
                    break;
                case menu_sep_controls:
                case menu_sep_window:
                    p.is_sep = true;
                    break;
                case menu_desktop_lyrics:
                    p.label = escape_label(tr("Desktop lyrics"));
                    p.has_toggle = true;
                    p.toggle_state = s.lyrics_visible ? 1 : 0;
                    break;
                case menu_mini_player:
                    p.label = escape_label(tr("Mini player"));
                    p.has_toggle = true;
                    p.toggle_state = s.mini_mode ? 1 : 0;
                    break;
                case menu_show_window:
                    p.label = escape_label(tr("Show window"));
                    break;
                case menu_quit:
                    p.label = escape_label(tr("Quit"));
                    p.icon = "application-exit";
                    break;
                default:
                    break;
            }
            return p;
        }

        bool want_prop(std::span<const std::string_view> filter, std::string_view name) {
            return filter.empty() || std::ranges::contains(filter, name);
        }

        int read_string_array(sd_bus_message *m, std::vector<std::string_view> &out) {
            int r = sd_bus_message_enter_container(m, 'a', "s");
            if (r < 0) {
                return r;
            }
            const char *s = nullptr;
            while ((r = sd_bus_message_read_basic(m, 's', &s)) > 0) {
                if (s) {
                    out.emplace_back(s);
                }
            }
            return r < 0 ? r : sd_bus_message_exit_container(m);
        }

        int read_int_array(sd_bus_message *m, std::vector<int32_t> &out) {
            int r = sd_bus_message_enter_container(m, 'a', "i");
            if (r < 0) {
                return r;
            }
            int32_t id = 0;
            while ((r = sd_bus_message_read_basic(m, 'i', &id)) > 0) {
                out.push_back(id);
            }
            return r < 0 ? r : sd_bus_message_exit_container(m);
        }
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
                return sd_bus_message_append(m, "s", t.state_.title.c_str());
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
                return sd_bus_message_append(m, "o", menu_path);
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
                    r = sd_bus_message_append(m, "ss", t.state_.title.c_str(), t.state_.subtitle.c_str());
                }
                return r < 0 ? r : sd_bus_message_close_container(m);
            }
            return sd_bus_message_append(m, "s", "");
        }

        static int append_menu_props(sd_bus_message *m, const MenuItemProps &p, std::span<const std::string_view> filter) {
            int r = sd_bus_message_open_container(m, 'a', "{sv}");
            auto put_s = [&](const char *k, const char *v) {
                if (r >= 0 && want_prop(filter, k)) {
                    r = sd_bus_message_append(m, "{sv}", k, "s", v);
                }
            };
            auto put_b = [&](const char *k, bool v) {
                if (r >= 0 && want_prop(filter, k)) {
                    r = sd_bus_message_append(m, "{sv}", k, "b", static_cast<int>(v));
                }
            };
            auto put_i = [&](const char *k, int32_t v) {
                if (r >= 0 && want_prop(filter, k)) {
                    r = sd_bus_message_append(m, "{sv}", k, "i", v);
                }
            };
            if (p.is_root) {
                put_s("children-display", "submenu");
            } else if (p.is_sep) {
                put_s("type", "separator");
                put_b("visible", true);
            } else {
                put_s("label", p.label.c_str());
                if (p.icon) {
                    put_s("icon-name", p.icon);
                }
                if (p.has_toggle) {
                    put_s("toggle-type", "checkmark");
                    put_i("toggle-state", p.toggle_state);
                }
                put_b("enabled", p.enabled);
                put_b("visible", true);
            }
            return r < 0 ? r : sd_bus_message_close_container(m);
        }

        static int append_layout_item(sd_bus_message *m, const Tray::State &s, int32_t id, int32_t depth, std::span<const std::string_view> filter) {
            int r = sd_bus_message_open_container(m, 'r', "ia{sv}av");
            if (r >= 0) {
                r = sd_bus_message_append(m, "i", id);
            }
            if (r >= 0) {
                r = append_menu_props(m, item_props(s, id), filter);
            }
            if (r >= 0) {
                r = sd_bus_message_open_container(m, 'a', "v");
            }
            if (r >= 0 && id == menu_root && depth != 0) {
                const int32_t child_depth = depth > 0 ? depth - 1 : -1;
                for (int32_t child : menu_items) {
                    if (r >= 0) {
                        r = sd_bus_message_open_container(m, 'v', "(ia{sv}av)");
                    }
                    if (r >= 0) {
                        r = append_layout_item(m, s, child, child_depth, filter);
                    }
                    if (r >= 0) {
                        r = sd_bus_message_close_container(m);
                    }
                }
            }
            if (r >= 0) {
                r = sd_bus_message_close_container(m);
            }
            return r < 0 ? r : sd_bus_message_close_container(m);
        }

        static int get_layout(sd_bus_message *m, void *u, sd_bus_error *err) {
            int32_t parent_id = 0, depth = -1;
            if (int r = sd_bus_message_read(m, "ii", &parent_id, &depth); r < 0) {
                return r;
            }
            std::vector<std::string_view> filter;
            if (int r = read_string_array(m, filter); r < 0) {
                return r;
            }
            if (!valid_menu_id(parent_id)) {
                return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "Unknown menu item id");
            }
            const Tray &t = self(u);
            sd_bus_message *reply = nullptr;
            int r = sd_bus_message_new_method_return(m, &reply);
            if (r < 0) {
                return r;
            }
            r = sd_bus_message_append(reply, "u", t.revision_);
            if (r >= 0) {
                r = append_layout_item(reply, t.state_, parent_id, depth, filter);
            }
            if (r >= 0) {
                r = sd_bus_send(nullptr, reply, nullptr);
            }
            sd_bus_message_unref(reply);
            return r < 0 ? r : 1;
        }

        static int get_group_properties(sd_bus_message *m, void *u, sd_bus_error *) {
            std::vector<int32_t> ids;
            int r = read_int_array(m, ids);
            if (r < 0) {
                return r;
            }
            std::vector<std::string_view> filter;
            if ((r = read_string_array(m, filter)) < 0) {
                return r;
            }
            if (ids.empty()) {
                ids.push_back(menu_root);
                ids.insert(ids.end(), menu_items.begin(), menu_items.end());
            }
            const Tray &t = self(u);
            sd_bus_message *reply = nullptr;
            if ((r = sd_bus_message_new_method_return(m, &reply)) < 0) {
                return r;
            }
            r = sd_bus_message_open_container(reply, 'a', "(ia{sv})");
            for (int32_t item_id : ids) {
                if (!valid_menu_id(item_id)) {
                    continue;
                }
                if (r >= 0) {
                    r = sd_bus_message_open_container(reply, 'r', "ia{sv}");
                }
                if (r >= 0) {
                    r = sd_bus_message_append(reply, "i", item_id);
                }
                if (r >= 0) {
                    r = append_menu_props(reply, item_props(t.state_, item_id), filter);
                }
                if (r >= 0) {
                    r = sd_bus_message_close_container(reply);
                }
            }
            if (r >= 0) {
                r = sd_bus_message_close_container(reply);
            }
            if (r >= 0) {
                r = sd_bus_send(nullptr, reply, nullptr);
            }
            sd_bus_message_unref(reply);
            return r < 0 ? r : 1;
        }

        static int get_property(sd_bus_message *m, void *u, sd_bus_error *err) {
            int32_t id = 0;
            const char *name = nullptr;
            if (int r = sd_bus_message_read(m, "is", &id, &name); r < 0) {
                return r;
            }
            if (!valid_menu_id(id) || !name) {
                return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "Unknown menu property");
            }
            const MenuItemProps p = item_props(self(u).state_, id);
            const std::string_view prop = name;
            sd_bus_message *reply = nullptr;
            int r = sd_bus_message_new_method_return(m, &reply);
            if (r < 0) {
                return r;
            }
            bool found = true;
            if (p.is_root && prop == "children-display") {
                r = sd_bus_message_append(reply, "v", "s", "submenu");
            } else if (p.is_sep && prop == "type") {
                r = sd_bus_message_append(reply, "v", "s", "separator");
            } else if (!p.is_root && prop == "visible") {
                r = sd_bus_message_append(reply, "v", "b", 1);
            } else if (!p.is_root && !p.is_sep && prop == "label") {
                r = sd_bus_message_append(reply, "v", "s", p.label.c_str());
            } else if (!p.is_root && !p.is_sep && p.icon && prop == "icon-name") {
                r = sd_bus_message_append(reply, "v", "s", p.icon);
            } else if (!p.is_root && !p.is_sep && prop == "enabled") {
                r = sd_bus_message_append(reply, "v", "b", static_cast<int>(p.enabled));
            } else if (p.has_toggle && prop == "toggle-type") {
                r = sd_bus_message_append(reply, "v", "s", "checkmark");
            } else if (p.has_toggle && prop == "toggle-state") {
                r = sd_bus_message_append(reply, "v", "i", p.toggle_state);
            } else {
                found = false;
            }
            if (!found) {
                sd_bus_message_unref(reply);
                return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "Property not set on menu item");
            }
            if (r >= 0) {
                r = sd_bus_send(nullptr, reply, nullptr);
            }
            sd_bus_message_unref(reply);
            return r < 0 ? r : 1;
        }

        static bool dispatch_click(Tray &t, int32_t id) {
            auto call = [](auto &fn) {
                if (fn) {
                    fn();
                }
            };
            switch (id) {
                case menu_play_pause:
                    if (t.state_.has_track) {
                        call(t.h_.toggle);
                    }
                    return true;
                case menu_previous:
                    if (t.state_.can_prev) {
                        call(t.h_.previous);
                    }
                    return true;
                case menu_next:
                    if (t.state_.can_next) {
                        call(t.h_.next);
                    }
                    return true;
                case menu_desktop_lyrics:
                    call(t.h_.toggle_lyrics);
                    return true;
                case menu_mini_player:
                    call(t.h_.toggle_mini);
                    return true;
                case menu_show_window:
                    call(t.h_.show_window);
                    return true;
                case menu_quit:
                    call(t.h_.quit);
                    return true;
                default:
                    return valid_menu_id(id);
            }
        }

        static int event(sd_bus_message *m, void *u, sd_bus_error *) {
            int32_t id = 0;
            const char *event_id = nullptr;
            uint32_t timestamp = 0;
            int r = sd_bus_message_read(m, "is", &id, &event_id);
            if (r < 0 || (r = sd_bus_message_skip(m, "v")) < 0 || (r = sd_bus_message_read(m, "u", &timestamp)) < 0) {
                return r;
            }
            if (event_id && std::string_view(event_id) == "clicked") {
                dispatch_click(self(u), id);
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int event_group(sd_bus_message *m, void *u, sd_bus_error *err) {
            int r = sd_bus_message_enter_container(m, 'a', "(isvu)");
            if (r < 0) {
                return r;
            }
            size_t total = 0;
            std::vector<int32_t> errors;
            while ((r = sd_bus_message_enter_container(m, 'r', "isvu")) > 0) {
                ++total;
                int32_t id = 0;
                const char *event_id = nullptr;
                uint32_t timestamp = 0;
                if ((r = sd_bus_message_read(m, "is", &id, &event_id)) < 0 || (r = sd_bus_message_skip(m, "v")) < 0 || (r = sd_bus_message_read(m, "u", &timestamp)) < 0 ||
                    (r = sd_bus_message_exit_container(m)) < 0) {
                    return r;
                }
                if (event_id && std::string_view(event_id) == "clicked") {
                    if (!dispatch_click(self(u), id)) {
                        errors.push_back(id);
                    }
                } else if (!valid_menu_id(id)) {
                    errors.push_back(id);
                }
            }
            if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0) {
                return r;
            }
            if (total > 0 && errors.size() == total) {
                return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "None of the event IDs were found");
            }
            sd_bus_message *reply = nullptr;
            if ((r = sd_bus_message_new_method_return(m, &reply)) < 0) {
                return r;
            }
            r = sd_bus_message_append_array(reply, 'i', errors.data(), errors.size() * sizeof(int32_t));
            if (r >= 0) {
                r = sd_bus_send(nullptr, reply, nullptr);
            }
            sd_bus_message_unref(reply);
            return r < 0 ? r : 1;
        }

        static int about_to_show(sd_bus_message *m, void *, sd_bus_error *) {
            int32_t id = 0;
            if (int r = sd_bus_message_read(m, "i", &id); r < 0) {
                return r;
            }
            return sd_bus_reply_method_return(m, "b", 0);
        }

        static int about_to_show_group(sd_bus_message *m, void *, sd_bus_error *) {
            std::vector<int32_t> ids;
            int r = read_int_array(m, ids);
            if (r < 0) {
                return r;
            }
            std::vector<int32_t> errors;
            for (int32_t id : ids) {
                if (!valid_menu_id(id)) {
                    errors.push_back(id);
                }
            }
            sd_bus_message *reply = nullptr;
            if ((r = sd_bus_message_new_method_return(m, &reply)) < 0) {
                return r;
            }
            r = sd_bus_message_append_array(reply, 'i', nullptr, 0);
            if (r >= 0) {
                r = sd_bus_message_append_array(reply, 'i', errors.data(), errors.size() * sizeof(int32_t));
            }
            if (r >= 0) {
                r = sd_bus_send(nullptr, reply, nullptr);
            }
            sd_bus_message_unref(reply);
            return r < 0 ? r : 1;
        }

        static int get_menu_prop(sd_bus *, const char *, const char *, const char *property, sd_bus_message *m, void *, sd_bus_error *) {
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
            t.register_slot_ = sd_bus_slot_unref(t.register_slot_);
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

    static const sd_bus_vtable menu_vtable[] = {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD_WITH_NAMES("GetLayout", "iias", SD_BUS_PARAM(parentId) SD_BUS_PARAM(recursionDepth) SD_BUS_PARAM(propertyNames), "u(ia{sv}av)",
                                 SD_BUS_PARAM(revision) SD_BUS_PARAM(layout), TC::get_layout, 0),
        SD_BUS_METHOD_WITH_NAMES("GetGroupProperties", "aias", SD_BUS_PARAM(ids) SD_BUS_PARAM(propertyNames), "a(ia{sv})", SD_BUS_PARAM(properties), TC::get_group_properties, 0),
        SD_BUS_METHOD_WITH_NAMES("GetProperty", "is", SD_BUS_PARAM(id) SD_BUS_PARAM(name), "v", SD_BUS_PARAM(value), TC::get_property, 0),
        SD_BUS_METHOD_WITH_NAMES("Event", "isvu", SD_BUS_PARAM(id) SD_BUS_PARAM(eventId) SD_BUS_PARAM(data) SD_BUS_PARAM(timestamp), "", , TC::event, 0),
        SD_BUS_METHOD_WITH_NAMES("EventGroup", "a(isvu)", SD_BUS_PARAM(events), "ai", SD_BUS_PARAM(idErrors), TC::event_group, 0),
        SD_BUS_METHOD_WITH_NAMES("AboutToShow", "i", SD_BUS_PARAM(id), "b", SD_BUS_PARAM(needUpdate), TC::about_to_show, 0),
        SD_BUS_METHOD_WITH_NAMES("AboutToShowGroup", "ai", SD_BUS_PARAM(ids), "aiai", SD_BUS_PARAM(updatesNeeded) SD_BUS_PARAM(idErrors), TC::about_to_show_group, 0),
        SD_BUS_SIGNAL_WITH_NAMES("ItemsPropertiesUpdated", "a(ia{sv})a(ias)", SD_BUS_PARAM(updatedProps) SD_BUS_PARAM(removedProps), 0),
        SD_BUS_SIGNAL_WITH_NAMES("LayoutUpdated", "ui", SD_BUS_PARAM(revision) SD_BUS_PARAM(parent), 0),
        SD_BUS_SIGNAL_WITH_NAMES("ItemActivationRequested", "iu", SD_BUS_PARAM(id) SD_BUS_PARAM(timestamp), 0),
        SD_BUS_PROPERTY("Version", "u", TC::get_menu_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_PROPERTY("TextDirection", "s", TC::get_menu_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_PROPERTY("Status", "s", TC::get_menu_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_PROPERTY("IconThemePath", "as", TC::get_menu_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_VTABLE_END,
    };

    std::unique_ptr<Tray> Tray::create(Bus &bus, Handlers h, Pixmap icon) {
        if (!bus.get()) {
            return nullptr;
        }
        std::unique_ptr<Tray> tray(new Tray(bus, std::move(h), std::move(icon)));
        if (sd_bus_add_object_vtable(bus.get(), &tray->sni_slot_, sni_path, sni_iface, sni_vtable, tray.get()) < 0) {
            return nullptr;
        }
        if (sd_bus_add_object_vtable(bus.get(), &tray->menu_slot_, menu_path, menu_iface, menu_vtable, tray.get()) < 0) {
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
        register_slot_ = sd_bus_slot_unref(register_slot_);
        watcher_slot_ = sd_bus_slot_unref(watcher_slot_);
        menu_slot_ = sd_bus_slot_unref(menu_slot_);
        sni_slot_ = sd_bus_slot_unref(sni_slot_);
    }

    void Tray::register_with_watcher() {
        if (!bus_.get()) {
            return;
        }
        const char *unique = nullptr;
        if (sd_bus_get_unique_name(bus_.get(), &unique) < 0 || !unique || !*unique) {
            return;
        }
        register_slot_ = sd_bus_slot_unref(register_slot_);
        sd_bus_call_method_async(bus_.get(), &register_slot_, watcher_bus, watcher_path, watcher_iface, "RegisterStatusNotifierItem", TC::on_register_reply, this, "s", unique);
        bus_.arm();
    }

    void Tray::update(State next) {
        if (next.title.empty()) {
            next.title = "Lyren";
        }
        const bool tooltip_changed = next.title != state_.title || next.subtitle != state_.subtitle;
        const bool menu_changed = !next.menu_equal(state_);
        if (!tooltip_changed && !menu_changed) {
            return;
        }
        const State prev = std::exchange(state_, std::move(next));
        if (!bus_.get()) {
            return;
        }
        if (tooltip_changed) {
            sd_bus_emit_signal(bus_.get(), sni_path, sni_iface, "NewTitle", "");
            sd_bus_emit_signal(bus_.get(), sni_path, sni_iface, "NewToolTip", "");
        }
        if (menu_changed) {
            // Emit ItemsPropertiesUpdated so hosts like GNOME AppIndicator refresh existing items in place.
            sd_bus_message *sig = nullptr;
            if (sd_bus_message_new_signal(bus_.get(), &sig, menu_path, menu_iface, "ItemsPropertiesUpdated") >= 0) {
                int r = sd_bus_message_open_container(sig, 'a', "(ia{sv})");
                bool any = false;
                for (int32_t id : menu_items) {
                    const MenuItemProps now_p = item_props(state_, id);
                    if (now_p.is_sep) {
                        continue;
                    }
                    const bool lang_changed = prev.language != state_.language;
                    const bool label_changed = lang_changed || (id == menu_play_pause && prev.playing != state_.playing);
                    const bool icon_changed = id == menu_play_pause && prev.playing != state_.playing;
                    const bool enabled_changed = (id == menu_play_pause && prev.has_track != state_.has_track) || (id == menu_previous && prev.can_prev != state_.can_prev) ||
                                                 (id == menu_next && prev.can_next != state_.can_next);
                    const bool toggle_changed =
                        (id == menu_desktop_lyrics && prev.lyrics_visible != state_.lyrics_visible) || (id == menu_mini_player && prev.mini_mode != state_.mini_mode);
                    if (!label_changed && !icon_changed && !enabled_changed && !toggle_changed) {
                        continue;
                    }
                    any = true;
                    if (r >= 0) {
                        r = sd_bus_message_open_container(sig, 'r', "ia{sv}");
                    }
                    if (r >= 0) {
                        r = sd_bus_message_append(sig, "i", id);
                    }
                    if (r >= 0) {
                        r = sd_bus_message_open_container(sig, 'a', "{sv}");
                    }
                    if (r >= 0 && label_changed) {
                        r = sd_bus_message_append(sig, "{sv}", "label", "s", now_p.label.c_str());
                    }
                    if (r >= 0 && icon_changed && now_p.icon) {
                        r = sd_bus_message_append(sig, "{sv}", "icon-name", "s", now_p.icon);
                    }
                    if (r >= 0 && enabled_changed) {
                        r = sd_bus_message_append(sig, "{sv}", "enabled", "b", static_cast<int>(now_p.enabled));
                    }
                    if (r >= 0 && toggle_changed) {
                        r = sd_bus_message_append(sig, "{sv}", "toggle-state", "i", now_p.toggle_state);
                    }
                    if (r >= 0) {
                        r = sd_bus_message_close_container(sig);
                    }
                    if (r >= 0) {
                        r = sd_bus_message_close_container(sig);
                    }
                }
                if (r >= 0) {
                    r = sd_bus_message_close_container(sig);
                }
                if (r >= 0) {
                    r = sd_bus_message_open_container(sig, 'a', "(ias)");
                }
                if (r >= 0) {
                    r = sd_bus_message_close_container(sig);
                }
                if (r >= 0 && any) {
                    sd_bus_send(bus_.get(), sig, nullptr);
                }
                sd_bus_message_unref(sig);
            }
            ++revision_;
            sd_bus_emit_signal(bus_.get(), menu_path, menu_iface, "LayoutUpdated", "ui", revision_, int32_t{menu_root});
        }
        bus_.arm();
    }

} // namespace lyren
