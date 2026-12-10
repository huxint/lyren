#pragma once
#include <inplace_vector>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "app/state.hpp"
#include "app/view/part.hpp"

namespace lyren {

    // The now-playing stage: the cover-lit backdrop that comes up over the window, the lyrics, and the cover and title
    // that travel between the player and the stage.
    class Stage : public Part {
    public:
        Stage(Shell &shell, const SavedState &saved);

        bool open() const {
            return open_;
        }
        // Leaving the stage closes the comments it opened.
        void show(bool open);
        void toggle_fullscreen();
        bool exit_fullscreen();
        void on_window_configure(bool fullscreen);
        bool selecting() const {
            return selecting_;
        }
        void start_selection(int initial_index = -1, uint64_t expected_serial = 0);
        void cancel_selection();
        // How far the stage is up, 0..1.
        float raised(ui::Ui &ui);
        // Fullscreen chrome visibility, 0..1 (always 1 outside fullscreen).
        float chrome() const {
            return chrome_;
        }
        // Secondary lyric tracks (none / translation / romanization / both).
        LyricAux aux() const {
            return aux_;
        }
        void invalidate_text_layout() {
            layout_size_ = 0;
        }
        void set_aux(LyricAux aux);
        void cycle_aux();
        void save(SavedStateView &to) const;

        // page: the space the stage has for its cover and lyrics. Returns how far its wide layout is in, 0..1: a large
        // cover beside the lyrics, rather than a small one above them.
        float fit(ui::Ui &ui, ui::Rect page);
        // The stage over the window, k of the way up; strip is the player bar's area (container-transform origin).
        void draw(ui::Ui &ui, ui::Rect window, ui::Rect strip, ui::Rect page, float k, float wide);
        // The cover, title, artist and heart of the current song, which move between the player (np 0) and the stage
        // (np 1). strip: the player's.
        void art(ui::Ui &ui, ui::Rect strip, ui::Rect page, float np, float wide);
        // The player's cover in buffer pixels, the size the accent is taken from.
        float cover_px() const {
            return cover_px_;
        }

    private:
        struct Block {
            size_t main_end, roma_end, end; // successive ends in wrapped_
            float y = 0, h = 0;
            ui::Spring scroll;
            float held = 0; // the scroll target before a ripple reaches this line
        };
        struct ScrollTarget {
            float offset, gap;
            size_t gap_at; // the pause dots open a gap just before this line
            float at(size_t i) const {
                return i < gap_at ? offset : offset - gap;
            }
            bool operator==(const ScrollTarget &) const = default;
        };

        struct LyricCard;
        enum class FullscreenOrigin {
            none,
            page,
            stage
        };

        // centered: 0 lines start at the left, 1 they are centred. wrap_w: settled column width for lyric wrapping.
        void lyrics(ui::Ui &ui, ui::Rect r, float centered, float wrap_w, float stage_k);
        void update_chrome(ui::Ui &ui, ui::Rect strip, float up);
        void show_audio_info(ui::Ui &ui);
        void show_lyric_card(ui::Ui &ui);
        void export_lyric_card(std::shared_ptr<LyricCard> card, bool copy, uint32_t serial);

        std::shared_ptr<int> life_ = std::make_shared<int>(0);
        bool open_ = false, wide_ = true, fullscreen_ = false, was_fullscreen_ = false;
        FullscreenOrigin fullscreen_origin_ = FullscreenOrigin::none;
        float fs_k_ = 0.f, chrome_ = 1.f;
        double last_activity_ = -10.0;
        float last_px_ = -1.f, last_py_ = -1.f;
        ui::Rect aux_rect_{};
        bool selecting_ = false, need_scroll_freeze_ = false, exporting_ = false;
        std::inplace_vector<size_t, 10> selected_;
        uint64_t selection_revision_ = 0;
        LyricAux aux_ = LyricAux::translation;
        float cover_px_ = 64;
        std::string warmed_cur_, warmed_next_, warmed_prev_;
        uint32_t warmed_px_ = 0;
        std::string audio_label_;
        std::vector<Block> layout_;
        std::vector<std::string_view> wrapped_; // all display lines, borrowing from the current lyrics
        float layout_w_ = 0, layout_size_ = 0;
        uint64_t layout_serial_ = 0; // the lyrics the layout was made from
        LyricAux layout_aux_ = LyricAux::translation;
        std::optional<ScrollTarget> settled_; // all springs rest at these offsets until the focus, layout or manual scroll changes
        std::vector<ui::Painter::Lift> lyric_lifts_;
        float manual_ = 0;
        int focus_ = 0; // what the view centres on: 2i is line i, 2i - 1 the pause before it
        bool ripple_ = false;
        double switched_ = -10, manual_until_ = 0, last_frame_ = 0;
        std::jthread export_thread_; // declared last so destruction joins before other members tear down
    };

} // namespace lyren
