#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "sys/bus.hpp"

struct sd_bus_slot;

namespace lyren {

    struct GlobalShortcutInfo {
        std::string id;
        std::string description;
        std::string trigger;
    };

    // org.freedesktop.portal.GlobalShortcuts client over sd-bus (KDE Plasma, Hyprland, GNOME, etc.).
    class GlobalShortcuts {
    public:
        struct Handlers {
            std::move_only_function<void()> toggle;
            std::move_only_function<void()> next;
            std::move_only_function<void()> previous;
            std::move_only_function<void()> toggle_lyrics;
            std::move_only_function<void()> on_change;
        };

        static std::unique_ptr<GlobalShortcuts> create(Bus &bus, Handlers h);
        ~GlobalShortcuts();
        GlobalShortcuts(const GlobalShortcuts &) = delete;
        GlobalShortcuts &operator=(const GlobalShortcuts &) = delete;

        bool available() const {
            return portal_available_;
        }
        bool session_active() const {
            return !session_.empty();
        }
        const std::vector<GlobalShortcutInfo> &shortcuts() const {
            return bound_;
        }
        // Opens the desktop portal's global shortcut configuration UI (v2 ConfigureShortcuts, or v1 BindShortcuts).
        void configure();

    private:
        friend struct PortalShortcutCalls;
        GlobalShortcuts(Bus &bus, Handlers h)
        : bus_(bus),
          h_(std::move(h)) {}

        enum class PendingOp : uint8_t {
            none,
            create_session,
            list_shortcuts,
            bind_shortcuts,
        };

        // The portal permits one BindShortcuts attempt per session, including a dismissed request.
        enum class Binding : uint8_t {
            unrequested,
            attempted,
            granted
        };

        void query_version();
        void start_session();
        void close_session(bool send_close);
        void list_shortcuts();
        void bind_shortcuts();
        void configure_shortcuts();
        bool send_request(PendingOp op, const char *method, std::function_ref<int(sd_bus_message *, const char *)> append);
        std::string request_path(std::string_view token) const;
        bool watch_response(const std::string &req_path);
        void notify_change();

        Bus &bus_;
        Handlers h_;
        std::string session_;
        std::vector<GlobalShortcutInfo> bound_;
        uint32_t portal_version_ = 1;
        uint64_t token_seq_ = 0;
        PendingOp pending_ = PendingOp::none;
        bool portal_available_ = false;
        Binding binding_ = Binding::unrequested;
        bool pending_configure_ = false;

        sd_bus_slot *owner_slot_ = nullptr;
        sd_bus_slot *version_slot_ = nullptr;
        sd_bus_slot *call_slot_ = nullptr;
        sd_bus_slot *response_slot_ = nullptr;
        sd_bus_slot *activated_slot_ = nullptr;
        sd_bus_slot *changed_slot_ = nullptr;
        sd_bus_slot *closed_slot_ = nullptr;
    };

} // namespace lyren
