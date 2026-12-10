#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "wl/protocols.hpp"

namespace lyren {
    class Loop;
}

namespace lyren::wl {

    class Input;
    class Clipboard;

    struct OutputInfo {
        uint32_t global_name = 0;
        uint32_t version = 1;
        wl_output *output = nullptr;
        std::string name;
        std::string description;
    };

    // Connection, globals and the seat. Integrates the display fd into the loop.
    class Display {
    public:
        explicit Display(Loop &loop);
        ~Display();
        Display(const Display &) = delete;
        Display &operator=(const Display &) = delete;

        const std::vector<OutputInfo> &outputs() const {
            return outputs_;
        }
        wl_output *find_output(std::string_view name) const;

        std::move_only_function<void()> on_outputs_changed;

        Loop &loop;
        wl_display *display = nullptr;
        wl_registry *registry = nullptr;
        wl_compositor *compositor = nullptr;
        xdg_wm_base *wm_base = nullptr;
        wl_seat *seat = nullptr;
        wp_viewporter *viewporter = nullptr;
        wp_fractional_scale_manager_v1 *fractional_scale = nullptr;
        wp_cursor_shape_manager_v1 *cursor_shape = nullptr;
        zxdg_decoration_manager_v1 *decoration = nullptr;
        zwp_text_input_manager_v3 *text_input = nullptr;
        xdg_activation_v1 *activation = nullptr;
        xdg_toplevel_tag_manager_v1 *toplevel_tag = nullptr;
        zwlr_layer_shell_v1 *layer_shell = nullptr;
        wl_data_device_manager *data_device_manager = nullptr;

        std::unique_ptr<Input> input;
        std::unique_ptr<Clipboard> clipboard;

        // Registry plumbing.
        void add_output(uint32_t global_name, uint32_t ver);
        void remove_output(uint32_t global_name);
        void output_geometry(wl_output *out, const char *make, const char *model);
        void output_name(wl_output *out, const char *name);
        void output_description(wl_output *out, const char *desc);
        void output_done(wl_output *out);

    private:
        OutputInfo *find_output_mut(wl_output *out);
        std::vector<OutputInfo> outputs_;
    };

} // namespace lyren::wl
