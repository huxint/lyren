#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

#include "core/loop.hpp"

struct sd_bus;
struct sd_bus_message;
struct sd_bus_slot;

namespace lyren {

    namespace detail {
        void unref_slot(sd_bus_slot *s) noexcept;
    }

    struct SdBusSlotDeleter {
        void operator()(sd_bus_slot *s) const noexcept {
            detail::unref_slot(s);
        }
    };

    using SdBusSlot = std::unique_ptr<sd_bus_slot, SdBusSlotDeleter>;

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
        // Watches org.freedesktop.DBus NameOwnerChanged for `name` (arg0) until the returned slot is destroyed.
        SdBusSlot watch_owner(std::string_view name, std::move_only_function<void(std::string_view old_owner, std::string_view new_owner)> on_change);
        // Tracks org.freedesktop.portal.Settings color-scheme asynchronously (1 = dark, 2 = light; other values = no preference).
        void watch_color_scheme(std::move_only_function<void(bool dark)> on_change);

    private:
        void dispatch();
        void read_color_scheme();
        void receive_color_scheme(sd_bus_message *message);

        Loop &loop_;
        sd_bus *bus_ = nullptr;
        SdBusSlot scheme_slot_;
        SdBusSlot portal_owner_slot_;
        SdBusSlot scheme_read_slot_;
        std::move_only_function<void(bool dark)> on_scheme_;
        int fd_ = -1;
        uint32_t events_ = 0;
        uint64_t timeout_ = UINT64_MAX;
        Loop::TimerId timer_ = 0;
    };

} // namespace lyren
