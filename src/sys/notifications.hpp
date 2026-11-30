#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "gfx/image.hpp"
#include "sys/bus.hpp"

struct sd_bus_slot;

namespace lyren {

    // Silent desktop notifications via org.freedesktop.Notifications, replacing the previous track popup in place.
    class Notifier {
    public:
        explicit Notifier(Bus &bus, std::move_only_function<void(std::string_view)> on_activate = {});
        ~Notifier();
        Notifier(const Notifier &) = delete;
        Notifier &operator=(const Notifier &) = delete;

        void notify(std::string title, std::string body, gfx::Image cover = {});
        // Drops any queued notification waiting behind an in-flight Notify reply.
        void cancel_pending();

    private:
        friend struct NotifierCalls;
        struct Pending {
            std::string title;
            std::string body;
            gfx::Image cover;
        };

        void send_now(Pending notification);

        Bus &bus_;
        std::move_only_function<void(std::string_view)> on_activate_;
        uint32_t replaces_id_ = 0;
        uint32_t pending_token_id_ = 0;
        std::string pending_token_;
        std::optional<Pending> pending_;
        sd_bus_slot *owner_slot_ = nullptr;
        sd_bus_slot *call_slot_ = nullptr;
        sd_bus_slot *closed_slot_ = nullptr;
        sd_bus_slot *action_slot_ = nullptr;
        sd_bus_slot *token_slot_ = nullptr;
    };

} // namespace lyren
