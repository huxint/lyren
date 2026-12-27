#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "app/model/browser.hpp"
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
            float list_top_rel = 0;
            float sticky_top = 0;
        };

        // Clears per-frame active-list tracking before the page draws.
        void begin_frame() {
            active_tracks_.reset();
            active_source_size_ = 0;
        }
        // Header actions, scroll extents and rows all use the same ordering.
        TrackView prepare(ui::Id id, const std::vector<Track> &tracks, uint64_t version);
        // since: when the list appeared, for the staggered entrance. Returns true when the last rows are visible.
        bool list(ui::Ui &ui, ui::Rect r, ui::Id id, TrackView shown, double since, const ScrollHost *host = nullptr);
        // What can be done with the i-th song, or with the picked ones when it is among them.
        void menu(ui::Ui &ui, float x, float y, TrackView tracks, int i, bool in_queue = false);

        // Keyboard navigation on the track list drawn this frame.
        bool has_list() const {
            return active_tracks_ && browser_.route().serial == view_route_serial_ && active_tracks_->source.size() == active_source_size_ && !active_tracks_->empty();
        }
        bool handle_key(ui::Ui &ui, const wl::KeyEvent &key);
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

        struct Order {
            const Track *data = nullptr;
            size_t count = 0;
            uint64_t version = 0;
            SortKey sort{};
            bool descending = false;
            Language language{};
            bool operator==(const Order &) const = default;
        };
        void remove_from_local_playlist(ui::Ui &ui, std::string id, std::span<const Track> targets, bool single);
        void row(ui::Ui &ui, ui::Rect r, ui::Id row_key, TrackView tracks, int i, int display_i, std::optional<Track> &toggled_like, std::move_only_function<void()> &deferred_nav,
                 bool draggable, float album_k);

        ui::Id view_id_ = 0;
        const std::vector<Track> *view_source_ = nullptr;
        uint64_t view_route_serial_ = 0;
        double view_tab_since_ = -10;
        SortKey sort_key_ = SortKey::none;
        bool sort_desc_ = false;
        double sort_since_ = -10;
        bool filter_open_ = false, filter_focus_ = false, filter_had_focus_ = false;
        std::string filter_;

        std::vector<uint32_t> view_order_;
        std::string cached_filter_;
        Order cached_order_;

        uint64_t chosen_all_rev_ = 0, range_rev_ = 0;
        bool chosen_all_ = false;

        int playing_selection_ = -1; // single-selected row that was active on the last frame
        std::optional<TrackView> active_tracks_;
        size_t active_source_size_ = 0;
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
        double drag_last_frame_ = 0;
        double drag_settle_until_ = -10;
    };

} // namespace lyren
