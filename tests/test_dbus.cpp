#include <doctest/doctest.h>
#include <systemd/sd-bus.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

#include "core/loop.hpp"
#include "sys/bus.hpp"
#include "sys/gnome_extension.hpp"
#include "sys/lyrics_bus.hpp"
#include "sys/paths.hpp"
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

namespace {

    template <class OnReply, class... Args>
    void call_dbus(Loop &loop, Bus &client, const std::string &dest, const char *path, const char *iface, const char *method, OnReply &&on_reply, const char *sig, Args &&...args) {
        struct Ctx {
            Loop &loop;
            OnReply &fn;
            bool done = false;
        } ctx{loop, on_reply};
        sd_bus_slot *slot = nullptr;
        REQUIRE(sd_bus_call_method_async(
                    client.get(), &slot, dest.c_str(), path, iface, method,
                    [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
                        auto &c = *static_cast<Ctx *>(u);
                        c.fn(m);
                        c.done = true;
                        c.loop.quit();
                        return 0;
                    },
                    &ctx, sig, std::forward<Args>(args)...) >= 0);
        client.arm();
        REQUIRE(run_until(loop, [&] {
            return ctx.done;
        }));
        sd_bus_slot_unref(slot);
    }

} // namespace

TEST_CASE("tray exposes com.canonical.dbusmenu on /MenuBar when enabled, emits LayoutUpdated, and dispatches clicks") {
    Loop loop;
    Bus server_bus(loop);
    Bus client_bus(loop);
    REQUIRE(server_bus.get() != nullptr);
    REQUIRE(client_bus.get() != nullptr);

    const char *unique = nullptr;
    REQUIRE(sd_bus_get_unique_name(server_bus.get(), &unique) >= 0);
    const std::string dest(unique);

    int show_n = 0, toggle_n = 0, prev_n = 0, next_n = 0, lyrics_n = 0, quit_n = 0;
    auto tray = Tray::create(server_bus,
                             {
                                 .toggle =
                                     [&] {
                                         ++toggle_n;
                                     },
                                 .next =
                                     [&] {
                                         ++next_n;
                                     },
                                 .previous =
                                     [&] {
                                         ++prev_n;
                                     },
                                 .toggle_lyrics =
                                     [&] {
                                         ++lyrics_n;
                                     },
                                 .show =
                                     [&] {
                                         ++show_n;
                                     },
                                 .quit =
                                     [&] {
                                         ++quit_n;
                                     },
                             },
                             {}, true);
    REQUIRE(tray != nullptr);
    tray->set_menu_state({
        .track_label = "foo_bar · Artist",
        .has_track = true,
        .playing = true,
        .can_prev = true,
        .can_next = true,
        .lyrics_enabled = true,
    });

    // 1. SNI Menu property points to /MenuBar.
    std::string menu_path;
    call_dbus(
        loop, client_bus, dest, "/StatusNotifierItem", "org.freedesktop.DBus.Properties", "Get",
        [&](sd_bus_message *m) {
            const char *v = nullptr;
            if (sd_bus_message_read(m, "v", "o", &v) > 0 && v) {
                menu_path = v;
            }
        },
        "ss", "org.kde.StatusNotifierItem", "Menu");
    CHECK(menu_path == "/MenuBar");

    // 2. GetLayout returns revision >= 2, escaped mnemonic label, and checkmark toggle-state = 1.
    uint32_t revision = 0;
    std::string open_label;
    int32_t lyrics_state = -1;
    int child_count = 0;
    call_dbus(
        loop, client_bus, dest, "/MenuBar", "com.canonical.dbusmenu", "GetLayout",
        [&](sd_bus_message *m) {
            if (sd_bus_message_read(m, "u", &revision) >= 0 && sd_bus_message_enter_container(m, 'r', "ia{sv}av") > 0) {
                int32_t root_id = -1;
                sd_bus_message_read_basic(m, 'i', &root_id);
                sd_bus_message_skip(m, "a{sv}");
                if (sd_bus_message_enter_container(m, 'a', "v") > 0) {
                    while (sd_bus_message_enter_container(m, 'v', "(ia{sv}av)") > 0) {
                        if (sd_bus_message_enter_container(m, 'r', "ia{sv}av") > 0) {
                            int32_t id = 0;
                            sd_bus_message_read_basic(m, 'i', &id);
                            ++child_count;
                            if (sd_bus_message_enter_container(m, 'a', "{sv}") > 0) {
                                while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                                    const char *k = nullptr;
                                    sd_bus_message_read_basic(m, 's', &k);
                                    const std::string_view key = k ? k : "";
                                    if (id == 1 && key == "label") {
                                        const char *v = nullptr;
                                        if (sd_bus_message_read(m, "v", "s", &v) > 0 && v) {
                                            open_label = v;
                                        }
                                    } else if (id == 7 && key == "toggle-state") {
                                        sd_bus_message_read(m, "v", "i", &lyrics_state);
                                    } else {
                                        sd_bus_message_skip(m, "v");
                                    }
                                    sd_bus_message_exit_container(m);
                                }
                                sd_bus_message_exit_container(m);
                            }
                            sd_bus_message_skip(m, "av");
                            sd_bus_message_exit_container(m);
                        }
                        sd_bus_message_exit_container(m);
                    }
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
            }
        },
        "iias", int32_t{0}, int32_t{-1}, 0);
    CHECK(revision >= 2);
    CHECK(child_count == 9);
    CHECK(open_label == "foo__bar · Artist");
    CHECK(lyrics_state == 1);

    // 3. GetGroupProperties with an empty id list returns all 9 items per spec; GetProperty returns single fields.
    int group_count = 0;
    call_dbus(
        loop, client_bus, dest, "/MenuBar", "com.canonical.dbusmenu", "GetGroupProperties",
        [&](sd_bus_message *m) {
            if (sd_bus_message_enter_container(m, 'a', "(ia{sv})") > 0) {
                while (sd_bus_message_skip(m, "(ia{sv})") > 0) {
                    ++group_count;
                }
                sd_bus_message_exit_container(m);
            }
        },
        "aias", 0, 0);
    CHECK(group_count == 9);

    int32_t prop_state = -1;
    call_dbus(
        loop, client_bus, dest, "/MenuBar", "com.canonical.dbusmenu", "GetProperty",
        [&](sd_bus_message *m) {
            sd_bus_message_read(m, "v", "i", &prop_state);
        },
        "is", int32_t{7}, "toggle-state");
    CHECK(prop_state == 1);

    // 4. LayoutUpdated fires when menu state changes.
    struct SigCtx {
        Loop &loop;
        uint32_t rev = 0;
        int count = 0;
    } sig{loop};
    sd_bus_slot *sslot = nullptr;
    REQUIRE(sd_bus_add_match(
                client_bus.get(), &sslot, "type='signal',path='/MenuBar',interface='com.canonical.dbusmenu',member='LayoutUpdated'",
                [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
                    auto &s = *static_cast<SigCtx *>(u);
                    int32_t parent = -1;
                    sd_bus_message_read(m, "ui", &s.rev, &parent);
                    ++s.count;
                    s.loop.quit();
                    return 0;
                },
                &sig) >= 0);
    client_bus.arm();
    auto upd = loop.after(20ms, [&] {
        tray->set_menu_state({
            .track_label = "Next Song",
            .has_track = true,
            .playing = false,
            .can_prev = true,
            .can_next = true,
            .lyrics_enabled = false,
        });
    });
    REQUIRE(run_until(loop, [&] {
        return sig.count == 1;
    }));
    loop.cancel(upd);
    sd_bus_slot_unref(sslot);
    CHECK(sig.rev == revision + 1);

    // 5. Event("clicked") dispatches to the matching handlers.
    for (int32_t id : {1, 3, 4, 5, 7, 9}) {
        call_dbus(loop, client_bus, dest, "/MenuBar", "com.canonical.dbusmenu", "Event", [](sd_bus_message *) {}, "isvu", id, "clicked", "s", "", uint32_t{0});
    }
    CHECK(show_n == 1);
    CHECK(toggle_n == 1);
    CHECK(prev_n == 1);
    CHECK(next_n == 1);
    CHECK(lyrics_n == 1);
    CHECK(quit_n == 1);
}

TEST_CASE("lyrics bus publishes word-timed lines, filters minor clock drift, preserves sync_clock, routes controls, and tracks presenter ownership") {
    Loop loop;
    Bus server_bus(loop);
    Bus client_bus(loop);
    REQUIRE(server_bus.get() != nullptr);
    REQUIRE(client_bus.get() != nullptr);

    const char *unique = nullptr;
    REQUIRE(sd_bus_get_unique_name(server_bus.get(), &unique) >= 0);
    const std::string dest(unique);

    // Pre-acquire presenter bus name before LyricsBus starts to test NameHasOwner startup detection.
    REQUIRE(sd_bus_request_name(client_bus.get(), LyricsBus::presenter_bus_name, 0) >= 0);
    client_bus.arm();

    bool set_enabled_val = false, set_island_val = false;
    int aux_n = 0, like_n = 0, show_n = 0, offset_delta = 0;
    LyricsClock live_reply{.advancing = true, .position_us = 99'000'000, .rate = 1.0, .monotonic_us = 200'000'000};
    std::vector<bool> presenter_events;
    auto lb = LyricsBus::create(server_bus, {
                                                .set_enabled =
                                                    [&](bool on) {
                                                        set_enabled_val = on;
                                                    },
                                                .set_island =
                                                    [&](bool on) {
                                                        set_island_val = on;
                                                    },
                                                .cycle_aux =
                                                    [&] {
                                                        ++aux_n;
                                                    },
                                                .toggle_like =
                                                    [&] {
                                                        ++like_n;
                                                    },
                                                .adjust_offset =
                                                    [&](int32_t d) {
                                                        offset_delta += d;
                                                    },
                                                .show_window =
                                                    [&] {
                                                        ++show_n;
                                                    },
                                                .live_clock =
                                                    [&] {
                                                        return live_reply;
                                                    },
                                                .on_presenter_changed =
                                                    [&](bool avail) {
                                                        presenter_events.push_back(avail);
                                                        loop.quit();
                                                    },
                                            });
    REQUIRE(lb != nullptr);
    REQUIRE(run_until(loop, [&] {
        return !lb->presenter_pending();
    }));
    CHECK(lb->presenter_available());
    REQUIRE_FALSE(presenter_events.empty());
    CHECK(presenter_events.back() == true);

    // Releasing the presenter bus name notifies LyricsBus dynamically.
    REQUIRE(sd_bus_release_name(client_bus.get(), LyricsBus::presenter_bus_name) >= 0);
    client_bus.arm();
    REQUIRE(run_until(loop, [&] {
        return !lb->presenter_available();
    }));
    CHECK(presenter_events.back() == false);

    // Publish lyrics state and verify PropertiesChanged + Lines marshaling + Clock drift filter.
    struct ChangedCtx {
        Loop &loop;
        std::vector<std::string> props;
        int64_t last_clock_pos = -1;
        int signals = 0;
    } cctx{loop};
    sd_bus_slot *mslot = nullptr;
    REQUIRE(sd_bus_add_match(
                client_bus.get(), &mslot, "type='signal',path='/org/mpris/MediaPlayer2',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'",
                [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
                    auto &c = *static_cast<ChangedCtx *>(u);
                    const char *iface = nullptr;
                    if (sd_bus_message_read_basic(m, 's', &iface) > 0 && iface && std::string_view(iface) == "lyren.Lyrics") {
                        ++c.signals;
                        if (sd_bus_message_enter_container(m, 'a', "{sv}") > 0) {
                            while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                                const char *k = nullptr;
                                sd_bus_message_read_basic(m, 's', &k);
                                const std::string_view key = k ? k : "";
                                if (k) {
                                    c.props.emplace_back(k);
                                }
                                if (key == "Clock") {
                                    int adv = 0;
                                    double rate = 0;
                                    int64_t mono = 0;
                                    sd_bus_message_read(m, "v", "(bxdx)", &adv, &c.last_clock_pos, &rate, &mono);
                                } else {
                                    sd_bus_message_skip(m, "v");
                                }
                                sd_bus_message_exit_container(m);
                            }
                            sd_bus_message_exit_container(m);
                        }
                        c.loop.quit();
                    }
                    return 0;
                },
                &cctx) >= 0);
    client_bus.arm();

    std::vector<LyricLine> lines{
        {.time = 1.5, .text = "你好", .translation = "Hello", .romanization = "ni hao", .words = {{1500, 400, 0, 3}, {1900, 400, 3, 6}}},
    };
    LyricsBusState st{
        .enabled = true,
        .island = false,
        .aux = LyricAux::both,
        .title = "Song",
        .artist = "Singer",
        .duration_us = 180'000'000,
        .liked = true,
        .can_like = true,
        .offset_ms = -500,
        .track_at = 1.0,
        .lyrics_serial = 1,
        .style = {.lines = 2,
                  .align = LyricAlign::left,
                  .font_size = 34.0,
                  .sung_color = "#8aa4ffff",
                  .text_color = "#ffffffff",
                  .outline_color = "#000000a0",
                  .accent_color = "#8aa4ffff",
                  .opacity = 0.9},
        .clock = {.advancing = true, .position_us = 5'000'000, .rate = 1.0, .monotonic_us = 100'000'000},
    };
    auto pub1 = loop.after(15ms, [&] {
        lb->update(st, lines);
    });
    REQUIRE(run_until(loop, [&] {
        return cctx.signals == 1;
    }));
    loop.cancel(pub1);
    CHECK(std::ranges::contains(cctx.props, std::string_view("Enabled")));
    CHECK(std::ranges::contains(cctx.props, std::string_view("Lines")));
    CHECK(std::ranges::contains(cctx.props, std::string_view("Style")));
    CHECK(std::ranges::contains(cctx.props, std::string_view("Clock")));
    // Emitted Clock comes from the committed state rather than being overwritten by live_clock.
    CHECK(cctx.last_clock_pos == 5'000'000);

    // Updating an unrelated field (Liked) with a naturally extrapolated Clock (10ms drift) must NOT re-emit Clock or Lines.
    cctx.props.clear();
    st.liked = false;
    st.clock.monotonic_us += 2'000'000;
    st.clock.position_us += 2'010'000;
    auto pub2 = loop.after(15ms, [&] {
        lb->update(st, lines);
    });
    REQUIRE(run_until(loop, [&] {
        return cctx.signals == 2;
    }));
    loop.cancel(pub2);
    CHECK(cctx.props == std::vector<std::string>{"Liked"});

    // sync_clock emits the exact seek anchor (not live_clock), while external Get("Clock") reads live_clock.
    cctx.props.clear();
    auto pub3 = loop.after(15ms, [&] {
        lb->sync_clock({.advancing = true, .position_us = 42'000'000, .rate = 1.0, .monotonic_us = 105'000'000});
    });
    REQUIRE(run_until(loop, [&] {
        return cctx.signals == 3;
    }));
    loop.cancel(pub3);
    CHECK(cctx.props == std::vector<std::string>{"Clock"});
    CHECK(cctx.last_clock_pos == 42'000'000);

    // check_clock detects buffering/stall transitions and re-emits Clock.
    cctx.props.clear();
    auto pub4 = loop.after(15ms, [&] {
        lb->check_clock({.advancing = false, .position_us = 42'200'000, .rate = 1.0, .monotonic_us = 105'200'000});
    });
    REQUIRE(run_until(loop, [&] {
        return cctx.signals == 4;
    }));
    loop.cancel(pub4);
    CHECK(cctx.props == std::vector<std::string>{"Clock"});
    CHECK(cctx.last_clock_pos == 42'200'000);

    int64_t get_clock_pos = -1;
    call_dbus(
        loop, client_bus, dest, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties", "Get",
        [&](sd_bus_message *m) {
            int adv = 0;
            double rate = 0;
            int64_t mono = 0;
            sd_bus_message_read(m, "v", "(bxdx)", &adv, &get_clock_pos, &rate, &mono);
        },
        "ss", "lyren.Lyrics", "Clock");
    CHECK(get_clock_pos == live_reply.position_us);

    // Read back Lines property and verify exact word-timing round-trip.
    int64_t time_ms = 0;
    std::string text, trans, roma;
    uint32_t w0_start = 0, w0_dur = 0, w0_from = 0, w0_to = 0;
    call_dbus(
        loop, client_bus, dest, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties", "Get",
        [&](sd_bus_message *m) {
            if (sd_bus_message_enter_container(m, 'v', "a(xsssa(uuuu))") > 0 && sd_bus_message_enter_container(m, 'a', "(xsssa(uuuu))") > 0 &&
                sd_bus_message_enter_container(m, 'r', "xsssa(uuuu)") > 0) {
                const char *tx = nullptr, *tr = nullptr, *ro = nullptr;
                sd_bus_message_read(m, "xsss", &time_ms, &tx, &tr, &ro);
                text = tx ? tx : "";
                trans = tr ? tr : "";
                roma = ro ? ro : "";
                if (sd_bus_message_enter_container(m, 'a', "(uuuu)") > 0) {
                    sd_bus_message_read(m, "(uuuu)", &w0_start, &w0_dur, &w0_from, &w0_to);
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
                sd_bus_message_exit_container(m);
                sd_bus_message_exit_container(m);
            }
        },
        "ss", "lyren.Lyrics", "Lines");
    CHECK(time_ms == 1500);
    CHECK(text == "你好");
    CHECK(trans == "Hello");
    CHECK(roma == "ni hao");
    CHECK(w0_start == 1500);
    CHECK(w0_dur == 400);
    CHECK(w0_from == 0);
    CHECK(w0_to == 3);

    // Control methods invoke registered handlers.
    auto invoke = [&](const char *method, const char *sig, auto &&...args) {
        call_dbus(loop, client_bus, dest, "/org/mpris/MediaPlayer2", "lyren.Lyrics", method, [](sd_bus_message *) {}, sig, std::forward<decltype(args)>(args)...);
    };
    invoke("SetEnabled", "b", 1);
    invoke("SetMode", "s", "island");
    invoke("CycleAux", "");
    invoke("ToggleLike", "");
    invoke("AdjustOffset", "i", int32_t{-500});
    invoke("ShowWindow", "");
    CHECK(set_enabled_val);
    CHECK(set_island_val);
    CHECK(aux_n == 1);
    CHECK(like_n == 1);
    CHECK(offset_delta == -500);
    CHECK(show_n == 1);

    sd_bus_slot_unref(mslot);
}

TEST_CASE("gnome extension installs embedded files, auto-enables after relogin, detects updates, and uninstalls cleanly") {
    REQUIRE(gnome_extension_files().size() == 8);

    Loop loop;
    Bus srv_bus(loop);
    Bus cli_bus(loop);
    REQUIRE(srv_bus.get() != nullptr);
    REQUIRE(cli_bus.get() != nullptr);

    const std::string mock_bus = std::format("lyren.test.GnomeExt{}", ::getpid());
    const std::filesystem::path tmp_root = std::filesystem::temp_directory_path() / std::format("lyren-gnome-ext-test-{}", ::getpid());
    std::filesystem::remove_all(tmp_root);
    struct TempCleanup {
        std::filesystem::path p;
        ~TempCleanup() {
            std::error_code ec;
            std::filesystem::remove_all(p, ec);
        }
    } cleanup{tmp_root};

    struct MockShell {
        bool known = false;
        bool allow_disable = true;
        int state = 99; // UNINSTALLED
        int enable_calls = 0;
        int disable_calls = 0;
        int uninstall_calls = 0;

        static int get_info(sd_bus_message *m, void *u, sd_bus_error *) {
            const char *id = nullptr;
            if (int r = sd_bus_message_read(m, "s", &id); r < 0) {
                return r;
            }
            auto &s = *static_cast<MockShell *>(u);
            sd_bus_message *reply = nullptr;
            if (int r = sd_bus_message_new_method_return(m, &reply); r < 0) {
                return r;
            }
            int r = sd_bus_message_open_container(reply, 'a', "{sv}");
            if (r >= 0 && s.known) {
                r = sd_bus_message_append(reply, "{sv}", "state", "d", static_cast<double>(s.state));
            }
            if (r >= 0) {
                r = sd_bus_message_close_container(reply);
            }
            if (r >= 0) {
                r = sd_bus_send(sd_bus_message_get_bus(m), reply, nullptr);
            }
            sd_bus_message_unref(reply);
            return r < 0 ? r : 1;
        }

        static int enable(sd_bus_message *m, void *u, sd_bus_error *) {
            const char *id = nullptr;
            if (int r = sd_bus_message_read(m, "s", &id); r < 0) {
                return r;
            }
            auto &s = *static_cast<MockShell *>(u);
            ++s.enable_calls;
            if (s.known) {
                s.state = 1; // ACTIVE
            }
            return sd_bus_reply_method_return(m, "b", static_cast<int>(s.known));
        }

        static int disable(sd_bus_message *m, void *u, sd_bus_error *) {
            const char *id = nullptr;
            if (int r = sd_bus_message_read(m, "s", &id); r < 0) {
                return r;
            }
            auto &s = *static_cast<MockShell *>(u);
            ++s.disable_calls;
            if (!s.allow_disable) {
                return sd_bus_reply_method_return(m, "b", 0);
            }
            if (s.known) {
                s.state = 2; // INACTIVE
            }
            return sd_bus_reply_method_return(m, "b", 1);
        }

        static int uninstall(sd_bus_message *m, void *u, sd_bus_error *) {
            const char *id = nullptr;
            if (int r = sd_bus_message_read(m, "s", &id); r < 0) {
                return r;
            }
            auto &s = *static_cast<MockShell *>(u);
            ++s.uninstall_calls;
            s.known = false;
            s.state = 99;
            return sd_bus_reply_method_return(m, "b", 1);
        }
    } mock;

    static const sd_bus_vtable mock_vtable[] = {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD("GetExtensionInfo", "s", "a{sv}", MockShell::get_info, 0),
        SD_BUS_METHOD("EnableExtension", "s", "b", MockShell::enable, 0),
        SD_BUS_METHOD("DisableExtension", "s", "b", MockShell::disable, 0),
        SD_BUS_METHOD("UninstallExtension", "s", "b", MockShell::uninstall, 0),
        SD_BUS_VTABLE_END,
    };

    sd_bus_slot *srv_slot = nullptr;
    REQUIRE(sd_bus_add_object_vtable(srv_bus.get(), &srv_slot, "/org/gnome/Shell/Extensions", "org.gnome.Shell.Extensions", mock_vtable, &mock) >= 0);
    REQUIRE(sd_bus_request_name(srv_bus.get(), mock_bus.c_str(), 0) >= 0);
    srv_bus.arm();

    std::vector<bool> toggled_events;
    auto ext = GnomeExtension::create(cli_bus,
                                      {
                                          .on_change =
                                              [&] {
                                                  loop.quit();
                                              },
                                          .on_toggled =
                                              [&](bool active) {
                                                  toggled_events.push_back(active);
                                              },
                                      },
                                      tmp_root, mock_bus);
    REQUIRE(ext != nullptr);
    REQUIRE(run_until(loop, [&] {
        return ext->available() && ext->status() == GnomeExtension::Status::not_installed;
    }));

    // 1. First install on Wayland writes all embedded files and transitions to `relogin` when GNOME Shell hasn't scanned the dir yet.
    ext->install();
    REQUIRE(run_until(loop, [&] {
        return !ext->busy() && ext->status() == GnomeExtension::Status::relogin;
    }));
    const auto ext_dir = tmp_root / std::string(GnomeExtension::uuid);
    CHECK(ext->installed_in_user_dir());
    CHECK_FALSE(ext->outdated());
    CHECK(std::filesystem::is_regular_file(ext_dir / "metadata.json"));
    CHECK(std::filesystem::is_regular_file(ext_dir / "extension.js"));
    CHECK(mock.enable_calls == 1);

    // 2. Simulate re-login: GNOME Shell now recognizes the directory as INACTIVE (2); refresh auto-enables once and fires on_toggled(true).
    mock.known = true;
    mock.state = 2;
    ext->refresh();
    REQUIRE(run_until(loop, [&] {
        return !ext->busy() && ext->status() == GnomeExtension::Status::enabled;
    }));
    CHECK(mock.enable_calls == 2);
    REQUIRE(toggled_events == std::vector<bool>{true});

    // 3. Stale extra file alone flags outdated() and install() cleans it up.
    {
        std::ofstream stale(ext_dir / "obsolete.js");
        stale << "old";
    }
    ext->refresh();
    REQUIRE(run_until(loop, [&] {
        return ext->outdated();
    }));
    ext->install();
    CHECK_FALSE(ext->outdated());
    CHECK_FALSE(std::filesystem::exists(ext_dir / "obsolete.js"));

    // 3b. Transitional GNOME Shell state (ACTIVATING = 8) does not falsely flip enabled -> disabled.
    mock.state = 8;
    ext->refresh();
    pump_for(loop, 40ms);
    CHECK(ext->status() == GnomeExtension::Status::enabled);
    mock.state = 1;

    // 4. DisableExtension returning false keeps enabled status and does NOT emit on_toggled(false); returning true disables cleanly.
    mock.allow_disable = false;
    ext->set_enabled(false);
    REQUIRE(run_until(loop, [&] {
        return !ext->busy() && mock.disable_calls == 1;
    }));
    CHECK(ext->status() == GnomeExtension::Status::enabled);
    CHECK(toggled_events == std::vector<bool>{true});

    mock.allow_disable = true;
    ext->set_enabled(false);
    REQUIRE(run_until(loop, [&] {
        return !ext->busy() && ext->status() == GnomeExtension::Status::disabled;
    }));
    CHECK(mock.disable_calls == 2);
    CHECK(toggled_events == std::vector<bool>{true, false});

    // 5. Uninstall calls UninstallExtension, removes user files, and returns to not_installed.
    ext->uninstall();
    REQUIRE(run_until(loop, [&] {
        return !ext->busy() && ext->status() == GnomeExtension::Status::not_installed;
    }));
    CHECK(mock.uninstall_calls == 1);
    CHECK_FALSE(std::filesystem::exists(ext_dir));
    CHECK_FALSE(ext->installed_in_user_dir());

    sd_bus_slot_unref(srv_slot);
    sd_bus_release_name(srv_bus.get(), mock_bus.c_str());
}

TEST_CASE("remove_user_data_dirs deletes all owned directories without following symlinks") {
    const std::filesystem::path base = std::filesystem::temp_directory_path() / std::format("lyren-purge-test-{}", ::getpid());
    std::filesystem::remove_all(base);
    struct Cleanup {
        std::filesystem::path p;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(p, ec);
        }
    } cleanup{base};

    const auto cfg = base / "config" / "lyren";
    const auto st = base / "state" / "lyren";
    const auto cache = base / "cache" / "lyren";
    const auto ext_src = base / "repo-ext";
    const auto ext_link = base / "data" / "gnome-shell" / "extensions" / "lyren-lyrics@huxint.github.io";

    std::filesystem::create_directories(cfg / "themes");
    std::filesystem::create_directories(st);
    std::filesystem::create_directories(cache / "audio");
    std::filesystem::create_directories(ext_src);
    std::filesystem::create_directories(ext_link.parent_path());
    std::ofstream(cfg / "config.toml") << "a = 1\n";
    std::ofstream(cfg / "themes" / "custom.toml") << "b = 2\n";
    std::ofstream(st / "lyren.db") << "db";
    std::ofstream(st / "credentials") << "cred";
    std::ofstream(cache / "audio" / "track") << "pcm";
    std::ofstream(ext_src / "metadata.json") << "{}";
    std::filesystem::create_directory_symlink(ext_src, ext_link);

    const paths::UserDataDirs dirs{.config = cfg, .state = st, .cache = cache, .gnome_extension = ext_link};
    CHECK(paths::remove_user_data_dirs(dirs));
    CHECK_FALSE(std::filesystem::exists(cfg));
    CHECK_FALSE(std::filesystem::exists(st));
    CHECK_FALSE(std::filesystem::exists(cache));
    CHECK_FALSE(std::filesystem::exists(std::filesystem::symlink_status(ext_link)));
    // Symlink target outside user extensions dir must remain untouched.
    CHECK(std::filesystem::is_regular_file(ext_src / "metadata.json"));
    // Repeated removal when already absent is a clean no-op.
    CHECK(paths::remove_user_data_dirs(dirs));
}
