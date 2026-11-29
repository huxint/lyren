#pragma once
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "wl/protocols.hpp"

namespace lyren::wl {

    class Display;

    // The regular clipboard (Ctrl+C / Ctrl+V) and Wayland drag-and-drop (text/uri-list).
    class Clipboard {
    public:
        explicit Clipboard(Display &display);
        ~Clipboard();
        Clipboard(const Clipboard &) = delete;
        Clipboard &operator=(const Clipboard &) = delete;

        // Called when files or URIs are dropped onto a window surface.
        std::move_only_function<void(std::vector<std::string>)> on_drop;

        void set_text(std::string text, uint32_t serial);
        void set_data(std::string data, std::string mime, uint32_t serial);
        // Reads the selection without blocking; fn receives "" when it holds no text.
        void get_text(std::move_only_function<void(std::string)> fn);

        // Listener plumbing.
        void offer_mime(wl_data_offer *offer, const char *mime);
        void new_selection(wl_data_offer *offer);
        void drag_enter(wl_data_offer *offer, uint32_t serial);
        void drag_motion();
        void drag_drop();
        void drag_leave();
        void send(int fd);
        void cancelled();

    private:
        bool read_offer(wl_data_offer *offer, const char *mime, std::move_only_function<void(std::string)> fn, wl_data_offer *owned_dnd_offer = nullptr);

        Display &display_;
        wl_data_device *device_ = nullptr;
        wl_data_source *source_ = nullptr;
        std::string text_;
        wl_data_offer *selection_ = nullptr;
        wl_data_offer *drag_ = nullptr;
        uint32_t drag_serial_ = 0;
        std::unordered_map<wl_data_offer *, std::string> mimes_; // best text type each offer advertises
        std::unordered_set<wl_data_offer *> uri_offers_;         // offers advertising text/uri-list
        struct Outgoing {
            std::shared_ptr<const std::string> bytes;
            size_t offset = 0;
        };
        struct Incoming {
            std::string text;
            std::move_only_function<void(std::string)> done;
            wl_data_offer *dnd_offer = nullptr; // finished and destroyed when this DnD read completes or Clipboard destructs
        };
        std::unordered_map<int, Outgoing> sending_;
        std::unordered_map<int, Incoming> reading_;
    };

} // namespace lyren::wl
