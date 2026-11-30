#pragma once
#include <cstdint>
#include <functional>

#include "core/loop.hpp"

struct sd_bus;
struct sd_bus_message;
struct sd_bus_slot;

namespace lyren {

    // The session D-Bus connection (sd-bus), served from the loop. get() is null when there is no session bus.
    class Bus {
    public:
        explicit Bus(Loop &loop);
        ~Bus();
        Bus(const Bus &) = delete;
        Bus &operator=(const Bus &) = delete;

        sd_bus *get() const {
            return bus_;
        }
        // After sending outside a bus callback: output that did not fit in the socket waits for it to become writable.
        void arm();
        // Tracks org.freedesktop.portal.Settings color-scheme asynchronously (1 = dark, 2 = light; other values = no preference).
        void watch_color_scheme(std::move_only_function<void(bool dark)> on_change);

    private:
        void dispatch();
        void read_color_scheme();
        void receive_color_scheme(sd_bus_message *message);

        Loop &loop_;
        sd_bus *bus_ = nullptr;
        sd_bus_slot *scheme_slot_ = nullptr;
        sd_bus_slot *portal_owner_slot_ = nullptr;
        sd_bus_slot *scheme_read_slot_ = nullptr;
        std::move_only_function<void(bool dark)> on_scheme_;
        int fd_ = -1;
        uint32_t events_ = 0;
        uint64_t timeout_ = UINT64_MAX;
        Loop::TimerId timer_ = 0;
    };

} // namespace lyren
