#include "sys/notifications.hpp"

#include <systemd/sd-bus.h>

#include <limits>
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

        int append_cover(sd_bus_message *m, const Notifier::Icon &cover) {
            constexpr auto max_int = std::numeric_limits<int32_t>::max();
            if (!cover.width || !cover.height || cover.width > max_int / 4 || cover.height > max_int || cover.rgba.size() != uint64_t{cover.width} * cover.height * 4) {
                return 0;
            }
            int r = sd_bus_message_open_container(m, 'e', "sv");
            if (r < 0 || (r = sd_bus_message_append(m, "s", "image-data")) < 0) {
                return r;
            }
            if ((r = sd_bus_message_open_container(m, 'v', "(iiibiiay)")) < 0 || (r = sd_bus_message_open_container(m, 'r', "iiibiiay")) < 0) {
                return r;
            }
            r = sd_bus_message_append(m, "iiibii", static_cast<int32_t>(cover.width), static_cast<int32_t>(cover.height), static_cast<int32_t>(cover.width * 4), 1, 8, 4);
            if (r >= 0) {
                r = sd_bus_message_append_array(m, 'y', cover.rgba.data(), cover.rgba.size());
            }
            // Finish the image tuple, variant and dictionary entry.
            for (int depth = 3; depth > 0 && r >= 0; --depth) {
                r = sd_bus_message_close_container(m);
            }
            return r;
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
                auto next = std::exchange(n.pending_, std::nullopt);
                n.send_now(std::move(*next));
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
        sd_bus_add_match_async(bus_.get(), &owner_slot_,
                               "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',"
                               "interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.freedesktop.Notifications'",
                               NC::on_owner_changed, nullptr, this);
        sd_bus_match_signal_async(bus_.get(), &closed_slot_, notify_bus, notify_path, notify_iface, "NotificationClosed", NC::on_closed, nullptr, this);
        sd_bus_match_signal_async(bus_.get(), &token_slot_, notify_bus, notify_path, notify_iface, "ActivationToken", NC::on_activation_token, nullptr, this);
        sd_bus_match_signal_async(bus_.get(), &action_slot_, notify_bus, notify_path, notify_iface, "ActionInvoked", NC::on_action, nullptr, this);
        bus_.arm();
    }

    Notifier::~Notifier() {
        owner_slot_ = sd_bus_slot_unref(owner_slot_);
        call_slot_ = sd_bus_slot_unref(call_slot_);
        closed_slot_ = sd_bus_slot_unref(closed_slot_);
        token_slot_ = sd_bus_slot_unref(token_slot_);
        action_slot_ = sd_bus_slot_unref(action_slot_);
    }

    void Notifier::notify(std::string title, std::string body, Icon cover) {
        if (!bus_.get()) {
            return;
        }
        Pending next{std::move(title), std::move(body), std::move(cover)};
        if (call_slot_) {
            pending_ = std::move(next);
        } else {
            send_now(std::move(next));
        }
    }

    void Notifier::cancel_pending() {
        pending_.reset();
    }

    void Notifier::send_now(Pending notification) {
        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_method_call(bus_.get(), &m, notify_bus, notify_path, notify_iface, "Notify") < 0) {
            return;
        }
        auto &[title, body, cover] = notification;
        const auto escaped = escape_markup(body);
        int r = sd_bus_message_append(m, "susss", "Lyren", replaces_id_, "lyren", title.c_str(), escaped.c_str());
        if (r >= 0) {
            r = on_activate_ ? sd_bus_message_append(m, "as", 2, "default", "Show") : sd_bus_message_append(m, "as", 0);
        }
        if (r >= 0) {
            r = sd_bus_message_open_container(m, 'a', "{sv}");
        }
        auto hint = [&](const char *name, const char *type, auto value) {
            if (r >= 0) {
                r = sd_bus_message_append(m, "{sv}", name, type, value);
            }
        };
        hint("desktop-entry", "s", "lyren");
        hint("category", "s", "x-gnome.music");
        hint("transient", "b", 1);
        hint("suppress-sound", "b", 1);
        hint("urgency", "y", 0);
        if (r >= 0) {
            r = append_cover(m, cover);
        }
        if (r >= 0) {
            r = sd_bus_message_close_container(m);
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

} // namespace lyren
