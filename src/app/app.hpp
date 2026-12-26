#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/images.hpp"
#include "app/state.hpp"
#include "app/store.hpp"
#include "app/view/shell.hpp"
#include "app/view/tray_menu.hpp"
#include "audio/player.hpp"
#include "ncm/netease.hpp"
#include "qq/qq.hpp"
#include "qishui/qishui.hpp"
#include "kugou/kugou.hpp"
#include "bodian/bodian.hpp"
#include "local/local.hpp"
#include "subsonic/subsonic.hpp"
#include "net/http.hpp"
#include "core/loop.hpp"
#include "sys/bus.hpp"
#include "sys/gnome_extension.hpp"
#include "sys/lyrics_bus.hpp"
#include "sys/portal_shortcuts.hpp"
#include "sys/tray.hpp"
#include "gfx/renderer.hpp"
#include "sys/config.hpp"
#include "text/atlas.hpp"
#include "text/fonts.hpp"
#include "text/shaper.hpp"
#include "ui/frames.hpp"
#include "ui/painter.hpp"
#include "ui/theme.hpp"
#include "ui/ui.hpp"
#include "wl/display.hpp"
#include "wl/layer.hpp"
#include "wl/window.hpp"

namespace lyren {

    class App {
    public:
        // select_driver() must already have run for config.gpu. script: lines for run_script(), may be empty; a scripted
        // run never makes a sound and never takes focus.
        App(Loop &loop, Bus &bus, ConfigFile config, std::vector<std::string> script, std::vector<std::string> initial_uris = {});
        ~App();

        bool purge_requested() const {
            return purge_on_exit_;
        }

    private:
        struct TextStack {
            text::Fonts fonts;
            text::Shaper shaper;
            text::Atlas atlas;
            ui::Painter painter;

            TextStack(gfx::Renderer &renderer, const text::FontSpec &spec)
            : fonts(spec),
              shaper(fonts),
              atlas(renderer, fonts),
              painter(atlas, shaper, fonts) {}
        };

        struct Surface {
            gfx::Target *target = nullptr;
            ui::Ui ui;
            ui::FrameInput input;
            uint64_t hash = 0;
            ui::Frames frames;

            Surface(Loop &loop, std::move_only_function<bool()> pending, std::move_only_function<void()> draw)
            : frames(loop, std::move(pending), std::move(draw)) {}
        };

        double elapsed(Clock::time_point t) const {
            return std::chrono::duration<double>(t - start_).count();
        }
        double now() const {
            return elapsed(Clock::now());
        }
        void open_external(std::string_view target);
        void create_window();
        void destroy_window();
        void handle_close();
        void hide_window();
        void show_window(std::string_view token, wl_surface *source = nullptr);
        void toggle_window();
        void update_tray();
        ui::Theme resolve_theme(double now, bool &accent_moving);
        void request_redraw();
        template <class Prepare>
        void present(Surface &surf, uint32_t bw, uint32_t bh, bool force, Prepare &&prepare);
        template <class Pass>
        bool run_passes(Surface &surf, Pass &&pass);
        void render();
        void build(double now);
        // stage: how far the now-playing stage is up; the title bar keeps only the window buttons on it.
        void titlebar(ui::Rect bar, float stage);
        bool window_button(ui::Id id, ui::Rect r, std::string_view icon, float size, bool close, float active);
        void caption_press(const ui::PointerAction &a);
        void after_frame(Clock::time_point frame_start);
        // Desktop lyrics: a remembered playback control, on a surface with its own frames, so they
        // keep going while the window is minimized (or delegated to an external D-Bus presenter on GNOME).
        void sync_desktop_lyrics(bool quiet = false);
        void close_desktop_lyrics();
        void sync_lyrics_bus();
        void sync_lyrics_clock_timer();
        LyricsClock current_lyrics_clock();
        void render_lyrics();
        void on_lyrics_pointer(const wl::PointerEvent &e);
        // Custom tray right-click popup on compositors supporting wlr-layer-shell.
        void toggle_tray_menu(int x, int y);
        void close_tray_menu();
        void render_tray_menu();
        void on_tray_pointer(const wl::PointerEvent &e);
        void on_tray_key(const wl::KeyEvent &e);
        void on_pointer(const wl::PointerEvent &e);
        void on_key(const wl::KeyEvent &e);
        void on_text_input(const wl::TextInputEvent &e);
        void note_input();
        void reload_config(bool themes_changed);
        bool reload_custom_schemes();
        // Applies config_ after it replaced previous.
        void config_updated(Config previous);
        void apply_config();
        void load_text();
        void preview_fonts(std::optional<text::FontSpec> fonts);
        Providers init_providers();
        Result<std::string> upsert_subsonic_server(Config::SubsonicServer server);
        void remove_subsonic_server(std::string_view id);
        void sync_subsonic_servers(bool init_new, bool erase_removed_creds);
        void toast(std::string message);
        // Replays synthetic input (development aid for visual checks); see main.cpp for the commands.
        void run_script(size_t line);

        Loop &loop_;
        Bus &bus_;
        ConfigFile config_;
        Clock::time_point start_ = Clock::now(), last_input_ = start_;
        ui::Theme theme_, theme_from_, frame_theme_, stage_theme_, lyrics_theme_, tray_theme_;
        double theme_time_ = -10;
        bool theme_ready_ = false;
        wl::Display display_;
        gfx::Context gpu_;
        gfx::Renderer renderer_;
        std::optional<TextStack> text_;
        text::FontSpec loaded_fonts_;
        std::optional<text::FontSpec> font_preview_;
        bool closing_ = false;
        bool purge_on_exit_ = false;
        std::unique_ptr<wl::Window> window_;
        std::unique_ptr<wl::LayerSurface> lyrics_;
        std::unique_ptr<wl::LayerSurface> tray_menu_;
        ConfigWatcher watcher_;
        Store store_;
        SavedState saved_ = load_state();
        int saved_w_ = saved_.width, saved_h_ = saved_.height;
        net::Http http_;
        audio::Player player_;
        ncm::Netease ncm_;
        qq::Qq qq_;
        qishui::Qishui qishui_;
        kugou::Kugou kugou_;
        bodian::Bodian bodian_;
        local::LocalProvider local_;
        std::vector<std::unique_ptr<subsonic::Subsonic>> subsonic_providers_;
        std::vector<std::unique_ptr<subsonic::Subsonic>> retired_subsonic_;
        Images images_;
        Shell shell_;
        TrayMenu tray_view_;
        std::unique_ptr<Tray> tray_;
        std::unique_ptr<LyricsBus> lyrics_bus_;
        std::unique_ptr<GnomeExtension> gnome_ext_;
        bool seen_presenter_ = false;
        Loop::TimerId lyrics_clock_timer_ = 0;
        Loop::TimerId tray_anchor_timer_ = 0;
        uint64_t tray_gen_ = 0;
        bool tray_anchored_ = false;
        bool tray_focused_ = false;
        std::unique_ptr<GlobalShortcuts> global_shortcuts_;
        wl_output *lyrics_output_ = nullptr;
        std::string lyrics_output_name_;

        uint32_t resize_edges_ = 0; // pointer is in the resize band outside the geometry
        uint32_t last_press_time_ = 0, last_press_button_ = 0;
        float last_press_x_ = 0, last_press_y_ = 0;
        Loop::TimerId idle_timer_ = 0;
        Loop::TimerId hide_trim_timer_ = 0;
        std::vector<std::string> script_;
        Surface main_;
        Surface overlay_;
        Surface tray_surface_;
    };

} // namespace lyren
