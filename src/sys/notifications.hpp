#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "sys/bus.hpp"

struct sd_bus_slot;

namespace lyren {

    struct NotificationImage {
        int width = 0;
        int height = 0;
        std::span<const uint8_t> rgba; // premultiplied RGBA8888 (width * height * 4); unpremultiplied on send
    };

    // Silent desktop notifications via org.freedesktop.Notifications, replacing the previous track popup in place.
    class Notifier {
    public:
        using Image = NotificationImage;

        explicit Notifier(Bus &bus, std::move_only_function<void(std::string_view)> on_activate = {});
        ~Notifier();
        Notifier(const Notifier &) = delete;
        Notifier &operator=(const Notifier &) = delete;

        void notify(std::string_view title, std::string_view body, Image cover = {});
        // Drops any queued notification waiting behind an in-flight Notify reply.
        void cancel_pending();
        void close();

    private:
        friend struct NotifierCalls;
        struct Pending {
            std::string title;
            std::string body;
            int width = 0;
            int height = 0;
            std::vector<uint8_t> rgba;
        };

        void send_now(std::string_view title, std::string_view body, Image cover);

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
