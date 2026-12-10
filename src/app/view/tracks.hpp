#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "app/view/part.hpp"

namespace lyren {

    // Songs in rows: playing, liking, picking several to act on together, filtering, sorting, and putting a playlist in order.
    class Tracks : public Part {
    public:
        explicit Tracks(Shell &shell)
        : Part(shell) {}

        struct ScrollHost {
            ui::Id scroll_id = 0;
            ui::Rect viewport{};
            float offset = 0;
            float max_offset = 0;
            float list_top_rel = 0;
            float sticky_top = 0;
        };

        // Clears per-frame active-list tracking before the page draws.
        void begin_frame() {
            active_tracks_ = nullptr;
        }
        size_t prepare_count(ui::Id id, const std::vector<Track> &tracks);
        // since: when the list appeared, for the staggered entrance. Returns true when the last rows are visible.
        bool list(ui::Ui &ui, ui::Rect r, ui::Id id, const std::vector<Track> &tracks, double since, const ScrollHost *host = nullptr);
        // What can be done with the i-th song, or with the picked ones when it is among them.
        void menu(ui::Ui &ui, float x, float y, const std::vector<Track> &tracks, int i, bool in_queue = false);

        // Keyboard navigation on the track list drawn this frame.
        bool has_list() const {
            return active_tracks_ != nullptr && !active_tracks_->empty();
        }
        bool has_selected() const;
        void move_selection(ui::Ui &ui, int delta);
        bool play_selected();
        void select_all();
        bool filtering() const {
            return filter_open_ || !filter_.empty();
        }
        void clear_filter() {
            filter_.clear();
            filter_open_ = filter_focus_ = filter_had_focus_ = false;
            env_.redraw();
        }

    private:
        enum class SortKey : uint8_t {
            none,
            title,
            album,
            duration
        };

        void sync_view(ui::Id id, const std::vector<Track> &tracks);
        bool is_picked_list(const std::vector<Track> &tracks) const;
        const std::vector<Track> &displayed_tracks(const std::vector<Track> &tracks);
        void remove_from_local_playlist(ui::Ui &ui, std::string id, std::span<const Track> targets, bool single);
        void row(ui::Ui &ui, ui::Rect r, ui::Id row_key, const std::vector<Track> &tracks, int i, int display_i, std::optional<Track> &toggled_like, bool draggable, float album_k);

        ui::Id view_id_ = 0;
        const std::vector<Track> *view_source_ = nullptr;
        uint64_t view_route_serial_ = 0;
        double view_tab_since_ = -10;
        SortKey sort_key_ = SortKey::none;
        bool sort_desc_ = false;
        double sort_since_ = -10;
        bool filter_open_ = false, filter_focus_ = false, filter_had_focus_ = false;
        std::string filter_;
        std::string prev_filter_;

        std::vector<Track> view_tracks_;
        std::string cached_filter_;
        SortKey cached_sort_ = SortKey::none;
        bool cached_desc_ = false;
        uint64_t cached_fingerprint_ = 0;
        size_t cached_count_ = 0;
        const Track *cached_data_ = nullptr;

        uint64_t chosen_all_rev_ = 0;
        size_t chosen_all_count_ = 0;
        const Track *chosen_all_data_ = nullptr;
        size_t chosen_all_size_ = 0;
        bool chosen_all_ = false;

        int playing_selection_ = -1; // single-selected row that was active on the last frame
        const std::vector<Track> *active_tracks_ = nullptr;
        ui::Id active_scroll_id_ = 0;
        float active_view_h_ = 0;
        float active_rows_top_rel_ = 0;
        float active_sticky_top_ = 0;

        // Drag-and-drop row reordering state for editable playlists (online ordering mode and local mixed playlists).
        int drag_from_ = -1;
        int drag_to_ = -1;
        bool dragging_ = false;
        float drag_start_y_ = 0;
        float drag_grab_y_ = 0;
        float drag_pointer_y_ = 0;
        double drag_last_frame_ = 0;
        double drag_settle_until_ = -10;
    };

} // namespace lyren
