#include "sys/portal_shortcuts.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <array>
#include <format>
#include <string_view>
#include <utility>

#include "core/i18n.hpp"
#include "core/log.hpp"

namespace lyren {

    namespace {
        constexpr const char *portal_bus = "org.freedesktop.portal.Desktop";
        constexpr const char *portal_path = "/org/freedesktop/portal/desktop";
        constexpr const char *gs_iface = "org.freedesktop.portal.GlobalShortcuts";
        constexpr const char *req_iface = "org.freedesktop.portal.Request";
        constexpr const char *sess_iface = "org.freedesktop.portal.Session";

        struct ActionDef {
            const char *id;
            std::string_view label;
        };

        constexpr std::array<ActionDef, 4> portal_actions{{
            {"play-pause", "Play / Pause"},
            {"next", "Next"},
            {"previous", "Previous"},
            {"toggle-lyrics", "Desktop lyrics"},
        }};

        bool parse_shortcuts_array(sd_bus_message *m, std::vector<GlobalShortcutInfo> &out) {
            if (sd_bus_message_enter_container(m, 'a', "(sa{sv})") < 0) {
                return false;
            }
            out.clear();
            int r = 0;
            while ((r = sd_bus_message_enter_container(m, 'r', "sa{sv}")) > 0) {
                const char *id = nullptr;
                if (sd_bus_message_read_basic(m, 's', &id) < 0) {
                    return false;
                }
                GlobalShortcutInfo info{.id = id ? id : ""};
                if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) {
                    return false;
                }
                while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
                    const char *k = nullptr;
                    if (sd_bus_message_read_basic(m, 's', &k) < 0) {
                        return false;
                    }
                    const std::string_view key = k ? k : "";
                    if ((key == "description" || key == "trigger_description") && sd_bus_message_verify_type(m, 'v', "s") > 0) {
                        const char *v = nullptr;
                        if (sd_bus_message_read(m, "v", "s", &v) >= 0 && v) {
                            if (key == "description") {
                                info.description = v;
                            } else {
                                info.trigger = v;
                            }
                        }
                    } else if (sd_bus_message_skip(m, "v") < 0) {
                        return false;
                    }
                    if (sd_bus_message_exit_container(m) < 0) {
                        return false;
                    }
                }
                if (r < 0 || sd_bus_message_exit_container(m) < 0 || sd_bus_message_exit_container(m) < 0) {
                    return false;
                }
                if (!info.id.empty()) {
                    out.push_back(std::move(info));
                }
            }
            if (r < 0) {
                return false;
            }
            return sd_bus_message_exit_container(m) >= 0;
        }
    } // namespace

    struct PortalShortcutCalls {
        static GlobalShortcuts &self(void *u) {
            return *static_cast<GlobalShortcuts *>(u);
        }

        static int on_owner_changed(sd_bus_message *m, void *u, sd_bus_error *) {
            const char *name = nullptr, *old_owner = nullptr, *new_owner = nullptr;
            if (sd_bus_message_read(m, "sss", &name, &old_owner, &new_owner) < 0) {
                return 0;
            }
            if (!name || std::string_view(name) != portal_bus) {
                return 0;
            }
            auto &gs = self(u);
            const bool had_owner = old_owner && *old_owner;
            const bool has_owner = new_owner && *new_owner;
            // On-demand D-Bus activation emits ("", ":1.x") while our initial CreateSession is already in flight.
            if (!had_owner && has_owner && (!gs.session_.empty() || gs.pending_ != GlobalShortcuts::PendingOp::none)) {
                return 0;
            }
            gs.close_session(false);
            gs.portal_version_ = 1;
            gs.portal_available_ = false;
            gs.pending_configure_ = false;
            if (has_owner) {
                gs.query_version();
                gs.start_session();
            }
            gs.notify_change();
            return 0;
        }

        static int on_version_reply(sd_bus_message *m, void *u, sd_bus_error *) {
            auto &gs = self(u);
            gs.version_slot_ = sd_bus_slot_unref(gs.version_slot_);
            if (sd_bus_message_is_method_error(m, nullptr)) {
                return 0;
            }
            uint32_t ver = 0;
            if (sd_bus_message_read(m, "v", "u", &ver) > 0 && ver > 0) {
                gs.portal_version_ = ver;
            }
            return 0;
        }

        static int on_call_reply(sd_bus_message *m, void *u, sd_bus_error *) {
            auto &gs = self(u);
            gs.call_slot_ = sd_bus_slot_unref(gs.call_slot_);
            if (sd_bus_message_is_method_error(m, nullptr)) {
                const sd_bus_error *e = sd_bus_message_get_error(m);
                log::debug("global shortcuts: portal call failed ({})", e && e->message ? e->message : "error");
                gs.response_slot_ = sd_bus_slot_unref(gs.response_slot_);
                const auto failed_op = std::exchange(gs.pending_, GlobalShortcuts::PendingOp::none);
                gs.pending_configure_ = false;
                if (failed_op == GlobalShortcuts::PendingOp::create_session && gs.portal_available_) {
                    gs.portal_available_ = false;
                    gs.notify_change();
                }
                return 0;
            }
            const char *handle = nullptr;
            if (gs.pending_ != GlobalShortcuts::PendingOp::none && sd_bus_message_read(m, "o", &handle) > 0 && handle && *handle) {
                // Rebind response match only if the portal returned a non-standard handle path.
                const std::string expected = gs.request_path(std::format("lyren_gs_{}", gs.token_seq_));
                if (expected != handle) {
                    gs.watch_response(handle);
                }
            }
            return 0;
        }

        static int on_response(sd_bus_message *m, void *u, sd_bus_error *) {
            auto &gs = self(u);
            gs.response_slot_ = sd_bus_slot_unref(gs.response_slot_);
            const auto op = std::exchange(gs.pending_, GlobalShortcuts::PendingOp::none);
            uint32_t code = 2;
            if (sd_bus_message_read(m, "u", &code) < 0) {
                return 0;
            }
            if (code != 0) {
                log::debug("global shortcuts: request dismissed/failed (code {})", code);
                gs.pending_configure_ = false;
                if (op == GlobalShortcuts::PendingOp::bind_shortcuts) {
                    gs.bound_.clear();
                    gs.notify_change();
                }
                return 0;
            }
            std::string session_handle;
            std::vector<GlobalShortcutInfo> shortcuts;
            bool got_shortcuts = false;
            if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
                int r = 0;
                while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
                    const char *k = nullptr;
                    if (sd_bus_message_read_basic(m, 's', &k) < 0) {
                        break;
                    }
                    const std::string_view key = k ? k : "";
                    if (key == "session_handle") {
                        const char *sh = nullptr;
                        if (sd_bus_message_verify_type(m, 'v', "s") > 0 && sd_bus_message_read(m, "v", "s", &sh) > 0 && sh) {
                            session_handle = sh;
                        } else if (sd_bus_message_verify_type(m, 'v', "o") > 0 && sd_bus_message_read(m, "v", "o", &sh) > 0 && sh) {
                            session_handle = sh;
                        } else {
                            sd_bus_message_skip(m, "v");
                        }
                    } else if (key == "shortcuts" && sd_bus_message_verify_type(m, 'v', "a(sa{sv})") > 0) {
                        if (sd_bus_message_enter_container(m, 'v', "a(sa{sv})") >= 0) {
                            got_shortcuts = parse_shortcuts_array(m, shortcuts);
                            sd_bus_message_exit_container(m);
                        }
                    } else {
                        sd_bus_message_skip(m, "v");
                    }
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
            }

            if (op == GlobalShortcuts::PendingOp::create_session && !session_handle.empty()) {
                gs.session_ = std::move(session_handle);
                gs.portal_available_ = true;
                gs.session_bound_ = false;
                gs.session_bind_ok_ = false;
                sd_bus_add_match(gs.bus_.get(), &gs.activated_slot_,
                                 "type='signal',sender='org.freedesktop.portal.Desktop',path='/org/freedesktop/portal/desktop',"
                                 "interface='org.freedesktop.portal.GlobalShortcuts',member='Activated'",
                                 on_activated, &gs);
                sd_bus_add_match(gs.bus_.get(), &gs.changed_slot_,
                                 "type='signal',sender='org.freedesktop.portal.Desktop',path='/org/freedesktop/portal/desktop',"
                                 "interface='org.freedesktop.portal.GlobalShortcuts',member='ShortcutsChanged'",
                                 on_shortcuts_changed, &gs);
                const std::string closed_rule = std::format("type='signal',sender='org.freedesktop.portal.Desktop',path='{}',"
                                                            "interface='org.freedesktop.portal.Session',member='Closed'",
                                                            gs.session_);
                sd_bus_add_match(gs.bus_.get(), &gs.closed_slot_, closed_rule.c_str(), on_session_closed, &gs);
                log::debug("global shortcuts: session ready ({})", gs.session_);
                gs.notify_change();
                if (std::exchange(gs.pending_configure_, false)) {
                    gs.bind_shortcuts();
                } else {
                    gs.list_shortcuts();
                }
            } else if (op == GlobalShortcuts::PendingOp::list_shortcuts) {
                // Only auto-bind on startup when the backend already has saved bindings to restore for this session
                // (e.g. KDE's KGlobalAccel only activates actions once BindShortcuts runs on the new session).
                if (got_shortcuts && !shortcuts.empty()) {
                    gs.bind_shortcuts();
                } else {
                    gs.bound_.clear();
                    gs.notify_change();
                    if (std::exchange(gs.pending_configure_, false)) {
                        gs.bind_shortcuts();
                    }
                }
            } else if (op == GlobalShortcuts::PendingOp::bind_shortcuts) {
                gs.session_bind_ok_ = true;
                if (got_shortcuts) {
                    gs.bound_ = std::move(shortcuts);
                } else {
                    gs.bound_.clear();
                }
                gs.notify_change();
                if (std::exchange(gs.pending_configure_, false) && gs.portal_version_ >= 2) {
                    gs.configure_shortcuts();
                }
            }
            return 0;
        }

        static int on_activated(sd_bus_message *m, void *u, sd_bus_error *) {
            auto &gs = self(u);
            const char *sess = nullptr, *id = nullptr;
            uint64_t ts = 0;
            if (sd_bus_message_read(m, "ost", &sess, &id, &ts) < 0 || !sess || !id || gs.session_ != sess) {
                return 0;
            }
            const std::string_view action = id;
            if (action == "play-pause" && gs.h_.toggle) {
                gs.h_.toggle();
            } else if (action == "next" && gs.h_.next) {
                gs.h_.next();
            } else if (action == "previous" && gs.h_.previous) {
                gs.h_.previous();
            } else if (action == "toggle-lyrics" && gs.h_.toggle_lyrics) {
                gs.h_.toggle_lyrics();
            }
            return 0;
        }

        static int on_shortcuts_changed(sd_bus_message *m, void *u, sd_bus_error *) {
            auto &gs = self(u);
            const char *sess = nullptr;
            if (sd_bus_message_read_basic(m, 'o', &sess) < 0 || !sess || gs.session_ != sess) {
                return 0;
            }
            std::vector<GlobalShortcutInfo> next;
            if (parse_shortcuts_array(m, next)) {
                gs.bound_ = std::move(next);
                gs.notify_change();
            }
            return 0;
        }

        static int on_session_closed(sd_bus_message *, void *u, sd_bus_error *) {
            auto &gs = self(u);
            gs.close_session(false);
            gs.notify_change();
            return 0;
        }
    };

    using PSC = PortalShortcutCalls;

    std::unique_ptr<GlobalShortcuts> GlobalShortcuts::create(Bus &bus, Handlers h) {
        if (!bus.get()) {
            return nullptr;
        }
        std::unique_ptr<GlobalShortcuts> gs(new GlobalShortcuts(bus, std::move(h)));
        sd_bus_add_match(bus.get(), &gs->owner_slot_,
                         "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/"
                         "DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.freedesktop.portal.Desktop'",
                         PSC::on_owner_changed, gs.get());
        gs->query_version();
        gs->start_session();
        bus.arm();
        return gs;
    }

    GlobalShortcuts::~GlobalShortcuts() {
        close_session(true);
        version_slot_ = sd_bus_slot_unref(version_slot_);
        owner_slot_ = sd_bus_slot_unref(owner_slot_);
    }

    std::string GlobalShortcuts::next_token() {
        return std::format("lyren_gs_{}", ++token_seq_);
    }

    std::string GlobalShortcuts::request_path(std::string_view token) const {
        const char *unique = nullptr;
        if (!bus_.get() || sd_bus_get_unique_name(bus_.get(), &unique) < 0 || !unique || !*unique) {
            return {};
        }
        std::string sender(unique);
        if (!sender.empty() && sender.front() == ':') {
            sender.erase(sender.begin());
        }
        std::ranges::replace(sender, '.', '_');
        return std::format("/org/freedesktop/portal/desktop/request/{}/{}", sender, token);
    }

    bool GlobalShortcuts::watch_response(const std::string &req_path) {
        response_slot_ = sd_bus_slot_unref(response_slot_);
        if (req_path.empty() || !bus_.get()) {
            return false;
        }
        const std::string rule = std::format("type='signal',sender='{}',path='{}',interface='{}',member='Response'", portal_bus, req_path, req_iface);
        return sd_bus_add_match(bus_.get(), &response_slot_, rule.c_str(), PSC::on_response, this) >= 0;
    }

    void GlobalShortcuts::query_version() {
        if (!bus_.get()) {
            return;
        }
        version_slot_ = sd_bus_slot_unref(version_slot_);
        sd_bus_call_method_async(bus_.get(), &version_slot_, portal_bus, portal_path, "org.freedesktop.DBus.Properties", "Get", PSC::on_version_reply, this, "ss", gs_iface,
                                 "version");
        bus_.arm();
    }

    void GlobalShortcuts::start_session() {
        if (!bus_.get()) {
            return;
        }
        const std::string token = next_token();
        const std::string sess_token = std::format("lyren_sess_{}", token_seq_);
        if (!watch_response(request_path(token))) {
            return;
        }
        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_method_call(bus_.get(), &m, portal_bus, portal_path, gs_iface, "CreateSession") < 0) {
            response_slot_ = sd_bus_slot_unref(response_slot_);
            return;
        }
        int r = sd_bus_message_open_container(m, 'a', "{sv}");
        if (r >= 0) {
            r = sd_bus_message_append(m, "{sv}", "handle_token", "s", token.c_str());
        }
        if (r >= 0) {
            r = sd_bus_message_append(m, "{sv}", "session_handle_token", "s", sess_token.c_str());
        }
        if (r >= 0) {
            r = sd_bus_message_close_container(m);
        }
        if (r >= 0) {
            call_slot_ = sd_bus_slot_unref(call_slot_);
            pending_ = PendingOp::create_session;
            r = sd_bus_call_async(bus_.get(), &call_slot_, m, PSC::on_call_reply, this, 0);
        }
        sd_bus_message_unref(m);
        if (r < 0) {
            response_slot_ = sd_bus_slot_unref(response_slot_);
            pending_ = PendingOp::none;
            return;
        }
        bus_.arm();
    }

    void GlobalShortcuts::close_session(bool send_close) {
        call_slot_ = sd_bus_slot_unref(call_slot_);
        response_slot_ = sd_bus_slot_unref(response_slot_);
        activated_slot_ = sd_bus_slot_unref(activated_slot_);
        changed_slot_ = sd_bus_slot_unref(changed_slot_);
        closed_slot_ = sd_bus_slot_unref(closed_slot_);
        pending_ = PendingOp::none;
        if (send_close && !session_.empty() && bus_.get()) {
            sd_bus_message *m = nullptr;
            if (sd_bus_message_new_method_call(bus_.get(), &m, portal_bus, session_.c_str(), sess_iface, "Close") >= 0) {
                sd_bus_send(bus_.get(), m, nullptr);
                sd_bus_message_unref(m);
                bus_.arm();
            }
        }
        session_.clear();
        bound_.clear();
        session_bound_ = false;
        session_bind_ok_ = false;
    }

    void GlobalShortcuts::list_shortcuts() {
        if (!bus_.get() || session_.empty() || pending_ != PendingOp::none) {
            return;
        }
        const std::string token = next_token();
        if (!watch_response(request_path(token))) {
            return;
        }
        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_method_call(bus_.get(), &m, portal_bus, portal_path, gs_iface, "ListShortcuts") < 0) {
            response_slot_ = sd_bus_slot_unref(response_slot_);
            return;
        }
        int r = sd_bus_message_append(m, "o", session_.c_str());
        if (r >= 0) {
            r = sd_bus_message_open_container(m, 'a', "{sv}");
        }
        if (r >= 0) {
            r = sd_bus_message_append(m, "{sv}", "handle_token", "s", token.c_str());
        }
        if (r >= 0) {
            r = sd_bus_message_close_container(m);
        }
        if (r >= 0) {
            call_slot_ = sd_bus_slot_unref(call_slot_);
            pending_ = PendingOp::list_shortcuts;
            r = sd_bus_call_async(bus_.get(), &call_slot_, m, PSC::on_call_reply, this, 0);
        }
        sd_bus_message_unref(m);
        if (r < 0) {
            response_slot_ = sd_bus_slot_unref(response_slot_);
            pending_ = PendingOp::none;
            return;
        }
        bus_.arm();
    }

    void GlobalShortcuts::bind_shortcuts() {
        if (!bus_.get() || session_.empty() || session_bound_ || pending_ != PendingOp::none) {
            return;
        }
        const std::string token = next_token();
        if (!watch_response(request_path(token))) {
            return;
        }
        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_method_call(bus_.get(), &m, portal_bus, portal_path, gs_iface, "BindShortcuts") < 0) {
            response_slot_ = sd_bus_slot_unref(response_slot_);
            return;
        }
        int r = sd_bus_message_append(m, "o", session_.c_str());
        if (r >= 0) {
            r = sd_bus_message_open_container(m, 'a', "(sa{sv})");
        }
        for (const auto &a : portal_actions) {
            const std::string desc(tr(a.label));
            if (r >= 0) {
                r = sd_bus_message_open_container(m, 'r', "sa{sv}");
            }
            if (r >= 0) {
                r = sd_bus_message_append(m, "s", a.id);
            }
            if (r >= 0) {
                r = sd_bus_message_open_container(m, 'a', "{sv}");
            }
            if (r >= 0) {
                r = sd_bus_message_append(m, "{sv}", "description", "s", desc.c_str());
            }
            if (r >= 0) {
                r = sd_bus_message_close_container(m);
            }
            if (r >= 0) {
                r = sd_bus_message_close_container(m);
            }
        }
        if (r >= 0) {
            r = sd_bus_message_close_container(m);
        }
        if (r >= 0) {
            r = sd_bus_message_append(m, "s", ""); // parent_window
        }
        if (r >= 0) {
            r = sd_bus_message_open_container(m, 'a', "{sv}");
        }
        if (r >= 0) {
            r = sd_bus_message_append(m, "{sv}", "handle_token", "s", token.c_str());
        }
        if (r >= 0) {
            r = sd_bus_message_close_container(m);
        }
        if (r >= 0) {
            call_slot_ = sd_bus_slot_unref(call_slot_);
            pending_ = PendingOp::bind_shortcuts;
            r = sd_bus_call_async(bus_.get(), &call_slot_, m, PSC::on_call_reply, this, 0);
        }
        sd_bus_message_unref(m);
        if (r < 0) {
            response_slot_ = sd_bus_slot_unref(response_slot_);
            pending_ = PendingOp::none;
            return;
        }
        session_bound_ = true;
        bus_.arm();
    }

    void GlobalShortcuts::configure_shortcuts() {
        if (!bus_.get() || session_.empty()) {
            return;
        }
        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_method_call(bus_.get(), &m, portal_bus, portal_path, gs_iface, "ConfigureShortcuts") < 0) {
            return;
        }
        int r = sd_bus_message_append(m, "os", session_.c_str(), "");
        if (r >= 0) {
            r = sd_bus_message_open_container(m, 'a', "{sv}");
        }
        if (r >= 0) {
            r = sd_bus_message_close_container(m);
        }
        if (r >= 0) {
            sd_bus_send(bus_.get(), m, nullptr);
            bus_.arm();
        }
        sd_bus_message_unref(m);
    }

    void GlobalShortcuts::configure() {
        if (!bus_.get()) {
            return;
        }
        if (pending_ != PendingOp::none) {
            if (pending_ == PendingOp::create_session || pending_ == PendingOp::list_shortcuts) {
                pending_configure_ = true;
            }
            return;
        }
        if (session_.empty()) {
            pending_configure_ = true;
            start_session();
            return;
        }
        if (!session_bound_) {
            bind_shortcuts();
            return;
        }
        if (portal_version_ >= 2 && session_bind_ok_) {
            configure_shortcuts();
            return;
        }
        // Portal v1 (no ConfigureShortcuts) or a previously dismissed/failed bind:
        // BindShortcuts can only be called once per session, so reopen a fresh session.
        close_session(true);
        pending_configure_ = true;
        start_session();
    }

    void GlobalShortcuts::notify_change() {
        if (h_.on_change) {
            h_.on_change();
        }
    }

} // namespace lyren
