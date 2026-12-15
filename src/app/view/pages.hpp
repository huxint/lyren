#pragma once
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "app/store.hpp"
#include "app/view/draw.hpp"
#include "app/view/part.hpp"

namespace lyren {

    // The pages of the platform on show: what it recommends, its charts, playlists and releases, the radio, the
    // account's collection, search results, and the songs of a playlist, an album or an artist.
    class Pages : public Part {
    public:
        explicit Pages(Shell &shell)
        : Part(shell),
          cache_gate_(std::make_shared<LoopGate>(env_.loop)) {}
        ~Pages() {
            cache_gate_->detach();
        }

        // The page the browser is on.
        void draw(ui::Ui &ui, ui::Rect r);
        void release_cache(Page active);
        // The hue a page washes its top with, 0..1: its cover's; negative for the accent.
        float hue(ui::Ui &ui);
        float wash_scale(ui::Ui &ui) const;

        // A page's tabs: picking one starts the slide of its content, which tab_enter applies to content and returns
        // the fade of.
        bool page_tabs(ui::Ui &ui, ui::Id id, ui::Rect r, std::span<const std::string_view> labels, int &selected, std::span<const bool> enabled = {});
        float tab_enter(ui::Ui &ui, ui::Rect &content) const;

    private:
        static constexpr float sticky_bar_h = 52.f;
        struct CoverMorph {
            bool active = false;
            float k = 1.f;
            float text_in = 1.f;
            float act_in = 1.f;
            ui::Rect rect{};
            float radius = 0.f;
        };
        CoverMorph resolve_cover_morph(ui::Ui &ui, Page page, ui::Rect cov, float dest_radius) const;
        void draw_detail_sticky_bar(ui::Ui &ui, ui::Rect r, ui::Rect frame, ui::Rect scroll_clip, float pinned, std::string_view art_url, bool round_art,
                                    std::string_view placeholder, std::string_view title, const std::vector<Track> &tracks);
        void capture_grid_card(ui::Ui &ui, ui::Rect grid_r, ui::Id id, std::span<const Card> cards, int index, bool round);
        void open_captured_card(const Card &card);
        void open_grid_card(ui::Ui &ui, ui::Rect grid_r, ui::Id id, std::span<const Card> cards, int index, bool round);
        void recommend_page(ui::Ui &ui, ui::Rect r);
        void toplist_page(ui::Ui &ui, ui::Rect r);
        void square_page(ui::Ui &ui, ui::Rect r);
        void fm_page(ui::Ui &ui, ui::Rect r);
        void releases_page(ui::Ui &ui, ui::Rect r);
        void collection_page(ui::Ui &ui, ui::Rect r);
        void dislikes_page(ui::Ui &ui, ui::Rect r);
        void stats_page(ui::Ui &ui, ui::Rect r);
        void local_page(ui::Ui &ui, ui::Rect r);
        void artist_page(ui::Ui &ui, ui::Rect r);
        void search_page(ui::Ui &ui, ui::Rect r);
        void list_page(ui::Ui &ui, ui::Rect r, const std::vector<Track> &tracks, bool loading, std::string_view error, double since);
        // card_grid in its own scrolling view; near_end tells when the last rows are close.
        int grid_view(ui::Ui &ui, ui::Rect r, ui::Id id, const std::vector<Card> &cards, bool round, double since, bool more, bool &near_end);
        bool is_hero_active(Page page) const;
        bool is_hero_loading(Page page) const;
        void play_hero(Page page);
        void resolve_hero_play();
        std::string_view daily_artists_preview(const Browser::TrackList *daily);
        void draw_bento_sleeve(ui::Ui &ui, std::pair<float, float> center, float size, float angle, std::string_view url, ui::Color top_c, ui::Color bot_c, bool ring);
        void draw_bento_daily(ui::Ui &ui, ui::Rect r, std::string_view day, std::string_view month, std::string_view title, const Browser::TrackList *daily,
                              std::span<const std::string_view> covers, bool stacked);
        void draw_bento_fm(ui::Ui &ui, ui::Rect r, std::string_view title, bool stacked);
        void draw_bento_radar(ui::Ui &ui, ui::Rect r, std::string_view title, bool stacked);
        void draw_bento_releases(ui::Ui &ui, ui::Rect r, std::string_view title, std::span<const std::string_view> covers, bool stacked);
        void draw_dock_pill(ui::Ui &ui, ui::Id id, ui::Rect r, Page page, std::string_view day, std::string_view icon, std::string_view title, std::string_view action,
                            bool show_action, bool icon_only);
        // "Play all" and "Shuffle" from x; returns where the next button goes.
        float play_buttons(ui::Ui &ui, float x, float y, const std::vector<Track> &tracks, float height = ui::control::large, float compact = 0.f);
        float collection_button(ui::Ui &ui, float x, float y, float height, float compact);
        void categories_modal(ui::Ui &ui, ui::Rect r);
        static float special_hue(Page page);
        ui::Id search_scroll_id(ui::Ui &ui, int tab) const;

        std::weak_ptr<const PlaylistInfo> caption_playlist_;
        Language caption_language_{};
        int caption_count_ = -1;
        std::string playlist_songs_, playlist_plays_, playlist_saves_, playlist_preview_;
        std::weak_ptr<const Browser::TrackList> caption_album_;
        std::string album_preview_, subtitle_;

        // Cached listening stats and pinned cache size to avoid per-frame work.
        int stats_range_ = 0;
        int stats_cached_range_ = -1;
        uint64_t stats_serial_ = 0;
        uint64_t stats_visit_ = 0;
        int stats_inspect_kind_ = 0, stats_inspect_idx_ = 0;
        bool stats_two_col_ = true, stats_stacked_hdr_ = false, stats_compact_recent_ = false;
        SharedSlot stats_seg_slot_, stats_recent_slot_;
        Store::ListeningStats stats_cache_;
        std::vector<Track> stats_tracks_;
        uint64_t pinned_cache_bytes_ = 0;
        double pinned_cache_checked_ = -100;
        size_t pinned_cache_count_ = 0;
        bool pinned_was_caching_ = false;
        bool pinned_cache_pending_ = false;
        std::shared_ptr<LoopGate> cache_gate_;
        int local_tab_ = 0;
        std::string local_pl_id_;
        uint64_t local_pl_serial_ = 0;
        std::vector<Track> local_pl_tracks_;
        uint64_t list_visit_ = 0, artist_visit_ = 0;
        bool list_compact_ = false, list_stacked_ = false, list_recent_wrap_ = false;
        bool list_was_loading_ = false;
        std::string list_art_prev_;
        bool artist_compact_ = false, artist_stacked_ = false;
        ui::Rect last_card_cov_{};
        bool last_card_round_ = false;
        std::vector<std::string_view> intro_wrapped_, hero_wrap_;
        std::vector<size_t> intro_ends_;
        struct HeroPending {
            SourceKey source{};
            Page page = Page::daily;
            uint64_t queue_version = 0;
            uint64_t account_gen = 0;
        };
        uint64_t hero_play_gen_ = 0;
        std::optional<HeroPending> hero_loading_;
        uint64_t bento_visit_ = 0;
        int bento_mode_ = -1, bento_from_mode_ = -1;
        int bento_count_ = 0;
        double bento_since_ = -10.0;
        std::array<ui::Rect, 4> bento_from_{}, bento_cur_{};
        float bento_h_from_ = 0.f, bento_h_cur_ = 0.f;
        float radar_angle_ = 0.14f, radar_speed_ = 0.f;
        double radar_at_ = -1.0;
        const Browser::TrackList *daily_preview_ptr_ = nullptr;
        size_t daily_preview_n_ = 0;
        std::string daily_preview_first_, daily_preview_;
        Track fm_cur_, fm_prev_;
        double fm_since_ = -10;
        bool fm_wide_ = false;
    };

} // namespace lyren
