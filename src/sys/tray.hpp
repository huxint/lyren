#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/i18n.hpp"
#include "sys/bus.hpp"

namespace lyren {

    // StatusNotifierItem tray icon: left-click toggles the window, middle-click toggles playback,
    // scroll adjusts volume, and right-click either triggers ContextMenu(x, y) for Lyren's native
    // layer-shell popup or exposes a com.canonical.dbusmenu tree when expose_menu is true.
    class Tray {
    public:
        struct Handlers {
            std::move_only_function<void()> activate;
            std::move_only_function<void(int x, int y)> context_menu;
            std::move_only_function<void()> toggle;
            std::move_only_function<void()> next;
            std::move_only_function<void()> previous;
            std::move_only_function<void()> toggle_lyrics;
            std::move_only_function<void()> show;
            std::move_only_function<void()> quit;
            std::move_only_function<void(int delta, bool horizontal)> scroll;
        };

        struct MenuState {
            std::string track_label; // "Title · Artist" when loaded, empty otherwise
            bool has_track = false;
            bool playing = false;
            bool can_prev = false;
            bool can_next = false;
            bool lyrics_enabled = false;
            bool operator==(const MenuState &) const = default;
        };

        struct Pixmap {
            int width = 0;
            int height = 0;
            std::vector<uint8_t> argb; // big-endian ARGB32 (A, R, G, B bytes per pixel)
        };

        static std::unique_ptr<Tray> create(Bus &bus, Handlers h, Pixmap icon, bool expose_menu = false);
        ~Tray() = default;
        Tray(const Tray &) = delete;
        Tray &operator=(const Tray &) = delete;

        void set_tooltip(std::string title, std::string subtitle = {});
        void set_menu_state(MenuState state);

    private:
        friend struct TrayCalls;
        Tray(Bus &bus, Handlers h, Pixmap icon, bool expose_menu)
        : bus_(bus),
          h_(std::move(h)),
          icon_(std::move(icon)),
          expose_menu_(expose_menu) {}

        void register_with_watcher();

        Bus &bus_;
        Handlers h_;
        Pixmap icon_;
        bool expose_menu_ = false;
        std::string title_ = "Lyren";
        std::string subtitle_;
        MenuState menu_state_;
        Language menu_lang_ = language();
        uint32_t menu_revision_ = 1;
        SdBusSlot sni_slot_;
        SdBusSlot menu_slot_;
        SdBusSlot watcher_slot_;
        SdBusSlot register_slot_;
    };

} // namespace lyren
