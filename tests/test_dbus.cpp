#include <doctest/doctest.h>
#include <systemd/sd-bus.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core/loop.hpp"
#include "sys/bus.hpp"
#include "sys/notifications.hpp"
#include "sys/portal_shortcuts.hpp"
#include "sys/tray.hpp"

using namespace lyren;
using namespace std::chrono_literals;

namespace {

    template <class Pred>
    bool run_until(Loop &loop, Pred &&pred, std::chrono::milliseconds limit = 2000ms) {
        bool expired = false;
        auto timeout = loop.after(limit, [&] {
            expired = true;
            loop.quit();
        });
        while (!expired && !pred()) {
            loop.run();
        }
        loop.cancel(timeout);
        return pred();
    }

    void pump_for(Loop &loop, std::chrono::milliseconds ms) {
        auto t = loop.after(ms, [&] {
            loop.quit();
        });
        loop.run();
        loop.cancel(t);
    }

} // namespace

TEST_CASE("tray exposes StatusNotifierItem with /NO_DBUSMENU, forwards click/scroll/ContextMenu, and updates tooltip") {
    Loop loop;
    Bus server_bus(loop);
    Bus client_bus(loop);
    REQUIRE(server_bus.get() != nullptr);
    REQUIRE(client_bus.get() != nullptr);

    const char *unique = nullptr;
    REQUIRE(sd_bus_get_unique_name(server_bus.get(), &unique) >= 0);
    const std::string dest(unique);

    int activate_n = 0, toggle_n = 0, menu_calls = 0, menu_x = 0, menu_y = 0, scroll_delta = 0;
    bool scroll_horiz = false;
    auto tray = Tray::create(server_bus,
                             {.activate =
                                  [&] {
                                      ++activate_n;
                                  },
                              .context_menu =
                                  [&](int x, int y) {
                                      ++menu_calls;
                                      menu_x = x;
                                      menu_y = y;
                                  },
                              .toggle =
                                  [&] {
                                      ++toggle_n;
                                  },
                              .scroll =
                                  [&](int delta, bool horiz) {
                                      scroll_delta = delta;
                                      scroll_horiz = horiz;
                                  }},
                             {});
    REQUIRE(tray != nullptr);

    struct Reply {
        Loop &loop;
        std::string value;
        bool is_error = false;
        bool done = false;
    };
    auto finish = [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
        auto &r = *static_cast<Reply *>(u);
        r.is_error = sd_bus_message_is_method_error(m, nullptr) != 0;
        const char *v = nullptr;
        if (!r.is_error && (sd_bus_message_read(m, "v", "o", &v) > 0 || sd_bus_message_read(m, "v", "s", &v) > 0) && v) {
            r.value = v;
        }
        r.done = true;
        r.loop.quit();
        return 0;
    };
    auto call = [&](const char *path, const char *iface, const char *method, const char *types, auto &&...args) {
        Reply r{.loop = loop};
        sd_bus_slot *slot = nullptr;
        REQUIRE(sd_bus_call_method_async(client_bus.get(), &slot, dest.c_str(), path, iface, method, finish, &r, types, args...) >= 0);
        client_bus.arm();
        REQUIRE(run_until(loop, [&] {
            return r.done;
        }));
        sd_bus_slot_unref(slot);
        return r;
    };

    // 1. Menu property points to /NO_DBUSMENU so hosts invoke ContextMenu(x, y).
    CHECK(call("/StatusNotifierItem", "org.freedesktop.DBus.Properties", "Get", "ss", "org.kde.StatusNotifierItem", "Menu").value == "/NO_DBUSMENU");

    // 2. Activate, SecondaryActivate, ContextMenu(x, y), and Scroll route to handlers.
    CHECK_FALSE(call("/StatusNotifierItem", "org.kde.StatusNotifierItem", "Activate", "ii", int32_t{10}, int32_t{20}).is_error);
    CHECK_FALSE(call("/StatusNotifierItem", "org.kde.StatusNotifierItem", "SecondaryActivate", "ii", int32_t{10}, int32_t{20}).is_error);
    CHECK_FALSE(call("/StatusNotifierItem", "org.kde.StatusNotifierItem", "ContextMenu", "ii", int32_t{1840}, int32_t{1052}).is_error);
    CHECK_FALSE(call("/StatusNotifierItem", "org.kde.StatusNotifierItem", "Scroll", "is", int32_t{120}, "vertical").is_error);
    CHECK(activate_n == 1);
    CHECK(toggle_n == 1);
    CHECK(menu_calls == 1);
    CHECK(menu_x == 1840);
    CHECK(menu_y == 1052);
    CHECK(scroll_delta == 120);
    CHECK_FALSE(scroll_horiz);

    // 3. set_tooltip updates Title and emits NewToolTip.
    struct TipSig {
        Loop &loop;
        int count = 0;
    } tip_sig{.loop = loop};
    sd_bus_slot *tip_slot = nullptr;
    REQUIRE(sd_bus_add_match(
                client_bus.get(), &tip_slot, "type='signal',path='/StatusNotifierItem',interface='org.kde.StatusNotifierItem',member='NewToolTip'",
                [](sd_bus_message *, void *u, sd_bus_error *) -> int {
                    auto &s = *static_cast<TipSig *>(u);
                    ++s.count;
                    s.loop.quit();
                    return 0;
                },
                &tip_sig) >= 0);
    client_bus.arm();
    auto arm_timer = loop.after(30ms, [&] {
        tray->set_tooltip("Night Train", "Mira Chen");
    });
    REQUIRE(run_until(loop, [&] {
        return tip_sig.count >= 1;
    }));
    loop.cancel(arm_timer);
    sd_bus_slot_unref(tip_slot);
    CHECK(call("/StatusNotifierItem", "org.freedesktop.DBus.Properties", "Get", "ss", "org.kde.StatusNotifierItem", "Title").value == "Night Train");
}

TEST_CASE("notifier escapes markup, sends straight RGBA cover, forwards ActivationToken, cancels pending, and resets on daemon restart") {
    Loop loop;
    Bus srv(loop);
    Bus cli(loop);
    REQUIRE(srv.get() != nullptr);
    REQUIRE(cli.get() != nullptr);

    struct Recorded {
        uint32_t replaces_id = 0;
        std::string summary, body;
        bool suppress_sound = false, transient = false;
        uint8_t urgency = 99;
        int img_w = 0, img_h = 0;
        std::vector<uint8_t> img_rgba;
    };
    struct MockServer {
        Loop *loop;
        Bus *srv;
        uint32_t next_id = 40;
        std::vector<Recorded> calls;
        bool delay_next = true;
    } mock{.loop = &loop, .srv = &srv};

    auto on_notify = [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
        auto *ms = static_cast<MockServer *>(u);
        const char *app = nullptr, *icon = nullptr, *summary = nullptr, *body = nullptr;
        uint32_t replaces = 0;
        if (sd_bus_message_read(m, "susss", &app, &replaces, &icon, &summary, &body) < 0) {
            return -1;
        }
        Recorded rec{.replaces_id = replaces, .summary = summary ? summary : "", .body = body ? body : ""};
        sd_bus_message_skip(m, "as");
        if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
            while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                const char *k = nullptr;
                sd_bus_message_read_basic(m, 's', &k);
                const std::string_view key = k ? k : "";
                if (key == "suppress-sound") {
                    int b = 0;
                    sd_bus_message_read(m, "v", "b", &b);
                    rec.suppress_sound = b != 0;
                } else if (key == "transient") {
                    int b = 0;
                    sd_bus_message_read(m, "v", "b", &b);
                    rec.transient = b != 0;
                } else if (key == "urgency") {
                    sd_bus_message_read(m, "v", "y", &rec.urgency);
                } else if (key == "image-data") {
                    if (sd_bus_message_enter_container(m, 'v', "(iiibiiay)") >= 0 && sd_bus_message_enter_container(m, 'r', "iiibiiay") >= 0) {
                        int32_t w = 0, h = 0, stride = 0, bps = 0, ch = 0, alpha = 0;
                        sd_bus_message_read(m, "iiibii", &w, &h, &stride, &alpha, &bps, &ch);
                        const void *ptr = nullptr;
                        size_t len = 0;
                        sd_bus_message_read_array(m, 'y', &ptr, &len);
                        rec.img_w = w;
                        rec.img_h = h;
                        if (ptr && len) {
                            const auto *bytes = static_cast<const uint8_t *>(ptr);
                            rec.img_rgba.assign(bytes, bytes + len);
                        }
                        sd_bus_message_exit_container(m);
                        sd_bus_message_exit_container(m);
                    }
                } else {
                    sd_bus_message_skip(m, "v");
                }
                sd_bus_message_exit_container(m);
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_skip(m, "i");
        ms->calls.push_back(std::move(rec));
        const uint32_t assigned = replaces ? replaces : ++ms->next_id;
        if (ms->delay_next) {
            ms->delay_next = false;
            sd_bus_message_ref(m);
            ms->loop->after(35ms, [ms, m, assigned] {
                sd_bus_reply_method_return(m, "u", assigned);
                sd_bus_message_unref(m);
                ms->srv->arm();
                ms->loop->quit();
            });
            return 1;
        }
        ms->loop->quit();
        return sd_bus_reply_method_return(m, "u", assigned);
    };

    static const sd_bus_vtable vtable[] = {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD("Notify", "susssasa{sv}i", "u", on_notify, 0),
        SD_BUS_SIGNAL("NotificationClosed", "uu", 0),
        SD_BUS_SIGNAL("ActivationToken", "us", 0),
        SD_BUS_SIGNAL("ActionInvoked", "us", 0),
        SD_BUS_VTABLE_END,
    };
    sd_bus_slot *vslot = nullptr;
    REQUIRE(sd_bus_add_object_vtable(srv.get(), &vslot, "/org/freedesktop/Notifications", "org.freedesktop.Notifications", vtable, &mock) >= 0);
    REQUIRE(sd_bus_request_name(srv.get(), "org.freedesktop.Notifications", 0) >= 0);
    srv.arm();

    int activated = 0;
    std::string received_token;
    Notifier notifier(cli, [&](std::string_view token) {
        ++activated;
        received_token = token;
        loop.quit();
    });
    // Allow signal match rules to settle on the bus.
    pump_for(loop, 20ms);

    // 1. Markup escaping on body, straight RGBA cover image-data, and queued replacement.
    std::vector<uint8_t> straight{128, 255, 0, 128};
    notifier.notify("Song <A> & 1", "A & B <Live>", {.width = 1, .height = 1, .rgba = std::move(straight)});
    notifier.notify("Song B", "Artist B");

    REQUIRE(run_until(loop, [&] {
        return mock.calls.size() >= 2;
    }));
    REQUIRE(mock.calls.size() == 2);
    CHECK(mock.calls[0].replaces_id == 0);
    CHECK(mock.calls[0].summary == "Song <A> & 1");
    CHECK(mock.calls[0].body == "A &amp; B &lt;Live&gt;");
    CHECK(mock.calls[0].suppress_sound);
    CHECK(mock.calls[0].transient);
    CHECK(mock.calls[0].urgency == 0);
    CHECK(mock.calls[0].img_w == 1);
    CHECK(mock.calls[0].img_h == 1);
    REQUIRE(mock.calls[0].img_rgba.size() == 4);
    CHECK(mock.calls[0].img_rgba[0] == 128);
    CHECK(mock.calls[0].img_rgba[1] == 255);
    CHECK(mock.calls[0].img_rgba[2] == 0);
    CHECK(mock.calls[0].img_rgba[3] == 128);
    CHECK(mock.calls[1].replaces_id == 41);
    CHECK(mock.calls[1].summary == "Song B");

    // 2. cancel_pending() prevents a queued notification from sending after the in-flight reply returns.
    // Let Song B's D-Bus reply reach Notifier first so Song C starts a fresh in-flight call.
    pump_for(loop, 20ms);
    mock.delay_next = true;
    notifier.notify("Song C", "Artist C");
    notifier.notify("Song D (cancelled)", "Artist D");
    notifier.cancel_pending();
    REQUIRE(run_until(loop, [&] {
        return mock.calls.size() >= 3;
    }));
    pump_for(loop, 60ms);
    CHECK(mock.calls.size() == 3);
    CHECK(mock.calls[2].summary == "Song C");

    // 3. ActivationToken followed by ActionInvoked forwards the token to on_activate.
    sd_bus_emit_signal(srv.get(), "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "ActivationToken", "us", uint32_t{41}, "xdg-activation-tok");
    sd_bus_emit_signal(srv.get(), "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "ActionInvoked", "us", uint32_t{41}, "default");
    srv.arm();
    REQUIRE(run_until(loop, [&] {
        return activated == 1;
    }));
    CHECK(received_token == "xdg-activation-tok");

    // 4. Daemon restart (NameOwnerChanged) resets replaces_id to 0 so stale IDs never cross daemon instances.
    sd_bus_slot_unref(vslot);
    sd_bus_release_name(srv.get(), "org.freedesktop.Notifications");
    srv.arm();
    pump_for(loop, 30ms);

    Bus srv2(loop);
    REQUIRE(srv2.get() != nullptr);
    mock.srv = &srv2;
    sd_bus_slot *vslot2 = nullptr;
    REQUIRE(sd_bus_add_object_vtable(srv2.get(), &vslot2, "/org/freedesktop/Notifications", "org.freedesktop.Notifications", vtable, &mock) >= 0);
    REQUIRE(sd_bus_request_name(srv2.get(), "org.freedesktop.Notifications", 0) >= 0);
    srv2.arm();
    pump_for(loop, 30ms);

    notifier.notify("Song E", "Artist E");
    REQUIRE(run_until(loop, [&] {
        return mock.calls.size() >= 4;
    }));
    CHECK(mock.calls[3].replaces_id == 0);

    sd_bus_slot_unref(vslot2);
    sd_bus_release_name(srv2.get(), "org.freedesktop.Notifications");
}

TEST_CASE("global shortcuts portal restores saved bindings, prevents double-bind per session, and recovers after Session.Closed") {
    Loop loop;
    Bus srv(loop);
    Bus cli(loop);
    REQUIRE(srv.get() != nullptr);
    REQUIRE(cli.get() != nullptr);

    struct MockPortal {
        Loop *loop = nullptr;
        Bus *srv = nullptr;
        uint32_t version = 2;
        int session_seq = 0;
        std::string current_session;
        std::vector<std::string> saved_list;
        std::vector<std::string> last_bound_ids;
        int bind_calls = 0;
        int configure_calls = 0;
        int bind_return_count = 4; // simulate partial or full user authorization
        bool delay_bind = false;

        std::string req_path_from(sd_bus_message *m, std::string_view token) const {
            const char *sender = sd_bus_message_get_sender(m);
            std::string s = sender ? sender : "";
            if (!s.empty() && s.front() == ':') {
                s.erase(s.begin());
            }
            std::ranges::replace(s, '.', '_');
            return std::format("/org/freedesktop/portal/desktop/request/{}/{}", s, token);
        }

        static std::string read_handle_token(sd_bus_message *m) {
            std::string tok;
            if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
                while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                    const char *k = nullptr;
                    sd_bus_message_read_basic(m, 's', &k);
                    if (k && std::string_view(k) == "handle_token") {
                        const char *v = nullptr;
                        if (sd_bus_message_read(m, "v", "s", &v) > 0 && v) {
                            tok = v;
                        }
                    } else {
                        sd_bus_message_skip(m, "v");
                    }
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
            }
            return tok;
        }

        void send_shortcuts_response(const std::string &rpath, const std::vector<std::string> &ids, const char *trigger) {
            sd_bus_message *sig = nullptr;
            if (sd_bus_message_new_signal(srv->get(), &sig, rpath.c_str(), "org.freedesktop.portal.Request", "Response") >= 0) {
                sd_bus_message_append(sig, "u", uint32_t{0});
                sd_bus_message_open_container(sig, 'a', "{sv}");
                sd_bus_message_open_container(sig, 'e', "sv");
                sd_bus_message_append(sig, "s", "shortcuts");
                sd_bus_message_open_container(sig, 'v', "a(sa{sv})");
                sd_bus_message_open_container(sig, 'a', "(sa{sv})");
                for (const auto &id : ids) {
                    sd_bus_message_append(sig, "(sa{sv})", id.c_str(), 1, "trigger_description", "s", trigger);
                }
                sd_bus_message_close_container(sig);
                sd_bus_message_close_container(sig);
                sd_bus_message_close_container(sig);
                sd_bus_message_close_container(sig);
                sd_bus_send(srv->get(), sig, nullptr);
                sd_bus_message_unref(sig);
                srv->arm();
            }
        }
    } mock{.loop = &loop, .srv = &srv};

    auto create_session = [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
        auto *mp = static_cast<MockPortal *>(u);
        const std::string tok = MockPortal::read_handle_token(m);
        const std::string rpath = mp->req_path_from(m, tok);
        mp->current_session = std::format("/org/freedesktop/portal/desktop/session/lyren/s{}", ++mp->session_seq);
        const std::string sess = mp->current_session;
        sd_bus_reply_method_return(m, "o", rpath.c_str());
        mp->loop->defer([mp, rpath, sess] {
            sd_bus_emit_signal(mp->srv->get(), rpath.c_str(), "org.freedesktop.portal.Request", "Response", "ua{sv}", 0u, 1, "session_handle", "s", sess.c_str());
            mp->srv->arm();
        });
        return 1;
    };

    auto list_shortcuts = [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
        auto *mp = static_cast<MockPortal *>(u);
        sd_bus_message_skip(m, "o");
        const std::string tok = MockPortal::read_handle_token(m);
        const std::string rpath = mp->req_path_from(m, tok);
        // A quick portal can finish the request before the ListShortcuts method reply arrives.
        mp->send_shortcuts_response(rpath, mp->saved_list, "Saved");
        return sd_bus_reply_method_return(m, "o", rpath.c_str());
    };

    auto bind_shortcuts = [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
        auto *mp = static_cast<MockPortal *>(u);
        ++mp->bind_calls;
        sd_bus_message_skip(m, "o");
        mp->last_bound_ids.clear();
        if (sd_bus_message_enter_container(m, 'a', "(sa{sv})") >= 0) {
            while (sd_bus_message_enter_container(m, 'r', "sa{sv}") > 0) {
                const char *id = nullptr;
                sd_bus_message_read_basic(m, 's', &id);
                if (id) {
                    mp->last_bound_ids.emplace_back(id);
                }
                sd_bus_message_skip(m, "a{sv}");
                sd_bus_message_exit_container(m);
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_skip(m, "s");
        const std::string tok = MockPortal::read_handle_token(m);
        const std::string rpath = mp->req_path_from(m, tok);
        sd_bus_reply_method_return(m, "o", rpath.c_str());
        std::vector<std::string> reply_ids;
        const size_t n = std::min(mp->last_bound_ids.size(), static_cast<size_t>(std::max(0, mp->bind_return_count)));
        reply_ids.assign(mp->last_bound_ids.begin(), mp->last_bound_ids.begin() + static_cast<ptrdiff_t>(n));
        if (mp->delay_bind) {
            mp->delay_bind = false;
            mp->loop->after(35ms, [mp, rpath, reply_ids = std::move(reply_ids)] {
                mp->send_shortcuts_response(rpath, reply_ids, "Ctrl+Alt+P");
            });
        } else {
            mp->loop->defer([mp, rpath, reply_ids = std::move(reply_ids)] {
                mp->send_shortcuts_response(rpath, reply_ids, "Ctrl+Alt+P");
            });
        }
        return 1;
    };

    auto configure_shortcuts = [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
        auto *mp = static_cast<MockPortal *>(u);
        ++mp->configure_calls;
        mp->loop->quit();
        return sd_bus_reply_method_return(m, "");
    };

    auto get_version = [](sd_bus *, const char *, const char *, const char *, sd_bus_message *m, void *u, sd_bus_error *) -> int {
        return sd_bus_message_append(m, "u", static_cast<MockPortal *>(u)->version);
    };

    static const sd_bus_vtable portal_vtable[] = {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD("CreateSession", "a{sv}", "o", create_session, 0),
        SD_BUS_METHOD("ListShortcuts", "oa{sv}", "o", list_shortcuts, 0),
        SD_BUS_METHOD("BindShortcuts", "oa(sa{sv})sa{sv}", "o", bind_shortcuts, 0),
        SD_BUS_METHOD("ConfigureShortcuts", "osa{sv}", "", configure_shortcuts, 0),
        SD_BUS_SIGNAL("Activated", "osta{sv}", 0),
        SD_BUS_SIGNAL("ShortcutsChanged", "oa(sa{sv})", 0),
        SD_BUS_PROPERTY("version", "u", get_version, 0, SD_BUS_VTABLE_PROPERTY_CONST),
        SD_BUS_VTABLE_END,
    };

    sd_bus_slot *pslot = nullptr;
    REQUIRE(sd_bus_add_object_vtable(srv.get(), &pslot, "/org/freedesktop/portal/desktop", "org.freedesktop.portal.GlobalShortcuts", portal_vtable, &mock) >= 0);
    REQUIRE(sd_bus_request_name(srv.get(), "org.freedesktop.portal.Desktop", 0) >= 0);
    srv.arm();

    // 1. Fresh startup with empty ListShortcuts: does NOT auto-pop BindShortcuts on startup.
    int toggle_n = 0, lyrics_n = 0;
    std::unique_ptr<GlobalShortcuts> gs;
    gs = GlobalShortcuts::create(cli, {
                                          .toggle =
                                              [&] {
                                                  ++toggle_n;
                                              },
                                          .toggle_lyrics =
                                              [&] {
                                                  ++lyrics_n;
                                                  loop.quit();
                                              },
                                          .on_change =
                                              [&] {
                                                  loop.quit();
                                              },
                                      });
    REQUIRE(gs != nullptr);
    REQUIRE(run_until(loop, [&] {
        return gs->session_active();
    }));
    pump_for(loop, 40ms);
    CHECK(gs->available());
    CHECK(gs->shortcuts().empty());
    CHECK(mock.bind_calls == 0);

    // 2. Clicking Configure binds once (ignoring duplicate click while in flight); partial bind still routes v2 Configure to ConfigureShortcuts.
    mock.bind_return_count = 2;
    mock.delay_bind = true;
    gs->configure();
    gs->configure(); // duplicate while BindShortcuts is in flight must not clobber request
    REQUIRE(run_until(loop, [&] {
        return gs->shortcuts().size() == 2;
    }));
    CHECK(mock.bind_calls == 1);
    CHECK(mock.last_bound_ids == std::vector<std::string>{"play-pause", "next", "previous", "toggle-lyrics"});

    gs->configure();
    REQUIRE(run_until(loop, [&] {
        return mock.configure_calls == 1;
    }));
    CHECK(mock.bind_calls == 1);

    // 3. Activated signals dispatch to handlers.
    auto emit_activated = [&](const char *id) {
        sd_bus_message *sig = nullptr;
        REQUIRE(sd_bus_message_new_signal(srv.get(), &sig, "/org/freedesktop/portal/desktop", "org.freedesktop.portal.GlobalShortcuts", "Activated") >= 0);
        REQUIRE(sd_bus_message_append(sig, "ost", mock.current_session.c_str(), id, uint64_t{1}) >= 0);
        REQUIRE(sd_bus_message_open_container(sig, 'a', "{sv}") >= 0);
        REQUIRE(sd_bus_message_close_container(sig) >= 0);
        REQUIRE(sd_bus_send(srv.get(), sig, nullptr) >= 0);
        sd_bus_message_unref(sig);
        srv.arm();
    };
    emit_activated("play-pause");
    emit_activated("toggle-lyrics");
    REQUIRE(run_until(loop, [&] {
        return lyrics_n == 1;
    }));
    CHECK(toggle_n == 1);

    // 4. Session.Closed clears session/shortcuts while keeping available() true so Configure reconnects cleanly.
    const std::string closed_sess = mock.current_session;
    sd_bus_emit_signal(srv.get(), closed_sess.c_str(), "org.freedesktop.portal.Session", "Closed", "");
    srv.arm();
    REQUIRE(run_until(loop, [&] {
        return !gs->session_active();
    }));
    CHECK(gs->available());
    CHECK(gs->shortcuts().empty());

    mock.bind_return_count = 4;
    gs->configure();
    REQUIRE(run_until(loop, [&] {
        return gs->session_active() && gs->shortcuts().size() == 4;
    }));
    CHECK(mock.session_seq == 2);
    CHECK(mock.bind_calls == 2);
    gs.reset();

    // 5. Restart path (non-empty ListShortcuts) still calls BindShortcuts once to activate saved bindings on KDE,
    //    and v1 portal Configure opens a fresh session instead of calling BindShortcuts twice on the same session.
    mock.version = 1;
    mock.saved_list = {"play-pause", "next", "previous", "toggle-lyrics"};
    mock.bind_calls = 0;
    mock.bind_return_count = 4;
    const int base_sess = mock.session_seq;

    gs = GlobalShortcuts::create(cli, {
                                          .on_change =
                                              [&] {
                                                  loop.quit();
                                              },
                                      });
    REQUIRE(run_until(loop, [&] {
        return gs->shortcuts().size() == 4 && gs->shortcuts()[0].trigger == "Ctrl+Alt+P";
    }));
    CHECK(mock.bind_calls == 1);
    CHECK(mock.session_seq == base_sess + 1);

    // On v1 portal, clicking Configure opens a fresh session and binds once on it.
    gs->configure();
    REQUIRE(run_until(loop, [&] {
        return mock.bind_calls == 2 && gs->shortcuts().size() == 4;
    }));
    CHECK(mock.session_seq == base_sess + 2);

    gs.reset();
    sd_bus_slot_unref(pslot);
    sd_bus_release_name(srv.get(), "org.freedesktop.portal.Desktop");
}
