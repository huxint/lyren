#include "sys/bus.hpp"

#include <poll.h>
#include <sys/epoll.h>
#include <systemd/sd-bus.h>

#include <cstring>

#include "core/log.hpp"

namespace lyren {

    Bus::Bus(Loop &loop)
    : loop_(loop) {
        if (int r = sd_bus_open_user_with_description(&bus_, "Lyren"); r < 0) {
            log::warn("no session bus: {}", std::strerror(-r));
            bus_ = nullptr;
            return;
        }
        arm();
    }

    Bus::~Bus() {
        if (!bus_) {
            return;
        }
        scheme_read_slot_ = sd_bus_slot_unref(scheme_read_slot_);
        portal_owner_slot_ = sd_bus_slot_unref(portal_owner_slot_);
        scheme_slot_ = sd_bus_slot_unref(scheme_slot_);
        if (fd_ >= 0) {
            loop_.unwatch(fd_);
            fd_ = -1;
        }
        loop_.cancel(timer_);
        sd_bus_flush_close_unref(bus_);
    }

    void Bus::receive_color_scheme(sd_bus_message *message) {
        // Settings.Read wraps the value in two variants. SettingChanged sends just one.
        if (sd_bus_message_verify_type(message, 'v', "v") > 0) {
            sd_bus_message_enter_container(message, 'v', "v");
        }
        uint32_t scheme;
        if (sd_bus_message_read(message, "v", "u", &scheme) > 0) {
            on_scheme_(scheme != 2);
        }
    }

    void Bus::read_color_scheme() {
        scheme_read_slot_ = sd_bus_slot_unref(scheme_read_slot_);
        sd_bus_call_method_async(
            bus_, &scheme_read_slot_, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Settings", "Read",
            [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
                auto *self = static_cast<Bus *>(u);
                self->scheme_read_slot_ = sd_bus_slot_unref(self->scheme_read_slot_);
                self->receive_color_scheme(m);
                return 0;
            },
            this, "ss", "org.freedesktop.appearance", "color-scheme");
        arm();
    }

    void Bus::watch_color_scheme(std::move_only_function<void(bool dark)> on_change) {
        if (!bus_) {
            return;
        }
        on_scheme_ = std::move(on_change);
        scheme_slot_ = sd_bus_slot_unref(scheme_slot_);
        portal_owner_slot_ = sd_bus_slot_unref(portal_owner_slot_);
        sd_bus_add_match_async(
            bus_, &scheme_slot_,
            "type='signal',sender='org.freedesktop.portal.Desktop',path='/org/freedesktop/portal/desktop',interface='org.freedesktop.portal.Settings',"
            "member='SettingChanged',arg0='org.freedesktop.appearance',arg1='color-scheme'",
            [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
                if (sd_bus_message_skip(m, "ss") > 0) {
                    auto *self = static_cast<Bus *>(u);
                    self->scheme_read_slot_ = sd_bus_slot_unref(self->scheme_read_slot_);
                    self->receive_color_scheme(m);
                }
                return 0;
            },
            nullptr, this);
        sd_bus_add_match_async(
            bus_, &portal_owner_slot_,
            "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/"
            "DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.freedesktop.portal.Desktop'",
            [](sd_bus_message *m, void *u, sd_bus_error *) -> int {
                const char *owner = nullptr;
                if (sd_bus_message_skip(m, "ss") > 0 && sd_bus_message_read(m, "s", &owner) > 0 && *owner) {
                    static_cast<Bus *>(u)->read_color_scheme();
                }
                return 0;
            },
            nullptr, this);
        read_color_scheme();
    }

    void Bus::dispatch() {
        int r;
        while ((r = sd_bus_process(bus_, nullptr)) > 0) {
        }
        if (r < 0) {
            // The bus went away (the session is ending); nothing more will arrive on this connection.
            log::warn("session bus: {}", std::strerror(-r));
            if (fd_ >= 0) {
                loop_.unwatch(fd_);
                fd_ = -1;
            }
            events_ = 0;
            loop_.cancel(timer_);
            timer_ = 0;
            timeout_ = UINT64_MAX;
            return;
        }
        arm();
    }

    void Bus::arm() {
        if (!bus_) {
            return;
        }
        int ev = sd_bus_get_events(bus_);
        int fd = ev < 0 ? -1 : sd_bus_get_fd(bus_);
        if (fd < 0) {
            return;
        }
        uint32_t events = (ev & POLLIN ? static_cast<uint32_t>(EPOLLIN) : 0) | (ev & POLLOUT ? static_cast<uint32_t>(EPOLLOUT) : 0);
        if (fd != fd_ || events != events_) {
            if (fd_ >= 0 && fd_ != fd) {
                loop_.unwatch(fd_);
            }
            fd_ = fd;
            events_ = events;
            loop_.watch(fd_, events, [this](uint32_t) {
                dispatch();
            });
        }
        uint64_t t = UINT64_MAX;
        sd_bus_get_timeout(bus_, &t);
        if (t != timeout_) {
            // An absolute CLOCK_MONOTONIC time in µs, the clock behind steady_clock.
            timeout_ = t;
            loop_.cancel(timer_);
            timer_ = t == UINT64_MAX ? 0 : loop_.at(Clock::time_point(std::chrono::microseconds(t)), [this] {
                timer_ = 0;
                timeout_ = UINT64_MAX;
                dispatch();
            });
        }
    }

} // namespace lyren
