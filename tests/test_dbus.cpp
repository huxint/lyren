#include <doctest/doctest.h>
#include <systemd/sd-bus.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core/i18n.hpp"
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

TEST_CASE("tray exposes com.canonical.dbusmenu layout, property updates, and batch error handling over D-Bus") {
    set_language(Language::en);
    Loop loop;
    Bus server_bus(loop);
    Bus client_bus(loop);
    REQUIRE(server_bus.get() != nullptr);
    REQUIRE(client_bus.get() != nullptr);

    const char *unique = nullptr;
    REQUIRE(sd_bus_get_unique_name(server_bus.get(), &unique) >= 0);
    REQUIRE(unique != nullptr);
    const std::string dest(unique);

    int toggle_n = 0, prev_n = 0, next_n = 0, lyrics_n = 0, mini_n = 0, show_n = 0, quit_n = 0;
    auto tray = Tray::create(server_bus,
                             {
                                 .toggle =
                                     [&] {
                                         ++toggle_n;
                                     },
                                 .previous =
                                     [&] {
                                         ++prev_n;
                                     },
                                 .next =
                                     [&] {
                                         ++next_n;
                                     },
                                 .toggle_lyrics =
                                     [&] {
                                         ++lyrics_n;
                                     },
                                 .toggle_mini =
                                     [&] {
                                         ++mini_n;
                                     },
                                 .show_window =
                                     [&] {
                                         ++show_n;
                                     },
                                 .quit =
                                     [&] {
                                         ++quit_n;
                                     },
                             },
                             {});
    REQUIRE(tray != nullptr);

    // 1. SNI Menu property points to /MenuBar.
    struct PropCtx {
        std::string path;
        bool done = false;
        Loop *loop = nullptr;
    } prop_ctx{.loop = &loop};
    sd_bus_slot *slot = nullptr;
    REQUIRE(sd_bus_call_method_async(
                client_bus.get(), &slot, dest.c_str(), "/StatusNotifierItem", "org.freedesktop.DBus.Properties", "Get",
                [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
                    auto *c = static_cast<PropCtx *>(u);
                    const char *o = nullptr;
                    if (sd_bus_message_read(m, "v", "o", &o) > 0 && o) {
                        c->path = o;
                    }
                    c->done = true;
                    c->loop->quit();
                    return 0;
                },
                &prop_ctx, "ss", "org.kde.StatusNotifierItem", "Menu") >= 0);
    client_bus.arm();
    REQUIRE(run_until(loop, [&] {
        return prop_ctx.done;
    }));
    sd_bus_slot_unref(slot);
    CHECK(prop_ctx.path == "/MenuBar");

    // 2. Tray::update emits both LayoutUpdated and ItemsPropertiesUpdated with changed enabled/label/toggle-state.
    struct SigCtx {
        uint32_t layout_rev = 0;
        std::map<int32_t, std::map<std::string, std::string>> prop_updates;
        Loop *loop = nullptr;
    } sig_ctx{.loop = &loop};
    sd_bus_slot *layout_slot = nullptr;
    sd_bus_slot *props_slot = nullptr;
    REQUIRE(sd_bus_add_match(
                client_bus.get(), &layout_slot, "type='signal',path='/MenuBar',interface='com.canonical.dbusmenu',member='LayoutUpdated'",
                [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
                    uint32_t rev = 0;
                    int32_t parent = -1;
                    if (sd_bus_message_read(m, "ui", &rev, &parent) >= 0 && parent == 0) {
                        auto *c = static_cast<SigCtx *>(u);
                        c->layout_rev = rev;
                        if (!c->prop_updates.empty()) {
                            c->loop->quit();
                        }
                    }
                    return 0;
                },
                &sig_ctx) >= 0);
    REQUIRE(sd_bus_add_match(
                client_bus.get(), &props_slot, "type='signal',path='/MenuBar',interface='com.canonical.dbusmenu',member='ItemsPropertiesUpdated'",
                [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
                    auto *c = static_cast<SigCtx *>(u);
                    if (sd_bus_message_enter_container(m, 'a', "(ia{sv})") >= 0) {
                        while (sd_bus_message_enter_container(m, 'r', "ia{sv}") > 0) {
                            int32_t id = 0;
                            sd_bus_message_read_basic(m, 'i', &id);
                            if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
                                while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                                    const char *k = nullptr;
                                    sd_bus_message_read_basic(m, 's', &k);
                                    const std::string key = k ? k : "";
                                    if (sd_bus_message_verify_type(m, 'v', "s") > 0) {
                                        const char *v = nullptr;
                                        sd_bus_message_read(m, "v", "s", &v);
                                        c->prop_updates[id][key] = v ? v : "";
                                    } else if (sd_bus_message_verify_type(m, 'v', "b") > 0) {
                                        int v = 0;
                                        sd_bus_message_read(m, "v", "b", &v);
                                        c->prop_updates[id][key] = v ? "true" : "false";
                                    } else if (sd_bus_message_verify_type(m, 'v', "i") > 0) {
                                        int32_t v = 0;
                                        sd_bus_message_read(m, "v", "i", &v);
                                        c->prop_updates[id][key] = std::to_string(v);
                                    } else {
                                        sd_bus_message_skip(m, "v");
                                    }
                                    sd_bus_message_exit_container(m);
                                }
                                sd_bus_message_exit_container(m);
                            }
                            sd_bus_message_exit_container(m);
                        }
                        sd_bus_message_exit_container(m);
                    }
                    if (c->layout_rev >= 2 && !c->prop_updates.empty()) {
                        c->loop->quit();
                    }
                    return 0;
                },
                &sig_ctx) >= 0);
    client_bus.arm();
    auto arm_timer = loop.after(30ms, [&] {
        tray->update({.title = "Night Train",
                      .subtitle = "Mira Chen",
                      .has_track = true,
                      .playing = true,
                      .can_prev = false,
                      .can_next = true,
                      .lyrics_visible = true,
                      .mini_mode = true,
                      .language = Language::en});
    });
    REQUIRE(run_until(loop, [&] {
        return sig_ctx.layout_rev >= 2 && !sig_ctx.prop_updates.empty();
    }));
    loop.cancel(arm_timer);
    sd_bus_slot_unref(layout_slot);
    sd_bus_slot_unref(props_slot);
    CHECK(sig_ctx.layout_rev == 2);
    CHECK(sig_ctx.prop_updates[1]["label"] == "Pause");
    CHECK(sig_ctx.prop_updates[1]["enabled"] == "true");
    CHECK(sig_ctx.prop_updates[1]["icon-name"] == "media-playback-pause");
    CHECK(sig_ctx.prop_updates[3]["enabled"] == "true");
    CHECK(sig_ctx.prop_updates[5]["toggle-state"] == "1");
    CHECK(sig_ctx.prop_updates[6]["toggle-state"] == "1");

    // 3. GetLayout returns revision 2 and 9 child entries.
    struct LayoutResult {
        uint32_t rev = 0;
        int children = 0;
        bool done = false;
        Loop *loop = nullptr;
    } lr{.loop = &loop};
    sd_bus_message *gl = nullptr;
    REQUIRE(sd_bus_message_new_method_call(client_bus.get(), &gl, dest.c_str(), "/MenuBar", "com.canonical.dbusmenu", "GetLayout") >= 0);
    REQUIRE(sd_bus_message_append(gl, "iias", int32_t{0}, int32_t{-1}, 0) >= 0);
    REQUIRE(sd_bus_call_async(
                client_bus.get(), &slot, gl,
                [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
                    auto *r = static_cast<LayoutResult *>(u);
                    if (sd_bus_message_read(m, "u", &r->rev) >= 0 && sd_bus_message_enter_container(m, 'r', "ia{sv}av") >= 0) {
                        int32_t root_id = -1;
                        sd_bus_message_read_basic(m, 'i', &root_id);
                        sd_bus_message_skip(m, "a{sv}");
                        if (sd_bus_message_enter_container(m, 'a', "v") >= 0) {
                            while (sd_bus_message_skip(m, "v") > 0) {
                                ++r->children;
                            }
                            sd_bus_message_exit_container(m);
                        }
                        sd_bus_message_exit_container(m);
                    }
                    r->done = true;
                    r->loop->quit();
                    return 0;
                },
                &lr, 0) >= 0);
    sd_bus_message_unref(gl);
    client_bus.arm();
    REQUIRE(run_until(loop, [&] {
        return lr.done;
    }));
    sd_bus_slot_unref(slot);
    CHECK(lr.rev == 2);
    CHECK(lr.children == 9);

    // 4. AboutToShowGroup reports unknown item IDs in idErrors.
    struct ShowGroupResult {
        std::vector<int32_t> updates, errs;
        bool done = false;
        Loop *loop = nullptr;
    } sgr{.loop = &loop};
    sd_bus_message *asg = nullptr;
    REQUIRE(sd_bus_message_new_method_call(client_bus.get(), &asg, dest.c_str(), "/MenuBar", "com.canonical.dbusmenu", "AboutToShowGroup") >= 0);
    REQUIRE(sd_bus_message_open_container(asg, 'a', "i") >= 0);
    for (int32_t id : {0, 1, 99}) {
        REQUIRE(sd_bus_message_append(asg, "i", id) >= 0);
    }
    REQUIRE(sd_bus_message_close_container(asg) >= 0);
    REQUIRE(sd_bus_call_async(
                client_bus.get(), &slot, asg,
                [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
                    auto *r = static_cast<ShowGroupResult *>(u);
                    if (sd_bus_message_enter_container(m, 'a', "i") >= 0) {
                        int32_t v = 0;
                        while (sd_bus_message_read_basic(m, 'i', &v) > 0) {
                            r->updates.push_back(v);
                        }
                        sd_bus_message_exit_container(m);
                    }
                    if (sd_bus_message_enter_container(m, 'a', "i") >= 0) {
                        int32_t v = 0;
                        while (sd_bus_message_read_basic(m, 'i', &v) > 0) {
                            r->errs.push_back(v);
                        }
                        sd_bus_message_exit_container(m);
                    }
                    r->done = true;
                    r->loop->quit();
                    return 0;
                },
                &sgr, 0) >= 0);
    sd_bus_message_unref(asg);
    client_bus.arm();
    REQUIRE(run_until(loop, [&] {
        return sgr.done;
    }));
    sd_bus_slot_unref(slot);
    CHECK(sgr.updates.empty());
    CHECK(sgr.errs == std::vector<int32_t>{99});

    // 5. EventGroup invokes enabled items, ignores disabled Previous (id=2), and reports invalid id=99 in idErrors.
    struct EvResult {
        std::vector<int32_t> errs;
        bool is_error = false;
        bool done = false;
        Loop *loop = nullptr;
    } er{.loop = &loop};
    auto call_event_group = [&](std::initializer_list<int32_t> ids) {
        er = {.loop = &loop};
        sd_bus_message *eg = nullptr;
        REQUIRE(sd_bus_message_new_method_call(client_bus.get(), &eg, dest.c_str(), "/MenuBar", "com.canonical.dbusmenu", "EventGroup") >= 0);
        REQUIRE(sd_bus_message_open_container(eg, 'a', "(isvu)") >= 0);
        for (int32_t id : ids) {
            REQUIRE(sd_bus_message_open_container(eg, 'r', "isvu") >= 0);
            REQUIRE(sd_bus_message_append(eg, "is", id, "clicked") >= 0);
            REQUIRE(sd_bus_message_append(eg, "v", "s", "") >= 0);
            REQUIRE(sd_bus_message_append(eg, "u", uint32_t{0}) >= 0);
            REQUIRE(sd_bus_message_close_container(eg) >= 0);
        }
        REQUIRE(sd_bus_message_close_container(eg) >= 0);
        REQUIRE(sd_bus_call_async(
                    client_bus.get(), &slot, eg,
                    [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
                        auto *r = static_cast<EvResult *>(u);
                        if (sd_bus_message_is_method_error(m, nullptr)) {
                            r->is_error = true;
                        } else if (sd_bus_message_enter_container(m, 'a', "i") >= 0) {
                            int32_t bad = 0;
                            while (sd_bus_message_read_basic(m, 'i', &bad) > 0) {
                                r->errs.push_back(bad);
                            }
                            sd_bus_message_exit_container(m);
                        }
                        r->done = true;
                        r->loop->quit();
                        return 0;
                    },
                    &er, 0) >= 0);
        sd_bus_message_unref(eg);
        client_bus.arm();
        REQUIRE(run_until(loop, [&] {
            return er.done;
        }));
        sd_bus_slot_unref(slot);
    };

    call_event_group({1, 2, 3, 5, 6, 8, 9, 99});
    CHECK_FALSE(er.is_error);
    CHECK(toggle_n == 1);
    CHECK(prev_n == 0);
    CHECK(next_n == 1);
    CHECK(lyrics_n == 1);
    CHECK(mini_n == 1);
    CHECK(show_n == 1);
    CHECK(quit_n == 1);
    CHECK(er.errs == std::vector<int32_t>{99});

    // EventGroup with exclusively unknown IDs returns a D-Bus error.
    call_event_group({99, 100});
    CHECK(er.is_error);
}

TEST_CASE("notifier escapes markup, unpremultiplies cover, forwards ActivationToken, cancels pending, and resets on daemon restart") {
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

    // 1. Markup escaping on body, unpremultiplication on semi-transparent RGBA, and queued replacement.
    std::vector<uint8_t> premul{64, 128, 0, 128}; // 1x1 premultiplied RGBA -> straight (128, 255, 0, 128)
    notifier.notify("Song <A> & 1", "A & B <Live>", {.width = 1, .height = 1, .rgba = premul});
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
                    sd_bus_message_open_container(sig, 'r', "sa{sv}");
                    sd_bus_message_append(sig, "s", id.c_str());
                    sd_bus_message_open_container(sig, 'a', "{sv}");
                    sd_bus_message_append(sig, "{sv}", "trigger_description", "s", trigger);
                    sd_bus_message_close_container(sig);
                    sd_bus_message_close_container(sig);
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
            sd_bus_message *sig = nullptr;
            if (sd_bus_message_new_signal(mp->srv->get(), &sig, rpath.c_str(), "org.freedesktop.portal.Request", "Response") >= 0) {
                sd_bus_message_append(sig, "u", uint32_t{0});
                sd_bus_message_open_container(sig, 'a', "{sv}");
                sd_bus_message_append(sig, "{sv}", "session_handle", "s", sess.c_str());
                sd_bus_message_close_container(sig);
                sd_bus_send(mp->srv->get(), sig, nullptr);
                sd_bus_message_unref(sig);
                mp->srv->arm();
            }
        });
        return 1;
    };

    auto list_shortcuts = [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
        auto *mp = static_cast<MockPortal *>(u);
        sd_bus_message_skip(m, "o");
        const std::string tok = MockPortal::read_handle_token(m);
        const std::string rpath = mp->req_path_from(m, tok);
        sd_bus_reply_method_return(m, "o", rpath.c_str());
        mp->loop->defer([mp, rpath] {
            mp->send_shortcuts_response(rpath, mp->saved_list, "Saved");
        });
        return 1;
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
