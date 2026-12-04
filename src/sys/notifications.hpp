#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "sys/bus.hpp"

namespace lyren {

    struct NotificationIcon {
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint8_t> rgba; // straight RGBA8
    };

    // Silent desktop notifications via org.freedesktop.Notifications, replacing the previous track popup in place.
    class Notifier {
    public:
        using Icon = NotificationIcon;

        explicit Notifier(Bus &bus, std::move_only_function<void(std::string_view)> on_activate = {});
        ~Notifier() = default;
        Notifier(const Notifier &) = delete;
        Notifier &operator=(const Notifier &) = delete;

        void notify(std::string title, std::string body, Icon cover = {});
        // Drops any queued notification waiting behind an in-flight Notify reply.
        void cancel_pending();

    private:
        friend struct NotifierCalls;
        struct Pending {
            std::string title;
            std::string body;
            Icon cover;
        };

        void send_now(Pending notification);

        Bus &bus_;
        std::move_only_function<void(std::string_view)> on_activate_;
        uint32_t replaces_id_ = 0;
        uint32_t pending_token_id_ = 0;
        std::string pending_token_;
        std::optional<Pending> pending_;
        SdBusSlot owner_slot_;
        SdBusSlot call_slot_;
        SdBusSlot closed_slot_;
        SdBusSlot action_slot_;
        SdBusSlot token_slot_;
    };

} // namespace lyren
