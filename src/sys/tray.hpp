#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/i18n.hpp"
#include "sys/bus.hpp"

struct sd_bus_slot;

namespace lyren {

    // StatusNotifierItem tray icon with com.canonical.dbusmenu context menu:
    // left-click toggles the window, middle-click toggles playback, scroll adjusts volume, right-click opens the menu.
    class Tray {
    public:
        struct Handlers {
            std::move_only_function<void()> activate;
            std::move_only_function<void()> toggle;
            std::move_only_function<void()> previous;
            std::move_only_function<void()> next;
            std::move_only_function<void()> toggle_lyrics;
            std::move_only_function<void()> toggle_mini;
            std::move_only_function<void()> show_window;
            std::move_only_function<void()> quit;
            std::move_only_function<void(int delta, bool horizontal)> scroll;
        };

        struct State {
            std::string title = "Lyren";
            std::string subtitle;
            bool has_track = false;
            bool playing = false;
            bool can_prev = false;
            bool can_next = false;
            bool lyrics_visible = false;
            bool mini_mode = false;
            Language language = Language::zh;

            bool menu_equal(const State &o) const {
                return has_track == o.has_track && playing == o.playing && can_prev == o.can_prev && can_next == o.can_next && lyrics_visible == o.lyrics_visible &&
                       mini_mode == o.mini_mode && language == o.language;
            }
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

        void update(State state);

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
        State state_;
        uint32_t revision_ = 1;
        sd_bus_slot *sni_slot_ = nullptr;
        sd_bus_slot *menu_slot_ = nullptr;
        sd_bus_slot *watcher_slot_ = nullptr;
        sd_bus_slot *register_slot_ = nullptr;
    };

} // namespace lyren
