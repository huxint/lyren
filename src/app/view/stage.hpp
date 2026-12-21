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
        ~Stage();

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
        // How far the stage has turned immersive, 0..1: fullscreen with only the cover, the lyrics and what plays them.
        float immersive() const {
            return fs_k_;
        }
        // Secondary lyric tracks (none / translation / romanization / both).
        LyricAux aux() const {
            return aux_;
        }
        void invalidate_text_layout() {
            layout_dirty_ = true;
        }
        void set_aux(LyricAux aux);
        void cycle_aux();
        // Picks one of the secondary lyric tracks the current lyrics carry, from a menu over anchor.
        void aux_menu(ui::Ui &ui, ui::Rect anchor);
        void save(SavedStateView &to) const;

        // page: the space the stage has for its cover and lyrics, eased in place while the window enters or leaves
        // fullscreen so the layout grows with it instead of jumping. Returns how far its wide layout is in, 0..1: a
        // large cover beside the lyrics, rather than a small one above them.
        float fit(ui::Ui &ui, ui::Rect &page);
        // The stage over the window, k of the way up; strip is the player bar's area (container-transform origin).
        void draw(ui::Ui &ui, ui::Rect window, ui::Rect strip, ui::Rect page, float k, float wide);
        // The cover, title, artist and heart of the current song, which move between the player (np 0) and the stage
        // (np 1). strip: the player's.
        void art(ui::Ui &ui, ui::Rect strip, ui::Rect page, float np, float wide);
        // Pre-caches current/next/previous stage covers (e.g. after an occluded track change).
        void warm_adjacent();
        // Pre-caches one upcoming cover and its blurred backdrop at the active stage resolution.
        void warm_cover(std::string_view url);
        // The player's cover in buffer pixels, the size the accent is taken from.
        float cover_px() const {
            return cover_px_;
        }

    private:
        struct Block {
            uint32_t main_end, roma_end, end; // successive ends in wrapped_
            float y = 0, h = 0;
        };
        // Adjacent lines share one spring until a ripple or a pause separates them.
        struct ScrollRun {
            size_t first;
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
        void warm_covers(uint32_t warm_px, bool include_cur);
        void update_chrome(ui::Ui &ui, ui::Rect strip, float up);
        void show_audio_info(ui::Ui &ui);
        void show_lyric_card(ui::Ui &ui);
        void export_lyric_card(std::shared_ptr<LyricCard> card, bool copy, uint32_t serial);

        struct BackdropKey {
            uint32_t w = 0, h = 0;
            ui::Color base, cloud1, cloud2, deep;
            gfx::TextureId cur_tex = 0, prev_tex = 0;
            double cur_ready = 0, prev_ready = 0;
            float cur_a = 0, prev_a = 0, cur_gain = 0, prev_gain = 0;
            float fs_k = 0, sway = 0, depth = 0;
            double drift = 0;
            std::array<float, 4> bloom{};
            bool operator==(const BackdropKey &) const = default;
        };

        std::shared_ptr<int> life_ = std::make_shared<int>(0);
        gfx::TextureId backdrop_tex_ = 0;
        bool backdrop_has_tex_ = false, backdrop_valid_ = false;
        uint32_t backdrop_w_ = 0, backdrop_h_ = 0;
        BackdropKey backdrop_key_{};
        bool open_ = false, wide_ = true, fullscreen_ = false, was_fullscreen_ = false;
        FullscreenOrigin fullscreen_origin_ = FullscreenOrigin::none;
        float fs_k_ = 0.f, chrome_ = 1.f;
        bool morph_fs_ = false;           // the fullscreen state the page morph last started from
        ui::Rect last_page_, morph_from_; // the page as the window last laid it out, and where the morph started
        double drift_ = 0, drift_at_ = 0; // the immersive backdrop's slow drift: seconds played, and when last advanced
        double last_activity_ = -10.0;
        float last_px_ = -1.f, last_py_ = -1.f;
        bool selecting_ = false, need_scroll_freeze_ = false, exporting_ = false;
        std::inplace_vector<size_t, 10> selected_;
        uint64_t selection_revision_ = 0;
        LyricAux aux_ = LyricAux::translation;
        float cover_px_ = 64;
        std::string warmed_cur_, warmed_next_, warmed_prev_;
        uint32_t warmed_px_ = 0;
        uint64_t warmed_evict_ = 0;
        std::string audio_label_;
        std::vector<Block> layout_;
        std::vector<ScrollRun> scrolls_;
        std::vector<std::string_view> wrapped_; // all display lines, borrowing from the current lyrics
        float layout_w_ = 0, layout_size_ = 0;
        float layout_roma_k_ = -1.f, layout_trans_k_ = -1.f;
        bool layout_dirty_ = false;
        uint64_t layout_serial_ = 0; // the lyrics the layout was made from
        ScrollTarget last_target_{};
        std::optional<ScrollTarget> settled_; // all springs rest at these offsets until the focus, layout or manual scroll changes
        std::vector<ui::Painter::Lift> lyric_lifts_;
        float manual_ = 0;
        int focus_ = 0; // what the view centres on: 2i is line i, 2i - 1 the pause before it
        bool ripple_ = false;
        double switched_ = -10, manual_until_ = 0, last_frame_ = 0;
        std::jthread export_thread_; // declared last so destruction joins before other members tear down
    };

} // namespace lyren
