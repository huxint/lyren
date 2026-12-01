#include "wl/window.hpp"

#include <algorithm>
#include <cstdlib>
#include <span>

#include "core/log.hpp"
#include "wl/display.hpp"

namespace lyren::wl {

    static Window *self(void *data) {
        return static_cast<Window *>(data);
    }

    static const xdg_surface_listener xdg_surface_listener_{
        .configure =
            [](void *d, xdg_surface *, uint32_t serial) {
                self(d)->surface_configure(serial);
            },
    };
    static const xdg_toplevel_listener toplevel_listener{
        .configure =
            [](void *d, xdg_toplevel *, int32_t w, int32_t h, wl_array *states) {
                self(d)->toplevel_configure(w, h, states);
            },
        .close =
            [](void *d, xdg_toplevel *) {
                self(d)->close_requested();
            },
        .configure_bounds =
            [](void *d, xdg_toplevel *, int32_t w, int32_t h) {
                self(d)->configure_bounds(w, h);
            },
        .wm_capabilities = [](void *, xdg_toplevel *, wl_array *) {},
    };
    static const zxdg_toplevel_decoration_v1_listener decoration_listener{
        .configure =
            [](void *d, zxdg_toplevel_decoration_v1 *, uint32_t mode) {
                self(d)->decoration_configure(mode);
            },
    };

    Window::Window(Display &display, Callbacks cb, int width, int height, int normal_w, int normal_h, bool mini)
    : Surface(display),
      cb_(std::move(cb)),
      width_(width),
      height_(height),
      normal_w_(normal_w > 0 ? normal_w : width),
      normal_h_(normal_h > 0 ? normal_h : height),
      mini_w_(mini ? width : 360),
      mini_h_(mini ? height : 136),
      mini_(mini) {
        xdg_surface_ = xdg_wm_base_get_xdg_surface(display_.wm_base, surface_);
        xdg_surface_add_listener(xdg_surface_, &xdg_surface_listener_, this);
        toplevel_ = xdg_surface_get_toplevel(xdg_surface_);
        xdg_toplevel_add_listener(toplevel_, &toplevel_listener, this);
        xdg_toplevel_set_app_id(toplevel_, "lyren");
        if (mini_) {
            xdg_toplevel_set_min_size(toplevel_, mini_w_, mini_h_);
            xdg_toplevel_set_max_size(toplevel_, mini_w_, mini_h_);
        } else {
            xdg_toplevel_set_min_size(toplevel_, 720, 480);
        }
        if (display_.decoration) {
            decoration_ = zxdg_decoration_manager_v1_get_toplevel_decoration(display_.decoration, toplevel_);
            zxdg_toplevel_decoration_v1_add_listener(decoration_, &decoration_listener, this);
            zxdg_toplevel_decoration_v1_set_mode(decoration_, ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
        }
        wl_surface_commit(surface_);

        // Launchers hand over focus through this variable.
        if (const char *token = std::getenv("XDG_ACTIVATION_TOKEN"); token && display_.activation) {
            xdg_activation_v1_activate(display_.activation, token, surface_);
            unsetenv("XDG_ACTIVATION_TOKEN");
        }
        while (!needs_ack_) {
            if (wl_display_dispatch(display_.display) < 0) {
                log::error("Wayland connection lost");
                std::exit(1);
            }
        }
    }

    Window::~Window() {
        if (activation_token_) {
            xdg_activation_token_v1_destroy(activation_token_);
        }
        if (decoration_) {
            zxdg_toplevel_decoration_v1_destroy(decoration_);
        }
        xdg_toplevel_destroy(toplevel_);
        xdg_surface_destroy(xdg_surface_);
    }

    void Window::set_title(const std::string &title) {
        xdg_toplevel_set_title(toplevel_, title.c_str());
    }

    void Window::set_shadow(int margin, int resize_border) {
        shadow_ = margin, resize_border_ = resize_border;
        update_margin();
    }

    void Window::activate(const std::string &token, wl_surface *source) {
        if (!display_.activation) {
            return;
        }
        if (activation_token_) {
            xdg_activation_token_v1_destroy(activation_token_);
            activation_token_ = nullptr;
        }
        if (!token.empty()) {
            return xdg_activation_v1_activate(display_.activation, token.c_str(), surface_);
        }
        static const xdg_activation_token_v1_listener listener{
            .done =
                [](void *d, xdg_activation_token_v1 *t, const char *token) {
                    Window *w = self(d);
                    if (w->activation_token_ == t) {
                        w->activation_token_ = nullptr;
                    }
                    xdg_activation_v1_activate(w->display_.activation, token, w->surface_);
                    xdg_activation_token_v1_destroy(t);
                },
        };
        activation_token_ = xdg_activation_v1_get_activation_token(display_.activation);
        xdg_activation_token_v1_add_listener(activation_token_, &listener, this);
        xdg_activation_token_v1_set_serial(activation_token_, display_.input->serial(), display_.seat);
        xdg_activation_token_v1_set_surface(activation_token_, source ? source : surface_);
        xdg_activation_token_v1_commit(activation_token_);
    }

    void Window::move() {
        xdg_toplevel_move(toplevel_, display_.seat, display_.input->serial());
    }
    void Window::resize(uint32_t edges) {
        xdg_toplevel_resize(toplevel_, display_.seat, display_.input->serial(), edges);
    }
    void Window::show_menu(int x, int y) {
        xdg_toplevel_show_window_menu(toplevel_, display_.seat, display_.input->serial(), x - margin_, y - margin_);
    }
    void Window::minimize() {
        xdg_toplevel_set_minimized(toplevel_);
    }
    void Window::toggle_maximize() {
        if (maximized_) {
            xdg_toplevel_unset_maximized(toplevel_);
        } else {
            xdg_toplevel_set_maximized(toplevel_);
        }
    }
    void Window::set_fullscreen(bool on) {
        if (on) {
            xdg_toplevel_set_fullscreen(toplevel_, nullptr);
        } else {
            xdg_toplevel_unset_fullscreen(toplevel_);
        }
    }

    void Window::set_mini(bool on, int mini_w, int mini_h) {
        if (mini_ == on) {
            return;
        }
        mini_ = on;
        if (on) {
            leaving_mini_ = false;
            if (fullscreen_) {
                xdg_toplevel_unset_fullscreen(toplevel_);
            }
            if (maximized_) {
                xdg_toplevel_unset_maximized(toplevel_);
            }
            mini_w_ = mini_w > 0 ? mini_w : 360;
            mini_h_ = mini_h > 0 ? mini_h : 136;
            xdg_toplevel_set_min_size(toplevel_, mini_w_, mini_h_);
            xdg_toplevel_set_max_size(toplevel_, mini_w_, mini_h_);
            // While maximized or fullscreen, defer shrinking until the compositor acknowledges unmaximize/unfullscreen;
            // otherwise apply the compact floating size right away.
            if (!fullscreen_ && !maximized_ && !tiled_) {
                width_ = mini_w_;
                height_ = mini_h_;
            }
        } else {
            leaving_mini_ = true;
            xdg_toplevel_set_min_size(toplevel_, 720, 480);
            xdg_toplevel_set_max_size(toplevel_, 0, 0);
            width_ = std::max(normal_w_, 720);
            height_ = std::max(normal_h_, 480);
        }
        geometry_dirty_ = true;
    }

    void Window::toplevel_configure(int w, int h, wl_array *states) {
        pending_w_ = w, pending_h_ = h;
        pending_max_ = pending_full_ = pending_act_ = pending_tiled_ = false;
        for (uint32_t state : std::span{static_cast<const uint32_t *>(states->data), states->size / sizeof(uint32_t)}) {
            switch (state) {
                case XDG_TOPLEVEL_STATE_MAXIMIZED:
                    pending_max_ = true;
                    break;
                case XDG_TOPLEVEL_STATE_FULLSCREEN:
                    pending_full_ = true;
                    break;
                case XDG_TOPLEVEL_STATE_ACTIVATED:
                    pending_act_ = true;
                    break;
                case XDG_TOPLEVEL_STATE_TILED_LEFT:
                case XDG_TOPLEVEL_STATE_TILED_RIGHT:
                case XDG_TOPLEVEL_STATE_TILED_TOP:
                case XDG_TOPLEVEL_STATE_TILED_BOTTOM:
                    pending_tiled_ = true;
                    break;
            }
        }
    }

    // The work area; only the initial size has to fit inside it.
    void Window::configure_bounds(int w, int h) {
        if (!configured_ && !mini_ && w > 0 && h > 0) {
            width_ = normal_w_ = std::min(width_, w), height_ = normal_h_ = std::min(height_, h);
        }
    }

    void Window::decoration_configure(uint32_t mode) {
        csd_ = mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
    }

    void Window::surface_configure(uint32_t serial) {
        const bool normal = !pending_max_ && !pending_full_ && !pending_tiled_;
        if (mini_) {
            // In floating mini mode, enforce the compact size even if the compositor sends the pre-maximize/fullscreen
            // geometry while unmaximizing; tiled/constrained states still honor the compositor's size.
            if (normal) {
                width_ = mini_w_;
                height_ = mini_h_;
            } else {
                width_ = pending_w_ > 0 ? pending_w_ : mini_w_;
                height_ = pending_h_ > 0 ? pending_h_ : mini_h_;
            }
        } else {
            const bool stale_mini = leaving_mini_ && normal && pending_w_ > 0 && (pending_w_ < 720 || pending_h_ < 480);
            if (!stale_mini) {
                leaving_mini_ = false;
                width_ = pending_w_ > 0 ? pending_w_ : normal ? normal_w_ : width_;
                height_ = pending_h_ > 0 ? pending_h_ : normal ? normal_h_ : height_;
                if (normal) {
                    normal_w_ = width_, normal_h_ = height_;
                }
            }
        }
        maximized_ = pending_max_, fullscreen_ = pending_full_, activated_ = pending_act_, tiled_ = pending_tiled_;
        ack_serial_ = serial;
        needs_ack_ = configured_ = true;
        update_margin();
        geometry_dirty_ = true;
        if (cb_.configure) {
            cb_.configure(fullscreen_);
        }
    }

    void Window::on_scale_changed() {
        geometry_dirty_ = true;
        if (cb_.configure) {
            cb_.configure(std::nullopt);
        }
    }

    void Window::update_margin() {
        int m = csd_ && !maximized_ && !fullscreen_ && !tiled_ ? shadow_ : 0;
        if (m != margin_) {
            margin_ = m, geometry_dirty_ = true;
        }
    }

    void Window::on_frame_done() {
        if (cb_.frame) {
            cb_.frame();
        }
    }

    void Window::prepare_present() {
        if (needs_ack_) {
            xdg_surface_ack_configure(xdg_surface_, ack_serial_);
            needs_ack_ = false;
        }
        if (geometry_dirty_) {
            geometry_dirty_ = false;
            xdg_surface_set_window_geometry(xdg_surface_, margin_, margin_, width_, height_);
            set_viewport(surface_width(), surface_height());
            int b = margin_ ? resize_border_ : 0;
            set_input_region(margin_ - b, margin_ - b, width_ + 2 * b, height_ + 2 * b);
        }
        request_frame();
    }

} // namespace lyren::wl
