#pragma once
#include <array>
#include <atomic>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "app/view/draw.hpp"
#include "app/view/part.hpp"
#include "audio/meter.hpp"
#include "core/string_map.hpp"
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
        void lyrics_tab(ui::Ui &ui, Rows &rows);
        void lyrics_controls(ui::Ui &ui, Rows &rows, ui::Theme &preview);
        void services_tab(ui::Ui &ui, Rows &rows);
        void general_tab(ui::Ui &ui, Rows &rows);
        void open_font_picker(ui::Ui &ui, const FontSlot &slot);
        void theme_mock(ui::Ui &ui, ui::Rect r, const ui::ColorScheme &scheme, ui::Color accent, bool neutral);
        void wallpaper(ui::Ui &ui, ui::Rect r, float radius);
        void quality_header(ui::Ui &ui, ui::Rect r, int quality);

        int tab_ = 0, tab_dir_ = 1;
        double tab_since_ = -10;
        bool rail_ = true;
        SharedSlot title_slot_;
        float lyrics_extra_h_ = 0; // extra space for large lyrics with translations
        std::array<float, 5> heights_{};
        StringMap<float> sliders_; // values being dragged, written on release
        std::optional<audio::EqSettings> eq_draft_;
        int eq_drag_band_ = -1;
        int eq_reset_band_ = -1;
        std::optional<std::vector<text::FontInfo>> system_fonts_;
        std::optional<std::vector<text::FontInfo>> scanned_fonts_;
        std::atomic<bool> font_scan_ready_{false};
        bool font_scan_started_ = false;
        std::jthread font_scan_thread_;

        audio::Follower meter_{};
        double meter_time_ = 0, cache_checked_ = -100, outputs_checked_ = -100;
        std::vector<std::pair<std::string, std::string>> cached_outputs_;
        uint64_t audio_cache_bytes_ = 0, pinned_cache_bytes_ = 0;
        bool cache_query_pending_ = false;
        std::shared_ptr<LoopGate> cache_gate_;
    };

} // namespace lyren
