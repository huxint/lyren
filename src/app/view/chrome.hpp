#pragma once
#include <cstdint>
#include <inplace_vector>
#include <string>
#include <string_view>
#include <vector>

#include "app/model/browser.hpp"
#include "app/view/part.hpp"

namespace lyren {

    // What frames the pages: the bar across the top (the way back, the platform, search, the account) and the sidebar.
    class Chrome : public Part {
    public:
        explicit Chrome(Shell &shell)
        : Part(shell) {}

        // bar is the top strip beside the window controls; the search box centres on center_x.
        void top_bar(ui::Ui &ui, ui::Rect bar, float center_x);
        void sidebar(ui::Ui &ui, ui::Rect r);

    private:
        enum class JumpKind : uint8_t {
            page,
            playlist,
            queue
        };
        struct QuickJump {
            JumpKind kind = JumpKind::page;
            std::string_view icon;
            std::string title;
            Page page = Page::recommend;
            Card card;
            int queue_index = -1;
        };

        void sync_quick_jumps(std::string_view input);
        void execute_quick_jump(const QuickJump &jump);
        void draw_search_popover(ui::Ui &u, ui::Rect box, ui::Id search_id, bool closing, float vis);

        int search_sel_ = -1;
        std::string last_search_query_;
        double search_pop_since_ = -10, search_pop_closed_ = -1;
        bool search_was_open_ = false;
        bool search_scroll_to_sel_ = false;
        bool search_pop_history_ = false;
        ui::Rect search_pop_box_{};
        std::inplace_vector<QuickJump, 5> search_jumps_, search_pop_jumps_;
        std::string jump_query_;
        SourceKey jump_source_;
        Language jump_lang_ = Language::zh;
        uint64_t jump_local_serial_ = 0, jump_playlist_gen_ = 0, jump_queue_ver_ = 0;
        size_t jump_playlist_count_ = 0;
        uint16_t jump_supports_ = 0;
        uint64_t search_jumps_serial_ = 0, search_pop_jumps_serial_ = 0;
        std::vector<Browser::Suggestion> search_pop_items_;
        uint64_t search_pop_serial_ = 0;
        float search_last_px_ = -1.f, search_last_py_ = -1.f;
    };

} // namespace lyren
