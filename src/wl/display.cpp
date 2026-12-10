#include "wl/display.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <string_view>

#include "core/log.hpp"
#include "core/loop.hpp"
#include "wl/clipboard.hpp"
#include "wl/input.hpp"

namespace lyren::wl {

    template <class T>
    static void bind(wl_registry *reg, uint32_t name, const wl_interface *iface, uint32_t have, uint32_t want, T *&out) {
        out = static_cast<T *>(wl_registry_bind(reg, name, iface, std::min(have, want)));
    }

    static const wl_output_listener output_listener{
        .geometry =
            [](void *data, wl_output *out, int32_t x, int32_t y, int32_t, int32_t, int32_t, const char *make, const char *model, int32_t transform) {
                static_cast<Display *>(data)->output_geometry(out, x, y, make, model, transform);
            },
        .mode =
            [](void *data, wl_output *out, uint32_t flags, int32_t w, int32_t h, int32_t) {
                static_cast<Display *>(data)->output_mode(out, flags, w, h);
            },
        .done =
            [](void *data, wl_output *out) {
                static_cast<Display *>(data)->output_done(out);
            },
        .scale =
            [](void *data, wl_output *out, int32_t factor) {
                static_cast<Display *>(data)->output_scale(out, factor);
            },
        .name =
            [](void *data, wl_output *out, const char *name) {
                static_cast<Display *>(data)->output_name(out, name);
            },
        .description =
            [](void *data, wl_output *out, const char *desc) {
                static_cast<Display *>(data)->output_description(out, desc);
            },
    };

    static const zxdg_output_v1_listener xdg_output_listener{
        .logical_position =
            [](void *data, zxdg_output_v1 *xo, int32_t x, int32_t y) {
                static_cast<Display *>(data)->xdg_output_position(xo, x, y);
            },
        .logical_size =
            [](void *data, zxdg_output_v1 *xo, int32_t w, int32_t h) {
                static_cast<Display *>(data)->xdg_output_size(xo, w, h);
            },
        .done =
            [](void *data, zxdg_output_v1 *) {
                static_cast<Display *>(data)->output_done(nullptr);
            },
        .name =
            [](void *data, zxdg_output_v1 *xo, const char *name) {
                static_cast<Display *>(data)->xdg_output_name(xo, name);
            },
        .description =
            [](void *data, zxdg_output_v1 *xo, const char *desc) {
                static_cast<Display *>(data)->xdg_output_description(xo, desc);
            },
    };

    static void sync_fallback_size(OutputInfo &info) {
        if (info.has_xdg_size || info.mode_w <= 0 || info.mode_h <= 0) {
            return;
        }
        const bool rot = info.transform == WL_OUTPUT_TRANSFORM_90 || info.transform == WL_OUTPUT_TRANSFORM_270 || info.transform == WL_OUTPUT_TRANSFORM_FLIPPED_90 ||
                         info.transform == WL_OUTPUT_TRANSFORM_FLIPPED_270;
        const int pw = rot ? info.mode_h : info.mode_w;
        const int ph = rot ? info.mode_w : info.mode_h;
        info.w = std::max(1, (pw + info.scale - 1) / info.scale);
        info.h = std::max(1, (ph + info.scale - 1) / info.scale);
    }

    static void on_global(void *data, wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
        auto *d = static_cast<Display *>(data);
        auto is = [&](const wl_interface &i) {
            return std::string_view(iface) == i.name;
        };
        if (is(wl_compositor_interface) && !d->compositor) {
            bind(reg, name, &wl_compositor_interface, ver, 6, d->compositor);
        } else if (is(xdg_wm_base_interface) && !d->wm_base) {
            bind(reg, name, &xdg_wm_base_interface, ver, 6, d->wm_base);
        } else if (is(wl_seat_interface) && !d->seat) {
            bind(reg, name, &wl_seat_interface, ver, 9, d->seat);
        } else if (is(wp_viewporter_interface) && !d->viewporter) {
            bind(reg, name, &wp_viewporter_interface, ver, 1, d->viewporter);
        } else if (is(wp_fractional_scale_manager_v1_interface) && !d->fractional_scale) {
            bind(reg, name, &wp_fractional_scale_manager_v1_interface, ver, 1, d->fractional_scale);
        } else if (is(wp_cursor_shape_manager_v1_interface) && !d->cursor_shape) {
            bind(reg, name, &wp_cursor_shape_manager_v1_interface, ver, 1, d->cursor_shape);
        } else if (is(zxdg_decoration_manager_v1_interface) && !d->decoration) {
            bind(reg, name, &zxdg_decoration_manager_v1_interface, ver, 1, d->decoration);
        } else if (is(zxdg_output_manager_v1_interface) && !d->output_manager) {
            d->bind_output_manager(name, ver);
        } else if (is(zwp_text_input_manager_v3_interface) && !d->text_input) {
            bind(reg, name, &zwp_text_input_manager_v3_interface, ver, 1, d->text_input);
        } else if (is(xdg_activation_v1_interface) && !d->activation) {
            bind(reg, name, &xdg_activation_v1_interface, ver, 1, d->activation);
        } else if (is(xdg_toplevel_tag_manager_v1_interface) && !d->toplevel_tag) {
            bind(reg, name, &xdg_toplevel_tag_manager_v1_interface, ver, 1, d->toplevel_tag);
        } else if (is(zwlr_layer_shell_v1_interface) && !d->layer_shell) {
            bind(reg, name, &zwlr_layer_shell_v1_interface, ver, 4, d->layer_shell);
        } else if (is(wl_data_device_manager_interface) && !d->data_device_manager) {
            bind(reg, name, &wl_data_device_manager_interface, ver, 3, d->data_device_manager);
        } else if (is(wl_output_interface)) {
            d->add_output(name, ver);
        }
    }
    static void on_global_remove(void *data, wl_registry *, uint32_t name) {
        static_cast<Display *>(data)->remove_output(name);
    }
    static const wl_registry_listener registry_listener{on_global, on_global_remove};

    static void on_ping(void *, xdg_wm_base *wm, uint32_t serial) {
        xdg_wm_base_pong(wm, serial);
    }
    static const xdg_wm_base_listener wm_listener{on_ping};

    Display::Display(Loop &l)
    : loop(l) {
        display = wl_display_connect(nullptr);
        if (!display) {
            log::error("cannot connect to a Wayland compositor");
            std::exit(1);
        }
        registry = wl_display_get_registry(display);
        wl_registry_add_listener(registry, &registry_listener, this);
        wl_display_roundtrip(display);
        if (!compositor || !wm_base || !seat || !viewporter || !fractional_scale) {
            log::error("compositor lacks required globals (wl_compositor 6, xdg_wm_base, wl_seat, wp_viewporter, wp_fractional_scale)");
            std::exit(1);
        }
        xdg_wm_base_add_listener(wm_base, &wm_listener, this);
        input = std::make_unique<Input>(*this);
        clipboard = std::make_unique<Clipboard>(*this);
        wl_display_roundtrip(display);

        loop.set_poll_hook({
            .fd = wl_display_get_fd(display),
            .before =
                [this] {
                    while (wl_display_prepare_read(display) != 0) {
                        wl_display_dispatch_pending(display);
                    }
                    const bool want_write = wl_display_flush(display) < 0 && errno == EAGAIN;
                    loop.set_poll_hook_write(want_write);
                },
            .after =
                [this](bool readable) {
                    if (readable) {
                        wl_display_read_events(display);
                    } else {
                        wl_display_cancel_read(display);
                    }
                    if (wl_display_dispatch_pending(display) < 0) {
                        log::error("Wayland connection lost");
                        std::exit(1);
                    }
                },
        });
    }

    void Display::attach_xdg_output(OutputInfo &info) {
        if (!output_manager || !info.output || info.xdg_output) {
            return;
        }
        info.xdg_output = zxdg_output_manager_v1_get_xdg_output(output_manager, info.output);
        if (info.xdg_output) {
            zxdg_output_v1_add_listener(info.xdg_output, &xdg_output_listener, this);
        }
    }

    void Display::bind_output_manager(uint32_t global_name, uint32_t ver) {
        bind(registry, global_name, &zxdg_output_manager_v1_interface, ver, 3, output_manager);
        for (auto &info : outputs_) {
            attach_xdg_output(info);
        }
    }

    void Display::add_output(uint32_t global_name, uint32_t ver) {
        const uint32_t bound_ver = std::min(ver, 4u);
        auto *out = static_cast<wl_output *>(wl_registry_bind(registry, global_name, &wl_output_interface, bound_ver));
        if (!out) {
            return;
        }
        wl_output_add_listener(out, &output_listener, this);
        outputs_.push_back({.global_name = global_name, .version = bound_ver, .output = out});
        attach_xdg_output(outputs_.back());
    }

    void Display::remove_output(uint32_t global_name) {
        auto it = std::ranges::find(outputs_, global_name, &OutputInfo::global_name);
        if (it == outputs_.end()) {
            return;
        }
        if (it->xdg_output) {
            zxdg_output_v1_destroy(it->xdg_output);
        }
        if (it->output) {
            if (it->version >= 3) {
                wl_output_release(it->output);
            } else {
                wl_output_destroy(it->output);
            }
        }
        outputs_.erase(it);
        if (on_outputs_changed) {
            on_outputs_changed();
        }
    }

    OutputInfo *Display::find_output_mut(wl_output *out) {
        auto it = std::ranges::find(outputs_, out, &OutputInfo::output);
        return it == outputs_.end() ? nullptr : &*it;
    }

    OutputInfo *Display::find_output_by_xdg(zxdg_output_v1 *xo) {
        auto it = std::ranges::find(outputs_, xo, &OutputInfo::xdg_output);
        return it == outputs_.end() ? nullptr : &*it;
    }

    void Display::output_geometry(wl_output *out, int x, int y, const char *make, const char *model, int transform) {
        auto *info = find_output_mut(out);
        if (!info) {
            return;
        }
        if (!info->has_xdg_pos) {
            info->x = x;
            info->y = y;
        }
        info->transform = transform;
        sync_fallback_size(*info);
        if (!info->description.empty()) {
            return;
        }
        if (make && *make) {
            info->description = make;
        }
        if (model && *model) {
            if (!info->description.empty()) {
                info->description += ' ';
            }
            info->description += model;
        }
        if (info->name.empty() && !info->description.empty()) {
            info->name = info->description;
        }
    }

    void Display::output_mode(wl_output *out, uint32_t flags, int w, int h) {
        if ((flags & WL_OUTPUT_MODE_CURRENT) == 0) {
            return;
        }
        if (auto *info = find_output_mut(out)) {
            info->mode_w = w;
            info->mode_h = h;
            sync_fallback_size(*info);
        }
    }

    void Display::output_scale(wl_output *out, int scale) {
        if (auto *info = find_output_mut(out)) {
            info->scale = std::max(1, scale);
            sync_fallback_size(*info);
        }
    }

    void Display::xdg_output_position(zxdg_output_v1 *xo, int x, int y) {
        if (auto *info = find_output_by_xdg(xo)) {
            info->x = x;
            info->y = y;
            info->has_xdg_pos = true;
        }
    }

    void Display::xdg_output_size(zxdg_output_v1 *xo, int w, int h) {
        if (auto *info = find_output_by_xdg(xo)) {
            info->w = w;
            info->h = h;
            info->has_xdg_size = true;
        }
    }

    void Display::xdg_output_name(zxdg_output_v1 *xo, const char *name) {
        if (name && *name) {
            if (auto *info = find_output_by_xdg(xo); info && info->name.empty()) {
                info->name = name;
            }
        }
    }

    void Display::xdg_output_description(zxdg_output_v1 *xo, const char *desc) {
        if (desc && *desc) {
            if (auto *info = find_output_by_xdg(xo); info && info->description.empty()) {
                info->description = desc;
            }
        }
    }

    void Display::output_name(wl_output *out, const char *name) {
        if (name && *name) {
            if (auto *info = find_output_mut(out)) {
                info->name = name;
            }
        }
    }

    void Display::output_description(wl_output *out, const char *desc) {
        if (desc && *desc) {
            if (auto *info = find_output_mut(out)) {
                info->description = desc;
            }
        }
    }

    void Display::output_done(wl_output *) {
        if (on_outputs_changed) {
            on_outputs_changed();
        }
    }

    wl_output *Display::find_output(std::string_view name) const {
        if (name.empty()) {
            return nullptr;
        }
        for (const auto &info : outputs_) {
            if (info.name == name) {
                return info.output;
            }
        }
        return nullptr;
    }

    const OutputInfo *Display::find_output_info(wl_output *out) const {
        if (!out) {
            return nullptr;
        }
        for (const auto &info : outputs_) {
            if (info.output == out) {
                return &info;
            }
        }
        return nullptr;
    }

    const OutputInfo *Display::output_at(int gx, int gy) const {
        for (const auto &info : outputs_) {
            if (info.w > 0 && info.h > 0 && gx >= info.x && gx < info.x + info.w && gy >= info.y && gy < info.y + info.h) {
                return &info;
            }
        }
        return nullptr;
    }

    Display::~Display() {
        loop.set_poll_hook({});
        clipboard.reset();
        input.reset();
        // Disconnect releases the server objects. Drop the client-side global proxies first.
        for (auto &info : outputs_) {
            if (info.xdg_output) {
                zxdg_output_v1_destroy(info.xdg_output);
            }
            if (info.output) {
                if (info.version >= 3) {
                    wl_output_release(info.output);
                } else {
                    wl_output_destroy(info.output);
                }
            }
        }
        outputs_.clear();
        auto release = [](auto *proxy) {
            if (proxy) {
                wl_proxy_destroy(reinterpret_cast<wl_proxy *>(proxy));
            }
        };
        release(layer_shell);
        release(toplevel_tag);
        release(activation);
        release(text_input);
        release(output_manager);
        release(decoration);
        release(cursor_shape);
        release(fractional_scale);
        release(viewporter);
        release(data_device_manager);
        release(seat);
        release(wm_base);
        release(compositor);
        release(registry);
        wl_display_flush(display);
        wl_display_disconnect(display);
    }

} // namespace lyren::wl
