#include "sys/notifications.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <string_view>
#include <utility>

#include "core/log.hpp"

namespace lyren {

    namespace {
        constexpr const char *notify_bus = "org.freedesktop.Notifications";
        constexpr const char *notify_path = "/org/freedesktop/Notifications";
        constexpr const char *notify_iface = "org.freedesktop.Notifications";

        // Notification bodies accept basic HTML-like markup; escape metadata so artists/albums containing '&' or '<' render literally.
        std::string escape_markup(std::string_view text) {
            std::string out;
            out.reserve(text.size());
            for (char c : text) {
                switch (c) {
                    case '&':
                        out += "&amp;";
                        break;
                    case '<':
                        out += "&lt;";
                        break;
                    case '>':
                        out += "&gt;";
                        break;
                    default:
                        out.push_back(c);
                        break;
                }
            }
            return out;
        }

        // Convert premultiplied RGBA8 (gfx::Image) to straight RGBA8 expected by freedesktop image-data.
        std::vector<uint8_t> unpremultiply_rgba(std::span<const uint8_t> src) {
            std::vector<uint8_t> out(src.begin(), src.end());
            for (size_t i = 0; i + 3 < out.size(); i += 4) {
                if (const uint32_t a = out[i + 3]; a > 0 && a < 255) {
                    for (int c = 0; c < 3; ++c) {
                        out[i + c] = static_cast<uint8_t>(std::min<uint32_t>(255, (out[i + c] * 255 + a / 2) / a));
                    }
                }
            }
            return out;
        }
    } // namespace

    struct NotifierCalls {
        static Notifier &self(void *u) {
            return *static_cast<Notifier *>(u);
        }

        static int on_owner_changed(sd_bus_message *m, void *u, sd_bus_error *) {
            const char *name = nullptr, *old_owner = nullptr, *new_owner = nullptr;
            if (sd_bus_message_read(m, "sss", &name, &old_owner, &new_owner) < 0) {
                return 0;
            }
            if (!name || std::string_view(name) != notify_bus) {
                return 0;
            }
            auto &n = self(u);
            const bool had_owner = old_owner && *old_owner;
            const bool has_owner = new_owner && *new_owner;
            // On-demand D-Bus activation emits ("", ":1.x") while our first Notify call is already in flight.
            if (!had_owner && has_owner && n.call_slot_) {
                return 0;
            }
            n.call_slot_ = sd_bus_slot_unref(n.call_slot_);
            n.replaces_id_ = 0;
            n.pending_token_id_ = 0;
            n.pending_token_.clear();
            n.pending_.reset();
            return 0;
        }

        static int on_notify_reply(sd_bus_message *m, void *u, sd_bus_error *) {
            auto &n = self(u);
            n.call_slot_ = sd_bus_slot_unref(n.call_slot_);
            if (sd_bus_message_is_method_error(m, nullptr)) {
                const sd_bus_error *e = sd_bus_message_get_error(m);
                log::debug("notifications: Notify failed ({})", e && e->message ? e->message : "error");
                n.pending_.reset();
                return 0;
            }
            uint32_t id = 0;
            if (sd_bus_message_read(m, "u", &id) > 0 && id > 0) {
                n.replaces_id_ = id;
            }
            if (n.pending_) {
                auto next = std::move(*n.pending_);
                n.pending_.reset();
                n.send_now(next.title, next.body, {.width = next.width, .height = next.height, .rgba = next.rgba});
            }
            return 0;
        }

        static int on_closed(sd_bus_message *m, void *u, sd_bus_error *) {
            uint32_t id = 0, reason = 0;
            if (sd_bus_message_read(m, "uu", &id, &reason) >= 0) {
                auto &n = self(u);
                if (id != 0 && id == n.replaces_id_) {
                    n.replaces_id_ = 0;
                    if (n.pending_token_id_ == id) {
                        n.pending_token_id_ = 0;
                        n.pending_token_.clear();
                    }
                }
            }
            return 0;
        }

        static int on_activation_token(sd_bus_message *m, void *u, sd_bus_error *) {
            uint32_t id = 0;
            const char *token = nullptr;
            if (sd_bus_message_read(m, "us", &id, &token) >= 0 && token && *token) {
                auto &n = self(u);
                if (id != 0 && id == n.replaces_id_) {
                    n.pending_token_id_ = id;
                    n.pending_token_ = token;
                }
            }
            return 0;
        }

        static int on_action(sd_bus_message *m, void *u, sd_bus_error *) {
            uint32_t id = 0;
            const char *key = nullptr;
            if (sd_bus_message_read(m, "us", &id, &key) >= 0 && key) {
                auto &n = self(u);
                if (id != 0 && id == n.replaces_id_ && std::string_view(key) == "default" && n.on_activate_) {
                    std::string token;
                    if (n.pending_token_id_ == id) {
                        token = std::exchange(n.pending_token_, {});
                        n.pending_token_id_ = 0;
                    }
                    n.on_activate_(token);
                }
            }
            return 0;
        }
    };

    using NC = NotifierCalls;

    Notifier::Notifier(Bus &bus, std::move_only_function<void(std::string_view)> on_activate)
    : bus_(bus),
      on_activate_(std::move(on_activate)) {
        if (!bus_.get()) {
            return;
        }
        sd_bus_add_match(bus_.get(), &owner_slot_,
                         "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',"
                         "interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.freedesktop.Notifications'",
                         NC::on_owner_changed, this);
        sd_bus_add_match(bus_.get(), &closed_slot_,
                         "type='signal',sender='org.freedesktop.Notifications',path='/org/freedesktop/Notifications',"
                         "interface='org.freedesktop.Notifications',member='NotificationClosed'",
                         NC::on_closed, this);
        sd_bus_add_match(bus_.get(), &token_slot_,
                         "type='signal',sender='org.freedesktop.Notifications',path='/org/freedesktop/Notifications',"
                         "interface='org.freedesktop.Notifications',member='ActivationToken'",
                         NC::on_activation_token, this);
        sd_bus_add_match(bus_.get(), &action_slot_,
                         "type='signal',sender='org.freedesktop.Notifications',path='/org/freedesktop/Notifications',"
                         "interface='org.freedesktop.Notifications',member='ActionInvoked'",
                         NC::on_action, this);
        bus_.arm();
    }

    Notifier::~Notifier() {
        owner_slot_ = sd_bus_slot_unref(owner_slot_);
        call_slot_ = sd_bus_slot_unref(call_slot_);
        closed_slot_ = sd_bus_slot_unref(closed_slot_);
        token_slot_ = sd_bus_slot_unref(token_slot_);
        action_slot_ = sd_bus_slot_unref(action_slot_);
    }

    void Notifier::notify(std::string_view title, std::string_view body, Image cover) {
        if (!bus_.get()) {
            return;
        }
        if (call_slot_) {
            Pending next{.title = std::string(title), .body = std::string(body), .width = cover.width, .height = cover.height};
            next.rgba.assign(cover.rgba.begin(), cover.rgba.end());
            pending_ = std::move(next);
            return;
        }
        send_now(title, body, cover);
    }

    void Notifier::cancel_pending() {
        pending_.reset();
    }

    void Notifier::send_now(std::string_view title, std::string_view body, Image cover) {
        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_method_call(bus_.get(), &m, notify_bus, notify_path, notify_iface, "Notify") < 0) {
            return;
        }
        const std::string title_s(title);
        const std::string body_s = escape_markup(body);
        int r = sd_bus_message_append(m, "susss", "Lyren", replaces_id_, "lyren", title_s.c_str(), body_s.c_str());
        if (r >= 0) {
            r = sd_bus_message_open_container(m, 'a', "s");
            if (r >= 0 && on_activate_) {
                r = sd_bus_message_append(m, "ss", "default", "Show");
            }
            if (r >= 0) {
                r = sd_bus_message_close_container(m);
            }
        }
        if (r >= 0) {
            r = sd_bus_message_open_container(m, 'a', "{sv}");
            if (r >= 0) {
                r = sd_bus_message_append(m, "{sv}", "desktop-entry", "s", "lyren");
            }
            if (r >= 0) {
                r = sd_bus_message_append(m, "{sv}", "category", "s", "x-gnome.music");
            }
            if (r >= 0) {
                r = sd_bus_message_append(m, "{sv}", "transient", "b", 1);
            }
            if (r >= 0) {
                r = sd_bus_message_append(m, "{sv}", "suppress-sound", "b", 1);
            }
            if (r >= 0) {
                r = sd_bus_message_append(m, "{sv}", "urgency", "y", uint8_t{0});
            }
            const bool has_cover = cover.width > 0 && cover.height > 0 && cover.rgba.size() == static_cast<size_t>(cover.width) * static_cast<size_t>(cover.height) * 4;
            if (r >= 0 && has_cover) {
                const std::vector<uint8_t> straight = unpremultiply_rgba(cover.rgba);
                r = sd_bus_message_open_container(m, 'e', "sv");
                if (r >= 0) {
                    r = sd_bus_message_append(m, "s", "image-data");
                }
                if (r >= 0) {
                    r = sd_bus_message_open_container(m, 'v', "(iiibiiay)");
                }
                if (r >= 0) {
                    r = sd_bus_message_open_container(m, 'r', "iiibiiay");
                }
                if (r >= 0) {
                    r = sd_bus_message_append(m, "iiibii", static_cast<int32_t>(cover.width), static_cast<int32_t>(cover.height), static_cast<int32_t>(cover.width * 4), 1, 8, 4);
                }
                if (r >= 0) {
                    r = sd_bus_message_append_array(m, 'y', straight.data(), straight.size());
                }
                if (r >= 0) {
                    r = sd_bus_message_close_container(m); // r
                }
                if (r >= 0) {
                    r = sd_bus_message_close_container(m); // v
                }
                if (r >= 0) {
                    r = sd_bus_message_close_container(m); // e
                }
            }
            if (r >= 0) {
                r = sd_bus_message_close_container(m);
            }
        }
        if (r >= 0) {
            r = sd_bus_message_append(m, "i", int32_t{-1});
        }
        if (r >= 0) {
            r = sd_bus_call_async(bus_.get(), &call_slot_, m, NC::on_notify_reply, this, 0);
        }
        sd_bus_message_unref(m);
        if (r >= 0) {
            bus_.arm();
        }
    }

    void Notifier::close() {
        pending_.reset();
        pending_token_id_ = 0;
        pending_token_.clear();
        if (!bus_.get() || replaces_id_ == 0) {
            return;
        }
        const uint32_t id = std::exchange(replaces_id_, 0);
        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_method_call(bus_.get(), &m, notify_bus, notify_path, notify_iface, "CloseNotification") >= 0) {
            if (sd_bus_message_append(m, "u", id) >= 0) {
                sd_bus_send(bus_.get(), m, nullptr);
                bus_.arm();
            }
            sd_bus_message_unref(m);
        }
    }

} // namespace lyren
