#include "wl/surface.hpp"

#include <algorithm>

#include "wl/display.hpp"

namespace lyren::wl {

    static Surface *self(void *data) {
        return static_cast<Surface *>(data);
    }

    static Surface *from_sink(void *data) {
        return static_cast<Surface *>(static_cast<SurfaceSink *>(data));
    }

    static const wl_surface_listener surface_listener{
        .enter =
            [](void *d, wl_surface *, wl_output *out) {
                from_sink(d)->output_enter(out);
            },
        .leave =
            [](void *d, wl_surface *, wl_output *out) {
                from_sink(d)->output_leave(out);
            },
        .preferred_buffer_scale =
            [](void *d, wl_surface *, int32_t factor) {
                from_sink(d)->preferred_buffer_scale(factor);
            },
        .preferred_buffer_transform = [](void *, wl_surface *, uint32_t) {},
    };
    static const wp_fractional_scale_v1_listener fractional_listener{
        .preferred_scale =
            [](void *d, wp_fractional_scale_v1 *, uint32_t scale) {
                self(d)->preferred_scale(scale);
            },
    };
    static const wl_callback_listener frame_listener{
        .done =
            [](void *d, wl_callback *cb, uint32_t) {
                wl_callback_destroy(cb);
                self(d)->frame_done();
            },
    };

    Surface::Surface(Display &display)
    : display_(display) {
        surface_ = wl_compositor_create_surface(display_.compositor);
        wl_surface_set_user_data(surface_, static_cast<SurfaceSink *>(this));
        viewport_ = wp_viewporter_get_viewport(display_.viewporter, surface_);
        if (display_.fractional_scale) {
            fractional_ = wp_fractional_scale_manager_v1_get_fractional_scale(display_.fractional_scale, surface_);
            wp_fractional_scale_v1_add_listener(fractional_, &fractional_listener, this);
        } else {
            // wl_surface_add_listener overwrites wl_surface user_data; keep it pointing to SurfaceSink for wl::Input.
            wl_surface_add_listener(surface_, &surface_listener, static_cast<SurfaceSink *>(this));
            display_.register_fallback_surface(this);
        }
    }

    Surface::~Surface() {
        display_.unregister_fallback_surface(this);
        if (display_.input) {
            display_.input->detach(this);
        }
        if (frame_callback_) {
            wl_callback_destroy(frame_callback_);
        }
        if (fractional_) {
            wp_fractional_scale_v1_destroy(fractional_);
        }
        wp_viewport_destroy(viewport_);
        wl_surface_destroy(surface_);
    }

    void Surface::preferred_scale(uint32_t scale120) {
        if (scale120 == 0 || scale120 == scale120_) {
            return;
        }
        scale120_ = scale120;
        on_scale_changed();
    }

    void Surface::preferred_buffer_scale(int32_t factor) {
        has_preferred_scale_ = true;
        preferred_scale(static_cast<uint32_t>(std::max(1, factor)) * 120u);
    }

    void Surface::update_output_scale() {
        if (has_preferred_scale_ || entered_outputs_.empty()) {
            return;
        }
        int32_t best = 1;
        for (wl_output *o : entered_outputs_) {
            best = std::max(best, display_.output_scale(o));
        }
        preferred_scale(static_cast<uint32_t>(best) * 120u);
    }

    void Surface::output_enter(wl_output *out) {
        if (out && !std::ranges::contains(entered_outputs_, out) && entered_outputs_.size() < entered_outputs_.capacity()) {
            entered_outputs_.push_back(out);
        }
        update_output_scale();
    }

    void Surface::output_leave(wl_output *out) {
        if (std::erase(entered_outputs_, out) > 0) {
            update_output_scale();
        }
    }

    void Surface::frame_done() {
        frame_callback_ = nullptr;
        on_frame_done();
    }

    void Surface::set_viewport(int w, int h) {
        wp_viewport_set_destination(viewport_, w, h);
    }

    void Surface::set_input_region(int x, int y, int w, int h) {
        wl_region *input = wl_compositor_create_region(display_.compositor);
        if (w > 0 && h > 0) {
            wl_region_add(input, x, y, w, h);
        }
        wl_surface_set_input_region(surface_, input);
        wl_region_destroy(input);
    }

    void Surface::request_frame() {
        if (frame_callback_) {
            wl_callback_destroy(frame_callback_);
        }
        frame_callback_ = wl_surface_frame(surface_);
        wl_callback_add_listener(frame_callback_, &frame_listener, this);
    }

} // namespace lyren::wl
