#pragma once
#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "app/view/draw.hpp"
#include "app/view/part.hpp"
#include "sys/config.hpp"
#include "text/fonts.hpp"

namespace lyren {

    class SettingsPage : public Part {
    public:
        explicit SettingsPage(Shell &shell)
        : Part(shell),
          cache_gate_(std::make_shared<LoopGate>(env_.loop)) {}
        ~SettingsPage() {
            cache_gate_->detach();
        }

        void draw(ui::Ui &ui, ui::Rect r);
        void release_cache();

    private:
        struct FontSlot;

        struct Rows;

        void appearance_tab(ui::Ui &ui, Rows &rows, bool &moving);
        void playback_tab(ui::Ui &ui, Rows &rows);
        void eq_card(ui::Ui &ui, Rows &rows);
        void commit_eq_preset(const audio::EqPreset &preset);
        void cancel_eq_popover(bool immediate = false);
        void draw_eq_popover(ui::Ui &ui, ui::Rect box, bool below, float vis);
        int wheel_steps(ui::Ui &ui, ui::Id id, ui::Rect r, float touchpad_px = 36.f);
        void lyrics_tab(ui::Ui &ui, Rows &rows);
        void lyrics_controls(ui::Ui &ui, Rows &rows, ui::Theme &preview);
        void services_tab(ui::Ui &ui, Rows &rows);
        void general_tab(ui::Ui &ui, Rows &rows);
        void open_font_picker(ui::Ui &ui, const FontSlot &slot);
        void theme_mock(ui::Ui &ui, ui::Rect r, const ui::ColorScheme &scheme, ui::Color accent, bool neutral);

        int tab_ = 0, tab_dir_ = 1;
        double tab_since_ = -10;
        bool rail_ = true;
        SharedSlot title_slot_;
        float lyrics_h_ = 0; // of the floating lyrics in the preview
        std::array<float, 5> heights_{};
        ui::Id drag_slider_ = 0, wheel_id_ = 0;
        float drag_value_ = 0.f, wheel_acc_ = 0.f;
        double wheel_time_ = -10.0;
        std::optional<audio::EqSettings> eq_draft_;
        int eq_drag_band_ = -1, eq_last_band_ = -1, eq_preview_preset_ = -1;
        float eq_last_db_ = 0.f;
        bool eq_sweeping_ = false, eq_reset_ = false, eq_popover_open_ = false, eq_wave_init_ = false, eq_wave_rev_ = false;
        double eq_popover_since_ = -10.0, eq_popover_closed_ = -1.0, eq_wave_at_ = -10.0;
        std::array<float, audio::eq_band_count> eq_wave_from_{}, eq_wave_target_{};
        ui::Rect eq_popover_rect_{};
        std::shared_ptr<const std::vector<text::FontInfo>> system_fonts_;
        std::shared_ptr<const std::vector<text::FontInfo>> scanned_fonts_;
        std::atomic<bool> font_scan_ready_{false};
        bool font_scan_started_ = false;
        std::jthread font_scan_thread_;

        double cache_checked_ = -100, outputs_checked_ = -100;
        std::vector<std::pair<std::string, std::string>> cached_outputs_;
        uint64_t audio_cache_bytes_ = 0, pinned_cache_bytes_ = 0;
        bool cache_query_pending_ = false;
        std::shared_ptr<LoopGate> cache_gate_;
    };

} // namespace lyren
