#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "sys/bus.hpp"

struct sd_bus_slot;

namespace lyren {

    // StatusNotifierItem tray icon: left-click toggles the window, middle-click toggles playback,
    // scroll adjusts volume, and right-click triggers ContextMenu(x, y) for Lyren's native popup.
    class Tray {
    public:
        struct Handlers {
            std::move_only_function<void()> activate;
            std::move_only_function<void(int x, int y)> context_menu;
            std::move_only_function<void()> toggle;
            std::move_only_function<void(int delta, bool horizontal)> scroll;
        };

        struct Pixmap {
            int width = 0;
            int height = 0;
            std::vector<uint8_t> argb; // big-endian ARGB32 (A, R, G, B bytes per pixel)
        };

        static std::unique_ptr<Tray> create(Bus &bus, Handlers h, Pixmap icon);
        ~Tray();
        Tray(const Tray &) = delete;
        Tray &operator=(const Tray &) = delete;

        void set_tooltip(std::string title, std::string subtitle = {});

    private:
        friend struct TrayCalls;
        Tray(Bus &bus, Handlers h, Pixmap icon)
        : bus_(bus),
          h_(std::move(h)),
          icon_(std::move(icon)) {}

        void register_with_watcher();

        Bus &bus_;
        Handlers h_;
        Pixmap icon_;
        std::string title_ = "Lyren";
        std::string subtitle_;
        sd_bus_slot *sni_slot_ = nullptr;
        sd_bus_slot *watcher_slot_ = nullptr;
        sd_bus_slot *register_slot_ = nullptr;
    };

} // namespace lyren
