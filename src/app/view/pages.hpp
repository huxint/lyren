#pragma once
#include <array>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "app/model/browser.hpp"
#include "app/store.hpp"
#include "app/view/draw.hpp"
#include "app/view/part.hpp"
#include "ui/layout.hpp"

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
        // Plays a playlist or album card directly (reusing Browser's cache when warm) without navigating to it.
        void play_card(const Card &card);
        bool is_card_loading(const Card &card) const;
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
                                    std::string_view placeholder, std::string_view title, TrackView tracks);
        void capture_grid_card(ui::Ui &ui, ui::Rect grid_r, ui::Id id, std::span<const Card> cards, int index, bool round);
        void open_captured_card(const Card &card);
        void open_grid_card(ui::Ui &ui, ui::Rect grid_r, ui::Id id, std::span<const Card> cards, int index, bool round, bool play = false);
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
        void list_page(ui::Ui &ui, ui::Rect r, const std::vector<Track> &tracks, bool loading, std::string_view error, double since, uint64_t version);
        // card_grid in its own scrolling view; near_end tells when the last rows are close.
        int grid_view(ui::Ui &ui, ui::Rect r, ui::Id id, const std::vector<Card> &cards, bool round, double since, bool more, bool &near_end, bool *play_clicked = nullptr);
        bool is_hero_active(Page page) const;
        bool is_hero_loading(Page page) const;
        void play_hero(Page page);
        void resolve_hero_play();
        std::string_view daily_artists_preview(const Browser::TrackList *daily);
        void draw_bento_sleeve(ui::Ui &ui, std::pair<float, float> center, float size, float angle, std::string_view url, ui::Color top_c, ui::Color bot_c, bool ring);
        void draw_bento_daily(ui::Ui &ui, ui::Rect r, std::string_view day, std::string_view month, std::string_view title, const Browser::TrackList *daily,
                              std::span<const std::string_view> covers);
        void draw_bento_fm(ui::Ui &ui, ui::Rect r, std::string_view title);
        void draw_bento_radar(ui::Ui &ui, ui::Rect r, std::string_view title);
        void draw_bento_releases(ui::Ui &ui, ui::Rect r, std::string_view title, std::span<const std::string_view> covers);
        void draw_bento_text(ui::Ui &ui, ui::Rect card, std::string_view title, std::string_view sub, float right);
        // "Play all" and "Shuffle" from x; returns where the next button goes.
        float play_buttons(ui::Ui &ui, float x, float y, TrackView tracks, float height = ui::control::large, float compact = 0.f);
        float collection_button(ui::Ui &ui, float x, float y, float height, float compact);
        void categories_modal(ui::Ui &ui, ui::Rect r);
        static float special_hue(Page page);
        std::string_view resolve_cover(uint32_t px, std::initializer_list<std::string_view> primary, std::span<const Track> tracks);
        ui::Id search_scroll_id(ui::Ui &ui, int tab) const;

        struct HeroPending {
            SourceKey source{};
            Page page = Page::daily;
            uint64_t queue_version = 0;
            uint64_t account_gen = 0;
        };

        struct RecommendState {
            uint64_t hero_play_gen = 0;
            std::optional<HeroPending> hero_loading;
            uint64_t bento_visit = 0;
            int bento_mode = -1, bento_from_mode = -1;
            int bento_count = 0;
            double bento_since = -10.0;
            std::array<ui::Rect, 4> bento_from{}, bento_cur{};
            float bento_h_from = 0.f, bento_h_cur = 0.f;
            float radar_angle = 0.14f, radar_speed = 0.f;
            double radar_at = -1.0;
            const Browser::TrackList *daily_preview_ptr = nullptr;
            size_t daily_preview_n = 0;
            std::string daily_preview_first, daily_preview;
            std::vector<std::string_view> hero_wrap;
        };

        struct StatsState {
            int range = 0;
            int cached_range = -1;
            uint64_t serial = 0;
            uint64_t visit = 0;
            ui::Hysteresis two_col, stacked_hdr, compact_recent;
            SharedSlot range_slot, recent_slot;
            Store::ListeningStats cache;
            std::vector<Track> tracks;
        };

        struct DetailState {
            std::weak_ptr<const PlaylistInfo> caption_playlist;
            Language caption_language{};
            int caption_count = -1;
            std::string playlist_songs, playlist_plays, playlist_saves, playlist_preview;
            std::weak_ptr<const Browser::TrackList> caption_album;
            std::string album_preview, subtitle;
            uint64_t list_visit = 0, artist_visit = 0;
            bool list_compact = false, list_stacked = false, list_recent_wrap = false;
            bool list_was_loading = false;
            std::string list_art_prev;
            bool artist_compact = false, artist_stacked = false;
            std::vector<std::string_view> intro_wrapped;
            std::vector<size_t> intro_ends;
            uint64_t pinned_cache_bytes = 0;
            double pinned_cache_checked = -100;
            size_t pinned_cache_count = 0;
            bool pinned_was_caching = false;
            bool pinned_cache_pending = false;
        };

        struct FmState {
            Track cur, prev;
            double since = -10;
            bool wide = false;
        };

        struct LocalState {
            int tab = 0;
            std::string pl_id;
            uint64_t pl_serial = 0;
            std::vector<Track> pl_tracks;
        };

        struct CardPending {
            Source source = Source::netease;
            std::string instance;
            CardKind kind = CardKind::playlist;
            std::string id;
            uint64_t queue_version = 0;
            uint64_t account_gen = 0;
        };

        RecommendState rec_;
        StatsState stats_;
        DetailState detail_;
        FmState fm_;
        LocalState local_st_;
        std::shared_ptr<LoopGate> cache_gate_;
        uint64_t card_play_gen_ = 0;
        std::optional<CardPending> card_loading_;
        ui::Rect last_card_cov_{};
        bool last_card_round_ = false;
    };

} // namespace lyren
