#pragma once
#include <array>
#include <cstdint>
#include <functional>

#include "wl/surface.hpp"

namespace lyren::wl {

    enum class Layer : uint8_t {
        bottom,
        top,
        overlay,
    };

    enum class LayerKeyboard : uint8_t {
        none,
        on_demand, // regular click-to-focus when compositor supports layer-shell v4+
        exclusive, // grabs keyboard focus (e.g. Esc to dismiss popups)
    };

    struct LayerOptions {
        Layer layer = Layer::top;
        const char *name = "lyren-layer";
        wl_output *output = nullptr;
        bool cover_panels = false; // exclusive_zone = -1 (extends over panels and docks)
        LayerKeyboard keyboard = LayerKeyboard::none;
    };

    // A wlr-layer-shell surface covering an output (for desktop lyrics or overlay popups).
    // Only its input region receives the pointer; elsewhere clicks fall through.
    class LayerSurface : public Surface {
    public:
        using Options = LayerOptions;

        struct Callbacks {
            std::move_only_function<void()> configure; // size or scale changed
            std::move_only_function<void()> closed;    // the compositor took it away; destroy it
            std::move_only_function<void()> frame;
            std::move_only_function<void(const PointerEvent &)> pointer;
            std::move_only_function<void(const KeyEvent &)> key;
            std::move_only_function<void(bool)> focus;
        };

        LayerSurface(Display &display, Callbacks cb, Options options = {});
        ~LayerSurface() override;

        void set_callbacks(Callbacks cb) {
            cb_ = std::move(cb);
        }

        int width() const {
            return width_;
        }
        int height() const {
            return height_;
        }
        uint32_t buffer_width() const {
            return buffer_px(width_);
        }
        uint32_t buffer_height() const {
            return buffer_px(height_);
        }
        // A configure or input region change that only a commit applies.
        bool needs_commit() const {
            return needs_ack_ || dirty_;
        }

        // Logical px, surface-local; an empty rectangle lets every click through.
        void set_input(int x, int y, int w, int h);

        // Must run right before the frame is presented (the present commits the surface).
        void prepare_present();

        void on_pointer(const PointerEvent &e) override {
            if (cb_.pointer) {
                cb_.pointer(e);
            }
        }
        void on_key(const KeyEvent &e) override {
            if (cb_.key) {
                cb_.key(e);
            }
        }
        void on_keyboard_focus(bool focused) override {
            if (cb_.focus) {
                cb_.focus(focused);
            }
        }

        // Listener plumbing.
        void configure(uint32_t serial, int w, int h);
        void closed() {
            if (cb_.closed) {
                cb_.closed();
            }
        }

    private:
        void on_scale_changed() override;
        void on_frame_done() override;

        Callbacks cb_;
        zwlr_layer_surface_v1 *layer_ = nullptr;
        int width_ = 0, height_ = 0;
        std::array<int, 4> input_{};
        uint32_t ack_serial_ = 0;
        bool needs_ack_ = false, dirty_ = true;
    };

} // namespace lyren::wl
