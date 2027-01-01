#include <doctest/doctest.h>
#include <sqlite3.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <format>
#include <iterator>

#include "app/model/accounts.hpp"
#include "app/model/browser.hpp"
#include "app/model/comments.hpp"
#include "app/model/library.hpp"
#include "app/model/local_playlists.hpp"
#include "app/model/pins.hpp"
#include "app/model/playback.hpp"
#include "app/model/social.hpp"
#include "app/model/updates.hpp"
#include "app/view/account_dialog.hpp"
#include "app/view/dialogs.hpp"
#include "app/view/feed.hpp"
#include "app/view/pages.hpp"
#include "app/view/player_bar.hpp"
#include "app/view/profile.hpp"
#include "app/view/settings.hpp"
#include "app/view/side_panel.hpp"
#include "app/view/tracks.hpp"
#include "app/view/tray_menu.hpp"
#include "async.hpp"
#include "gfx/image.hpp"
#include "http_server.hpp"
#include "local/local.hpp"
#include "scene.hpp"
#include "sys/paths.hpp"
#include "temp_dir.hpp"

using namespace lyren;
using test::drew;
using test::overlaps;
using test::Scene;

TEST_CASE("navigation renders the current page and content in both themes") {
    gfx::select_driver(GpuChoice::integrated);
    for (const bool dark : {true, false}) {
        Scene scene({.dark = dark, .queue = {test::Service::song(0), test::Service::song(2)}, .current = 1});
        const std::string tag = dark ? "dark" : "light";
        const auto home = scene.draw();
        CHECK(drew(home, "For you"));
        CHECK(drew(home, "Daily mix"));
        CHECK(drew(home, "/"));
        scene.trace("home-" + tag);

        scene.shell.browser.open_own_profile();
        scene.draw();
        const auto own = scene.draw();
        CHECK(drew(own, "Mira Chen"));
        CHECK(drew(own, "Following"));
        CHECK(drew(own, "Followers"));
        // Profile stat numerals and labels stay cleanly separated.
        const auto *following_lbl = scene.find("Following");
        const auto *count_lbl = scene.find("128");
        REQUIRE(following_lbl != nullptr);
        REQUIRE(count_lbl != nullptr);
        CHECK_FALSE(overlaps(count_lbl->box, following_lbl->box));
        scene.trace("profile-own-" + tag);

        scene.draw(760, 600);
        scene.draw(760, 600);
        scene.trace("profile-own-narrow-" + tag);

        scene.shell.browser.open_profile(Source::netease, std::string(test::Service::friend_id), "Ada Lovelace", "");
        scene.draw();
        const auto other = scene.draw();
        CHECK(drew(other, "Ada Lovelace"));
        scene.trace("profile-other-" + tag);

        scene.shell.browser.open(Page::settings);
        scene.draw();
        scene.draw();
        scene.trace("settings-" + tag);

        scene.shell.browser.open(Page::fm);
        scene.draw();
        const auto fm = scene.draw();
        CHECK(drew(fm, "Night Train"));
        CHECK(drew(fm, "Up next: 夜に駆ける - YOASOBI"));
        scene.trace("fm-" + tag);

        scene.shell.open_comments(Source::netease, Subject::song, "song-0", "Night Train · Mira Chen", "");
        scene.draw();
        const auto comments = scene.draw();
        CHECK(drew(comments, "Popular"));
        CHECK(drew(comments, "The bridge at two minutes in is the whole song."));
        scene.trace("comments-" + tag);

        scene.shell.panel.show(SidePanel::Kind::none);
        scene.shell.stage.show(true);
        scene.draw();
        const auto stage = scene.draw();
        CHECK(scene.find("chevron-down", true) != nullptr);
        CHECK(drew(stage, "Paper Planes Over the Harbour at Dawn"));
        scene.trace("stage-" + tag);
    }
}

TEST_CASE("browser back and forward navigation work through title bar buttons") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.draw();
    CHECK_FALSE(scene.shell.browser.can_go_back());
    CHECK_FALSE(scene.shell.browser.can_go_forward());

    scene.shell.browser.open(Page::settings);
    scene.draw();
    CHECK(scene.shell.browser.route().page == Page::settings);
    CHECK(scene.shell.browser.can_go_back());
    CHECK_FALSE(scene.shell.browser.can_go_forward());

    const auto *back = scene.find("chevron-left", true);
    REQUIRE(back != nullptr);
    scene.click(*back);
    CHECK(scene.shell.browser.route().page == Page::recommend);
    CHECK_FALSE(scene.shell.browser.can_go_back());
    CHECK(scene.shell.browser.can_go_forward());

    const auto *forward = scene.find("chevron-right", true);
    REQUIRE(forward != nullptr);
    scene.click(*forward);
    CHECK(scene.shell.browser.route().page == Page::settings);
    CHECK(scene.shell.browser.can_go_back());
    CHECK_FALSE(scene.shell.browser.can_go_forward());
}

TEST_CASE("browser history restores previous search query and results") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.draw();

    scene.shell.browser.query = "alpha";
    scene.shell.browser.search();
    const auto first = scene.draw();
    CHECK(scene.shell.browser.searched() == "alpha");
    CHECK(drew(first, "\"alpha\""));
    CHECK(drew(first, "Result for alpha"));

    scene.shell.browser.query = "beta";
    scene.shell.browser.search();
    const auto second = scene.draw();
    CHECK(scene.shell.browser.searched() == "beta");
    CHECK(drew(second, "\"beta\""));
    CHECK(drew(second, "Result for beta"));

    REQUIRE(scene.shell.browser.back());
    const auto back = scene.draw();
    CHECK(scene.shell.browser.query == "alpha");
    CHECK(scene.shell.browser.searched() == "alpha");
    CHECK(drew(back, "\"alpha\""));
    CHECK(drew(back, "Result for alpha"));
    CHECK_FALSE(drew(back, "Result for beta"));

    REQUIRE(scene.shell.browser.forward());
    const auto fwd = scene.draw();
    CHECK(scene.shell.browser.query == "beta");
    CHECK(scene.shell.browser.searched() == "beta");
    CHECK(drew(fwd, "\"beta\""));
    CHECK(drew(fwd, "Result for beta"));
}

TEST_CASE("profile head keeps badges and counts inside a narrow window") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.shell.browser.open_own_profile();
    constexpr float w = 420, h = 700;
    scene.draw(w, h);
    const auto runs = scene.draw(w, h);
    CHECK(drew(runs, "Mira Chen"));
    // With no room beside the name the badges stand among the facts, and the post button is its icon alone.
    CHECK(drew(runs, "VIP"));
    CHECK(drew(runs, "Lv.8"));
    CHECK_FALSE(drew(runs, "New post"));
    CHECK(scene.find("square-pen", true) != nullptr);
    for (const std::string_view label : {"Following", "Followers", "Posts", "Songs played"}) {
        CAPTURE(label);
        const auto *run = scene.find(label);
        REQUIRE(run != nullptr);
        CHECK_FALSE(run->cut);
        CHECK(run->box.x >= 16 - 1);
        CHECK(run->box.right() <= w - 16 + 1);
    }
}

TEST_CASE("a press held on one listener's follow button does not land on the next listener's") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    auto followed = [&] {
        return std::ranges::count_if(scene.service.calls, [](const std::string &call) {
            return call.starts_with("follow ");
        });
    };
    scene.shell.browser.open_profile(Source::netease, std::string(test::Service::friend_id), "Ada Lovelace", "");
    scene.draw();
    scene.draw();
    const auto *follow = scene.find("Follow");
    REQUIRE(follow != nullptr);
    const float x = follow->box.x + follow->box.w / 2, y = follow->box.y + follow->box.h / 2;
    scene.button(x, y, true);
    scene.shell.browser.open_profile(Source::netease, "user-2", "Grace", "");
    scene.draw();
    scene.button(x, y, false);
    scene.draw();
    CHECK(followed() == 0);
    // The same button, pressed and released on the page it belongs to, follows them.
    REQUIRE(scene.find("Follow") != nullptr);
    scene.button(x, y, true);
    scene.button(x, y, false);
    scene.draw();
    CHECK(followed() == 1);
}

TEST_CASE("profile refresh menu only refreshes the visit it was opened on") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.shell.browser.open_profile(Source::netease, std::string(test::Service::friend_id), "Ada Lovelace", "");
    scene.draw();
    scene.draw();
    const auto *more = scene.find("ellipsis", true);
    REQUIRE(more != nullptr);
    REQUIRE(more->box.y < 300);
    scene.click(*more);
    const auto *refresh = scene.find("Refresh");
    REQUIRE(refresh != nullptr);
    const float rx = refresh->box.x + refresh->box.w / 2, ry = refresh->box.y + refresh->box.h / 2;

    // Navigating away does not dismiss an open menu: choosing Refresh from Ada's menu must leave Grace's visit alone.
    scene.shell.browser.open_profile(Source::netease, "user-2", "Grace", "");
    scene.draw();
    REQUIRE(scene.ui.menu_open());
    const auto grace = scene.shell.browser.route().profile;
    REQUIRE(grace != nullptr);
    scene.click(rx, ry);
    CHECK(scene.shell.browser.route().profile == grace);

    // Refresh opened on Grace's own visit replaces it.
    more = scene.find("ellipsis", true);
    REQUIRE(more != nullptr);
    scene.click(*more);
    refresh = scene.find("Refresh");
    REQUIRE(refresh != nullptr);
    scene.click(*refresh);
    CHECK(scene.shell.browser.route().profile != grace);
}

TEST_CASE("a profile head navigation click stops later clicks in the same frame from touching the old profile") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.service.capabilities.posts = false;
    scene.shell.browser.open_own_profile();
    scene.draw();
    scene.draw();
    const auto page = scene.shell.browser.route().profile;
    REQUIRE(page != nullptr);
    REQUIRE(page->info.has_value());
    // With listened hidden, the four head stats are Following, Followers, Liked songs, Playlists.
    page->info->listened = -1;
    scene.draw();
    CHECK(page->section == Social::Section::overview);

    const auto *liked = scene.find("Liked songs");
    const auto *people_tab = scene.find("People");
    REQUIRE(liked != nullptr);
    REQUIRE(people_tab != nullptr);
    const float lx = liked->box.x + liked->box.w / 2, ly = liked->box.y + liked->box.h / 2;
    const float px = people_tab->box.x + people_tab->box.w / 2, py = people_tab->box.y + people_tab->box.h / 2;

    // A second click in the same frame on the old page's Playlists stat or People tab must be ignored.
    const ui::Painter::Run *playlists_stat = nullptr;
    for (const auto &run : scene.painter.runs()) {
        if (!run.icon && run.text == "Playlists" && std::abs(run.box.y - liked->box.y) < 12) {
            playlists_stat = &run;
            break;
        }
    }
    REQUIRE(playlists_stat != nullptr);
    const float sx = playlists_stat->box.x + playlists_stat->box.w / 2, sy = playlists_stat->box.y + playlists_stat->box.h / 2;

    scene.clicks({{lx, ly}, {sx, sy}, {px, py}});
    CHECK(scene.shell.browser.route().page == Page::liked);
    CHECK(page->section == Social::Section::overview);
}

TEST_CASE("switching profile tabs while scrolled restores the section top") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.shell.browser.open_own_profile();
    constexpr float w = 1180, h = 460;
    scene.draw(w, h);
    scene.draw(w, h);
    const ui::Id scroll = ui::sub_id(scene.ui.id("profile"), scene.shell.browser.route().serial);
    scene.ui.scroll_to(scroll, 380.f);
    scene.draw(w, h);
    REQUIRE(scene.ui.scroll_offset(scroll) > 260.f);
    const auto *col_tab = scene.find("Collection");
    REQUIRE(col_tab != nullptr);
    scene.click(*col_tab, w, h);
    CHECK(scene.shell.browser.route().profile->section == Social::Section::collection);
    CHECK(scene.ui.scroll_offset(scroll) <= 220.f);
}

TEST_CASE("playlist and album comment buttons switch subjects and close the active panel") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.service.on_album = [](std::string) -> Task<Result<AlbumInfo>> {
        co_return AlbumInfo{.thread = "thread-id", .tracks = {test::Service::song(0)}};
    };
    auto click_comments = [&] {
        const auto *button = scene.find("message-square", true);
        REQUIRE(button);
        scene.click(*button);
    };
    auto &shell = scene.shell;
    shell.browser.open(Card{.id = "thread-id", .title = "Playlist"});
    scene.draw();
    click_comments();
    CHECK(shell.comments_open(Source::netease, Subject::playlist, "thread-id"));
    click_comments();
    CHECK(shell.panel.kind() == SidePanel::Kind::none);
    click_comments();

    shell.browser.open(Card{.kind = CardKind::album, .id = "album", .title = "Album"});
    scene.draw();
    REQUIRE(shell.comments_open(Source::netease, Subject::playlist, "thread-id"));
    click_comments();
    CHECK(shell.comments_open(Source::netease, Subject::album, "thread-id"));
    click_comments();
    CHECK(shell.panel.kind() == SidePanel::Kind::none);
}

TEST_CASE("comments docked composer expands, cancels reply safely, posts, and isolates visits") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.shell.open_comments(Source::netease, Subject::song, "song-0", "Night Train · Mira Chen", "");
    scene.draw();
    const auto initial = scene.draw();
    CHECK(drew(initial, "Ada Lovelace"));
    CHECK(drew(initial, "What does this music bring to mind?"));

    // Reply opens the docked composer; cancelling the reply in the same frame must not dereference freed memory.
    const auto *reply_btn = scene.find("Reply");
    REQUIRE(reply_btn != nullptr);
    const auto replying = scene.click(*reply_btn);
    CHECK(drew(replying, "Replying to Ada Lovelace"));
    CHECK(drew(replying, "Post"));

    const ui::Painter::Run *cancel_reply = nullptr;
    for (const auto &run : scene.painter.runs()) {
        if (run.icon && run.text == "x" && run.box.y > 400) {
            cancel_reply = &run;
            break;
        }
    }
    REQUIRE(cancel_reply != nullptr);
    const auto after_cancel = scene.click(*cancel_reply);
    CHECK_FALSE(drew(after_cancel, "Replying to Ada Lovelace"));
    CHECK(drew(after_cancel, "Post"));

    // Typing and clicking Post sends the comment and collapses the dock.
    scene.shell.comments.thread().draft->text = "Great bridge.";
    scene.draw();
    const auto *post_btn = scene.find("Post");
    REQUIRE(post_btn != nullptr);
    scene.click(*post_btn);
    CHECK(std::ranges::any_of(scene.service.calls, [](std::string_view c) {
        return c == "post-comment song-0 - Great bridge.";
    }));
    CHECK_FALSE(scene.shell.comments.thread().draft->expanded);

    // A held press on song-0's composer trigger must not expand song-1's composer after a subject switch.
    const auto *trigger = scene.find("What does this music bring to mind?");
    REQUIRE(trigger != nullptr);
    const float tx = trigger->box.x + trigger->box.w / 2, ty = trigger->box.y + trigger->box.h / 2;
    scene.button(tx, ty, true);
    scene.shell.open_comments(Source::netease, Subject::song, "song-1", "Harbour · Mira Chen", "");
    scene.draw();
    scene.button(tx, ty, false);
    scene.draw();
    CHECK_FALSE(scene.shell.comments.thread().draft->expanded);

    // Opening replies shows the pinned root comment and replies, and Back returns to the comment list.
    const auto *replies_btn = scene.find("2 replies");
    REQUIRE(replies_btn != nullptr);
    const auto in_replies = scene.click(*replies_btn);
    CHECK(drew(in_replies, "Replies"));
    CHECK(drew(in_replies, "Same here."));
    const ui::Painter::Run *back = nullptr;
    for (const auto &run : scene.painter.runs()) {
        if (run.icon && run.text == "chevron-left" && run.box.x > 700) {
            back = &run;
            break;
        }
    }
    REQUIRE(back != nullptr);
    const auto back_list = scene.click(*back);
    CHECK(drew(back_list, "Popular"));
}

TEST_CASE("comment delete confirmation targets the subject where Delete was clicked") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.shell.open_comments(Source::netease, Subject::song, "song-0", "Night Train · Mira Chen", "");
    scene.draw();
    scene.draw();
    const auto *trash = scene.find("trash", true);
    REQUIRE(trash != nullptr);
    const auto modal = scene.click(*trash);
    CHECK(drew(modal, "Delete comment?"));

    // Switch to another song before confirming deletion.
    scene.shell.open_comments(Source::netease, Subject::song, "song-1", "Harbour · Mira Chen", "");
    scene.draw();
    const auto *confirm = scene.find("Delete");
    REQUIRE(confirm != nullptr);
    scene.click(*confirm);
    CHECK(std::ranges::any_of(scene.service.calls, [](std::string_view c) {
        return c == "delete-comment song-0 c3";
    }));
    CHECK_FALSE(std::ranges::any_of(scene.service.calls, [](std::string_view c) {
        return c.starts_with("delete-comment song-1 ");
    }));
}

TEST_CASE("unliking a song on the liked songs page defers list erasure until the frame finishes") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.shell.browser.open(Page::liked);
    scene.draw();
    const auto before = scene.draw();
    REQUIRE(scene.shell.browser.route().list != nullptr);
    const size_t initial_count = scene.shell.browser.route().list->tracks.size();
    REQUIRE(initial_count >= 2);
    CHECK(drew(before, "Night Train"));

    const ui::Painter::Run *row_heart = nullptr;
    for (const auto &run : scene.painter.runs()) {
        if (run.icon && run.text == "heart-fill" && run.box.x > 800 && run.box.y > 220 && run.box.y < 640) {
            row_heart = &run;
            break;
        }
    }
    REQUIRE(row_heart != nullptr);
    scene.click(*row_heart);
    CHECK(std::ranges::any_of(scene.service.calls, [](std::string_view c) {
        return c.starts_with("like ") && c.ends_with(" false");
    }));
    CHECK(scene.shell.browser.route().list->tracks.size() == initial_count - 1);
    scene.draw();
}

TEST_CASE("an empty playlist and a refused playlist use distinct page states") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.service.on_tracks = [](Card card) -> Task<Result<std::vector<Track>>> {
        if (card.id == "private") {
            co_return std::unexpected("Access denied");
        }
        co_return std::vector<Track>{};
    };
    scene.shell.browser.open(Card{.id = "empty", .title = "Empty playlist"});
    auto runs = scene.draw();
    CHECK(drew(runs, "No songs here yet"));
    CHECK_FALSE(drew(runs, "Could not load this"));
    scene.shell.browser.open(Card{.id = "private", .title = "Private playlist"});
    runs = scene.draw();
    CHECK(drew(runs, "Could not load this"));
    CHECK(drew(runs, "Access denied"));
}

TEST_CASE("profile collection failure renders error once without retrying every frame") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    int album_requests = 0;
    scene.service.on_collected_albums = [&]() -> Task<Result<std::vector<Card>>> {
        ++album_requests;
        co_return std::unexpected("Collection service unavailable");
    };
    scene.shell.browser.open_own_profile();
    scene.draw();
    scene.draw();
    album_requests = 0;
    const auto *col_tab = scene.find("Collection");
    REQUIRE(col_tab != nullptr);
    auto runs = scene.click(*col_tab);
    for (int i = 0; i < 6; ++i) {
        runs = scene.draw();
    }
    CHECK(album_requests == 1);
    CHECK(drew(runs, "Collection service unavailable"));
    CHECK_FALSE(scene.ui.animating());
}

TEST_CASE("recommend Bento cards split direct playback from navigation and display daily preview") {
    gfx::select_driver(GpuChoice::integrated);
    test::Gate stream;
    Scene scene;
    scene.service.release_categories[0] = {{"0", "All"}};
    scene.service.on_stream = [&](Track, Quality) -> Task<Result<Stream>> {
        co_await stream;
        co_return std::unexpected("Stopped");
    };
    // Warm daily tracks into cache as Browser::warm_catalog does on startup.
    auto daily_list = scene.shell.browser.built_in(Page::daily, Source::netease, true);
    spawn(scene.shell.browser.load_list(daily_list, Page::daily, {.source = Source::netease}, false, false));

    const auto runs = scene.draw(1280, 800);
    CHECK(drew(runs, "3 songs, updated daily"));
    CHECK(drew(runs, "Mira Chen / YOASOBI / The Long Afternoon Ensemble"));

    // Collect play buttons rendered inside the Bento cards (y < 420, inside page x > 220).
    std::vector<const ui::Painter::Run *> play_icons;
    for (const auto &run : runs) {
        if (run.icon && run.text == "play-fill" && run.box.x > 220.f && run.box.y < 420.f) {
            play_icons.push_back(&run);
        }
    }
    REQUIRE(play_icons.size() == 3);
    // Order: Daily mix (left column), Personal FM (top-right), Radar (bottom-right-left).
    const ui::Painter::Run daily_play = *play_icons[0];
    const ui::Painter::Run fm_play = *play_icons[1];
    const ui::Painter::Run radar_play = *play_icons[2];

    // 1. Clicking Daily play button starts playback immediately without leaving the recommend page.
    scene.click(daily_play, 1280, 800);
    CHECK(scene.shell.browser.route().page == Page::recommend);
    CHECK(scene.shell.playback.playing());
    REQUIRE(scene.shell.playback.current() != nullptr);
    CHECK(scene.shell.playback.current()->id == test::Service::song(0).id);

    // Clicking the same play button again toggles pause cleanly.
    scene.click(daily_play, 1280, 800);
    CHECK_FALSE(scene.shell.playback.playing());

    // 2. Clicking Personal FM play button fetches radio if empty and starts radio playback on the recommend page.
    scene.click(fm_play, 1280, 800);
    CHECK(scene.shell.browser.route().page == Page::recommend);
    CHECK(scene.shell.playback.radio(Source::netease));
    CHECK(scene.shell.playback.playing());

    // 3. Clicking Radar play button loads Radar tracks on demand and starts playing without navigating away.
    scene.click(radar_play, 1280, 800);
    CHECK(scene.shell.browser.route().page == Page::recommend);
    CHECK_FALSE(scene.shell.playback.radio());
    REQUIRE(scene.shell.playback.current() != nullptr);
    CHECK(scene.shell.playback.current()->id == test::Service::song(2).id);
    REQUIRE(stream.waiting());
    scene.shell.playback.stop();
    CHECK_FALSE(stream.waiting());

    // 4. Clicking the Daily mix card title navigates to Page::daily.
    const auto *daily_title = scene.find("Daily mix");
    REQUIRE(daily_title != nullptr);
    scene.click(*daily_title, 1280, 800);
    CHECK(scene.shell.browser.route().page == Page::daily);

    // 5. Responsive Bento reflow: monotonic across sidebar unfold (no medium->wide->medium ping-pong),
    // non-overlapping during two-phase morph, balanced in narrow+Queue layout, and settles completely idle.
    Scene anim({.motion = 1.0});
    anim.service.release_categories[0] = {{"0", "All"}};
    auto find_card_title = [](std::span<const ui::Painter::Run> runs, std::string_view text, float min_x = 70.f) -> const ui::Painter::Run * {
        for (const auto &run : runs) {
            if (!run.icon && run.text == text && run.box.x >= min_x) {
                return &run;
            }
        }
        return nullptr;
    };
    auto check_bento_disjoint = [&](std::span<const ui::Painter::Run> runs, float min_x) {
        const auto *d = find_card_title(runs, "Daily mix", min_x);
        const auto *f = find_card_title(runs, "Personal FM", min_x);
        const auto *r = find_card_title(runs, "Radar", min_x);
        const auto *n = find_card_title(runs, "New releases", min_x);
        REQUIRE(d != nullptr);
        REQUIRE(f != nullptr);
        REQUIRE(r != nullptr);
        REQUIRE(n != nullptr);
        CHECK_FALSE(overlaps(d->box, f->box));
        CHECK_FALSE(overlaps(f->box, r->box));
        CHECK_FALSE(overlaps(r->box, n->box));
        return std::array{d->box, f->box, r->box, n->box};
    };

    // Start narrow (740x760 + Queue panel open): all 4 cards stack cleanly inside the page column.
    anim.shell.panel.show(SidePanel::Kind::queue);
    for (int i = 0; i < 6; ++i) {
        anim.draw_dt(740, 760, 0.5);
    }
    const float page_right = 740.f - 8.f - SidePanel::width(SidePanel::Kind::queue, 740.f);
    const auto narrow_boxes = check_bento_disjoint(anim.painter.runs(), 70.f);
    CHECK(narrow_boxes[0].y < narrow_boxes[1].y);
    CHECK(narrow_boxes[1].y < narrow_boxes[2].y);
    CHECK(narrow_boxes[2].y < narrow_boxes[3].y);
    for (const auto &box : narrow_boxes) {
        CHECK(box.right() <= page_right);
    }
    // The artwork gives way to the titles.
    for (std::string_view title : {"Daily mix", "Personal FM", "Radar", "New releases"}) {
        CHECK_FALSE(find_card_title(anim.painter.runs(), title)->cut);
    }
    CHECK_FALSE(anim.ui.animating());

    // Dragging up across the sidebar unfold boundary (760 -> 905 -> 920 -> 1280) stays medium until after unfold.
    anim.shell.panel.show(SidePanel::Kind::none);
    for (float w : {760.f, 905.f, 920.f}) {
        for (int i = 0; i < 6; ++i) {
            anim.draw_dt(w, 760, 0.2);
        }
        const auto boxes = check_bento_disjoint(anim.painter.runs(), w >= 912.f ? 220.f : 70.f);
        CHECK(boxes[1].y > boxes[0].bottom()); // FM stays below Daily mix (no premature wide flip before sidebar unfolds)
    }

    // Crossing into wide (1280x800) morphs in two non-overlapping phases (horizontal slide, then vertical rise) and settles idle.
    const auto mid_start = check_bento_disjoint(anim.draw_dt(1280, 800, 0.016), 220.f);
    const auto mid_a = check_bento_disjoint(anim.draw_dt(1280, 800, 0.05), 220.f);
    const auto mid_b = check_bento_disjoint(anim.draw_dt(1280, 800, 0.07), 220.f);
    CHECK(anim.ui.animating());
    CHECK(mid_a[1].x > mid_start[1].x + 20.f);
    CHECK(mid_b[1].x > mid_a[1].x + 10.f);
    CHECK(mid_b[1].y < mid_a[1].y - 10.f);
    for (int i = 0; i < 6; ++i) {
        anim.draw_dt(1280, 800, 0.5);
    }
    const auto wide_end = check_bento_disjoint(anim.painter.runs(), 220.f);
    CHECK(wide_end[1].y < mid_b[1].y - 10.f);
    CHECK(wide_end[1].x > wide_end[0].right());
    CHECK(wide_end[1].y < wide_end[2].y);
    CHECK_FALSE(anim.ui.animating());

    // 6. Daily mix sleeves stay on opaque tonal placeholders until Page::daily arrives (never flashing recommended or
    // daily-playlist covers) and keep opaque tonal backing underneath while cover art downloads and cross-fades in.
    gfx::Image cover_img{.w = 128, .h = 128, .px = std::vector<uint8_t>(128 * 128 * 4, 210)};
    auto &anim_lib = anim.shell.library.shelf(Source::netease);
    anim_lib.recommended.cards = {
        {.kind = CardKind::playlist, .source = Source::netease, .id = "rec-0", .title = "Rec 0", .cover = "https://cdn.example/rec-0.jpg"},
        {.kind = CardKind::playlist, .source = Source::netease, .id = "rec-1", .title = "Rec 1", .cover = "https://cdn.example/rec-1.jpg"},
        {.kind = CardKind::playlist, .source = Source::netease, .id = "rec-2", .title = "Rec 2", .cover = "https://cdn.example/rec-2.jpg"},
    };
    anim_lib.daily_lists = {
        {.kind = CardKind::playlist, .source = Source::netease, .id = "dl-0", .title = "Daily List 0", .cover = "https://cdn.example/dl-0.jpg"},
        {.kind = CardKind::playlist, .source = Source::netease, .id = "dl-1", .title = "Daily List 1", .cover = "https://cdn.example/dl-1.jpg"},
        {.kind = CardKind::playlist, .source = Source::netease, .id = "dl-2", .title = "Daily List 2", .cover = "https://cdn.example/dl-2.jpg"},
    };
    for (const auto &c : anim_lib.recommended.cards) {
        anim.shell.images.put(c.cover, 128, cover_img);
    }
    for (const auto &c : anim_lib.daily_lists) {
        anim.shell.images.put(c.cover, 128, cover_img);
    }
    auto count_daily_sleeves = [](const Scene &s, float min_img_a, float max_img_a) {
        size_t opaque_grad = 0, images = 0;
        for (const auto &pr : s.painter.prims()) {
            if (pr.params[3] == 0.f || pr.rect[0] < 220.f || pr.rect[0] > 760.f || pr.rect[1] < 80.f || pr.rect[1] > 420.f || pr.rect[2] < 50.f) {
                continue;
            }
            const auto kind = static_cast<gfx::Kind>(pr.info[0]);
            if (kind == gfx::Kind::rect && pr.info[2] == gfx::flag_gradient && pr.color[3] >= 0.99f && pr.color2[3] >= 0.99f) {
                ++opaque_grad;
            } else if (kind == gfx::Kind::image && pr.color[3] >= min_img_a && pr.color[3] <= max_img_a) {
                ++images;
            }
        }
        return std::pair{opaque_grad, images};
    };

    anim.draw_dt(1280, 800, 0.016);
    CHECK(count_daily_sleeves(anim, 0.01f, 1.01f) == std::pair<size_t, size_t>{3, 0});

    anim.service.features.daily.songs = []() -> Task<Result<std::vector<Track>>> {
        std::vector<Track> out;
        for (int i = 0; i < 3; ++i) {
            Track t = test::Service::song(i);
            t.cover = std::format("https://cdn.example/daily-{}.jpg", i);
            out.push_back(std::move(t));
        }
        co_return out;
    };
    auto anim_daily = anim.shell.browser.built_in(Page::daily, Source::netease, true);
    spawn(anim.shell.browser.load_list(anim_daily, Page::daily, {.source = Source::netease}, false, false));
    anim.draw_dt(1280, 800, 0.016);
    CHECK(count_daily_sleeves(anim, 0.01f, 1.01f) == std::pair<size_t, size_t>{3, 0});

    for (int i = 0; i < 3; ++i) {
        anim.shell.images.put(std::format("https://cdn.example/daily-{}.jpg", i), 128, cover_img);
    }
    anim.draw_dt(1280, 800, 0.08);
    CHECK(count_daily_sleeves(anim, 0.05f, 0.95f) == std::pair<size_t, size_t>{3, 3});

    anim.draw_dt(1280, 800, 0.5);
    CHECK(count_daily_sleeves(anim, 0.99f, 1.01f) == std::pair<size_t, size_t>{0, 3});

    // When signed out, Page::daily is not preloaded, so Daily mix sleeves fall back to recommended covers.
    Scene guest({.signed_in = false, .motion = 1.0});
    auto &guest_lib = guest.shell.library.shelf(Source::netease);
    guest_lib.recommended.cards = anim_lib.recommended.cards;
    for (const auto &c : guest_lib.recommended.cards) {
        guest.shell.images.put(c.cover, 128, cover_img);
    }
    guest.draw_dt(1280, 800, 0.016);
    guest.draw_dt(1280, 800, 0.5);
    CHECK(count_daily_sleeves(guest, 0.99f, 1.01f) == std::pair<size_t, size_t>{0, 3});

    // 7. Personal FM sleeve displays its preloaded track cover even before clicking/playing FM.
    Track fm_song = test::Service::song(5);
    fm_song.cover = "https://cdn.example/fm-0.jpg";
    anim_lib.radio = {fm_song};
    anim_lib.radio_pos = 0;
    anim.shell.images.put(fm_song.cover, 128, cover_img);
    anim.draw_dt(1280, 800, 0.5);
    CHECK_FALSE(anim.shell.playback.radio());
    const bool fm_cover_drawn = std::ranges::any_of(anim.painter.prims(), [](const auto &pr) {
        return static_cast<gfx::Kind>(pr.info[0]) == gfx::Kind::image && pr.rect[0] > 760.f && pr.rect[1] > 80.f && pr.rect[1] < 260.f && pr.color[3] >= 0.99f;
    });
    CHECK(fm_cover_drawn);

    // The underlying page is still drawn while the stage rises; clicks over the rising stage must not hit it.
    const float sx = wide_end[0].x + wide_end[0].w * 0.5f, sy = wide_end[0].y + wide_end[0].h * 0.5f;
    anim.shell.stage.show(true);
    anim.draw_dt(1280, 800, 0.016);
    anim.draw_dt(1280, 800, 0.35);
    anim.button(sx, sy, true, 1280, 800, 0.016);
    anim.button(sx, sy, false, 1280, 800, 0.016);
    CHECK(anim.shell.browser.route().page == Page::recommend);
    CHECK(anim.shell.stage.open());
}

TEST_CASE("an unknown album preference retries the collection before offering a write") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    const Card album{.kind = CardKind::album, .id = "saved-album", .title = "Saved album"};
    int reads = 0;
    scene.service.on_collected_albums = [&]() -> Task<Result<std::vector<Card>>> {
        if (++reads == 1) {
            co_return std::unexpected("Collection unavailable");
        }
        co_return std::vector{album};
    };
    scene.shell.browser.open(album);
    scene.draw();
    CHECK(scene.find("Save") == nullptr);
    const auto *retry = scene.find("Retry");
    REQUIRE(retry);
    scene.click(*retry);
    CHECK(reads == 2);
    CHECK(scene.find("Saved") != nullptr);
}

TEST_CASE("returning to a list restores its scroll and its refresh button reloads the list") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    int reads = 0;
    scene.service.on_tracks = [&](Card) -> Task<Result<std::vector<Track>>> {
        ++reads;
        std::vector<Track> tracks;
        for (int i = 0; i < 24; ++i) {
            tracks.push_back(test::Service::song(i));
        }
        co_return tracks;
    };
    scene.shell.browser.open(Card{.id = "pl-1", .title = "Evening Mix"});
    scene.draw();
    const auto scroll = ui::sub_id(scene.ui.id("tracks"), scene.shell.browser.route().serial);
    scene.ui.scroll_to(scroll, 320.f);
    scene.draw();
    REQUIRE(scene.ui.scroll_offset(scroll) > 200.f);
    scene.shell.browser.open(Page::daily);
    scene.draw();
    const auto daily_scroll = ui::sub_id(scene.ui.id("tracks"), scene.shell.browser.route().serial);
    CHECK(scene.ui.scroll_offset(daily_scroll) == doctest::Approx(0.f));
    REQUIRE(scene.shell.browser.back());
    scene.draw();
    CHECK(scene.ui.scroll_offset(scroll) > 200.f);
    CHECK(scene.find("Evening Mix") != nullptr);
    CHECK(scene.find("refresh-cw", true) == nullptr);
    scene.ui.scroll_to(scroll, 0.f);
    scene.draw();
    const auto *refresh = scene.find("refresh-cw", true);
    REQUIRE(refresh);
    scene.click(*refresh);
    CHECK(reads == 2);
}

TEST_CASE("profile timeline groups posts by sticky year rail, handles undated posts, and blocks occluded hover") {
    gfx::select_driver(GpuChoice::integrated);
    auto make_ms = [](int year, int month, int day, int hour, int minute) -> int64_t {
        std::tm tm{};
        tm.tm_year = year - 1900;
        tm.tm_mon = month - 1;
        tm.tm_mday = day;
        tm.tm_hour = hour;
        tm.tm_min = minute;
        tm.tm_isdst = -1;
        return static_cast<int64_t>(std::mktime(&tm)) * 1000;
    };
    const auto count_text = [](std::span<const ui::Painter::Run> runs, std::string_view s) {
        return std::ranges::count_if(runs, [&](const ui::Painter::Run &r) {
            return !r.icon && r.text == s;
        });
    };

    Scene scene;
    scene.service.on_posts = [&](std::string, std::string) -> Task<Result<PostPage>> {
        std::vector<Post> out;
        auto add = [&](std::string id, int y, int m, int d, std::string text) {
            Post p = test::Service::post(std::move(id), test::Service::person(0), std::move(text), false);
            p.time = make_ms(y, m, d, 12, 0);
            out.push_back(std::move(p));
        };
        add("y26-1", 2026, 5, 18, "Late spring rain over the river.\nSecond line to give this post room.");
        add("y26-2", 2026, 3, 9, "Afternoon vinyl session on the desk.");
        add("y25-1", 2025, 11, 28, "November harbour fog and slow drums.");
        add("y24-1", 2024, 10, 3, "Old cassette found in a drawer.");
        co_return PostPage{.posts = std::move(out)};
    };
    scene.shell.browser.open_profile(Source::netease, std::string(test::Service::friend_id), "Ada Lovelace", "");
    scene.draw(1180, 620);
    const auto rest = scene.draw(1180, 620);
    CHECK(count_text(rest, "2026") == 1);

    // Narrow pinned year header clips occluded posts and never leaks pointer cursor from hidden action buttons.
    const ui::Id scroll = ui::sub_id(scene.ui.id("profile"), scene.shell.browser.route().serial);
    scene.ui.scroll_to(scroll, 260.f);
    scene.draw(440, 620);
    const auto narrow = scene.draw(440, 620);
    const auto *narrow_y26 = scene.find("2026");
    REQUIRE(narrow_y26 != nullptr);
    for (const auto &run : narrow) {
        if (!run.icon && (run.text == "18" || run.text == "09" || run.text == "May" || run.text == "Mar")) {
            CHECK_FALSE(overlaps(narrow_y26->box, run.box));
        }
    }
    scene.point(395.f, narrow_y26->box.y + narrow_y26->box.h / 2);
    scene.draw(440, 620);
    CHECK(scene.ui.cursor == wl::Cursor::arrow);

    // Undated posts (time == 0) stay in their surrounding chapter without splitting it; pagination and deletion update chapters cleanly.
    Scene edge;
    int page_calls = 0;
    edge.service.on_posts = [&](std::string, std::string) -> Task<Result<PostPage>> {
        ++page_calls;
        if (page_calls == 1) {
            Post a = test::Service::post("e1", test::Service::me(), "Dated first.", true);
            a.time = make_ms(2026, 4, 10, 12, 0);
            Post b = test::Service::post("e2", test::Service::me(), "Undated middle.", true);
            b.time = 0;
            Post c = test::Service::post("e3", test::Service::me(), "Dated third.", true);
            c.time = make_ms(2026, 2, 5, 9, 0);
            co_return PostPage{.posts = {std::move(a), std::move(b), std::move(c)}, .more = true, .cursor = "p2"};
        }
        Post d = test::Service::post("e4", test::Service::me(), "Older year page.", true);
        d.time = make_ms(2024, 9, 1, 18, 0);
        co_return PostPage{.posts = {std::move(d)}, .more = false};
    };
    edge.shell.browser.open_own_profile();
    edge.draw(1180, 1200);
    const auto *posts_tab = edge.find("Posts");
    REQUIRE(posts_tab != nullptr);
    edge.click(*posts_tab, 1180, 1200);
    const auto p1 = edge.draw(1180, 1200);
    CHECK(count_text(p1, "2026") == 1);
    CHECK(drew(p1, "Undated middle."));
    const auto page = edge.shell.browser.route().profile;
    REQUIRE(page != nullptr);
    CHECK(page->posts->items.size() == 4);
    CHECK(drew(p1, "2024"));

    edge.shell.social.remove(Source::netease, page->posts->items.back());
    const auto after_del = edge.draw(1180, 1200);
    CHECK_FALSE(drew(after_del, "2024"));
    CHECK(count_text(after_del, "2026") == 1);
}

TEST_CASE("list filtering, keyboard selection and playback share the live display order") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.service.features.daily.songs = []() -> Task<Result<std::vector<Track>>> {
        std::vector<Track> songs;
        for (int i = 0; i < 32; ++i) {
            auto track = test::Service::song(i);
            track.title = std::format("Song {:02}", 31 - i);
            track.artist = i == 3 || i == 17 ? "Mira Chen" : "Other";
            songs.push_back(std::move(track));
        }
        co_return songs;
    };
    scene.service.features.daily.dislike = [](std::string) -> Task<Result<std::optional<Track>>> {
        co_return test::Service::song(3);
    };
    auto &browser = scene.shell.browser;
    browser.open(Page::daily);
    scene.draw();
    const auto *first = scene.find("Song 31");
    REQUIRE(first);
    scene.click(*first);
    scene.key(XKB_KEY_Page_Down);
    CHECK(browser.selection().selected > 1);
    scene.key(XKB_KEY_End);
    CHECK(browser.selection().selected == 31);
    CHECK(scene.find("Song 00"));
    scene.key(XKB_KEY_Home);
    CHECK(browser.selection().selected == 0);
    scene.key(XKB_KEY_Down, wl::mod_shift);
    scene.key(XKB_KEY_Down, wl::mod_shift);
    CHECK(browser.selection().chosen.size() == 3);
    scene.key(XKB_KEY_Up, wl::mod_shift);
    CHECK(browser.selection().chosen.size() == 2);
    scene.key(XKB_KEY_End, wl::mod_shift);
    CHECK(browser.selection().chosen.size() == 32);
    scene.key(XKB_KEY_Home, wl::mod_shift);
    CHECK(browser.selection().chosen.size() == 1);
    CHECK(browser.selection().contains(test::Service::song(0)));
    scene.key(XKB_KEY_Escape);
    const auto *title = scene.find("Title");
    REQUIRE(title);
    const auto sorted = scene.click(*title);
    const auto filter = std::ranges::find_if(sorted, [](const auto &run) {
        return run.icon && run.text == "search" && run.box.y > Scene::titlebar;
    });
    REQUIRE(filter != sorted.end());
    scene.click(*filter);
    const auto filtered = scene.type("  mIRA   sONG ");
    CHECK(drew(filtered, "Song 14"));
    CHECK(drew(filtered, "Song 28"));
    CHECK_FALSE(drew(filtered, "Song 31"));
    const auto narrow = scene.type("1");
    CHECK(drew(narrow, "Song 14"));
    CHECK_FALSE(drew(narrow, "Song 28"));
    scene.key(XKB_KEY_BackSpace);
    scene.key(XKB_KEY_Down);
    const auto list = browser.route().list;
    REQUIRE(list);
    REQUIRE(browser.selection().selected >= 0);
    CHECK(list->tracks.at(browser.selection().selected).title == "Song 14");
    scene.key(XKB_KEY_Down);
    REQUIRE(browser.selection().selected >= 0);
    CHECK(list->tracks.at(browser.selection().selected).title == "Song 28");
    const auto *play = scene.find("Play all");
    REQUIRE(play);
    scene.click(*play);
    const auto &queue = scene.shell.playback.queue();
    REQUIRE(queue.size() == 2);
    CHECK(queue.front().title == "Song 14");
    CHECK(queue.back().title == "Song 28");

    // Same ID, same duration, same allocation. The replacement no longer satisfies the query.
    browser.dislike_daily(list, list->tracks[3]);
    scene.draw();
    scene.key(XKB_KEY_a, wl::mod_ctrl);
    CHECK(browser.selection().chosen.size() == 1);
    CHECK(browser.selection().contains(list->tracks[17]));
}

TEST_CASE("search history popover, listening stats page, offline pinning UI, and resident local library render cleanly") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;

    // 1. Search history & suggestions popover with keyboard navigation and item removal.
    scene.shell.browser.query = "Night Train";
    scene.shell.browser.search();
    scene.shell.browser.query = "Slow Radio";
    scene.shell.browser.search();
    scene.shell.browser.query.clear();
    scene.ui.focus = scene.ui.id("search");
    const auto pop = scene.draw();
    CHECK(drew(pop, "Recent searches"));
    CHECK(drew(pop, "Slow Radio"));
    CHECK(drew(pop, "Night Train"));

    // Down arrow twice selects "Night Train"; Enter submits it and closes the popover.
    scene.key(XKB_KEY_Down);
    scene.key(XKB_KEY_Down);
    const auto submitted = scene.key(XKB_KEY_Return);
    CHECK(scene.shell.browser.route().page == Page::search);
    CHECK(scene.shell.browser.searched() == "Night Train");
    CHECK_FALSE(drew(submitted, "Recent searches"));

    // Two-frame press+release click on Clear inside the popover keeps focus across press and clears history.
    scene.shell.browser.query.clear();
    scene.ui.focus = scene.ui.id("search");
    scene.draw();
    const auto *clear_hist = scene.find("Clear");
    REQUIRE(clear_hist != nullptr);
    const float cx = clear_hist->box.x + clear_hist->box.w / 2, cy = clear_hist->box.y + clear_hist->box.h / 2;
    scene.button(cx, cy, true);
    CHECK(scene.ui.focus == scene.ui.id("search"));
    scene.button(cx, cy, false);
    CHECK(scene.shell.browser.suggestions().empty());

    // 2. Listening stats page: single-platform shows Time of day; multi-platform adds By platform.
    REQUIRE(scene.shell.env.store != nullptr);
    Track t1 = test::Service::song(0);
    t1.artist_id = "art-1";
    scene.shell.env.store->record_listen(t1, 210, true);
    scene.shell.browser.open(Page::stats);
    const auto single_stats = scene.draw();
    CHECK(drew(single_stats, "Listening stats"));
    CHECK(drew(single_stats, "Artists"));
    CHECK(drew(single_stats, "Time of day"));
    CHECK_FALSE(drew(single_stats, "By platform"));

    // Pointing at an hour, or at a quarter's name, reads it out in place of the peak.
    const auto *dawn = scene.find("Dawn"), *night = scene.find("Night");
    REQUIRE(dawn != nullptr);
    REQUIRE(night != nullptr);
    const float dawn_x = dawn->box.x + 2, gap_x = night->box.x - 10, name_y = dawn->box.y + dawn->box.h / 2;
    scene.point(dawn_x, name_y - 24);
    CHECK(drew(scene.draw(), "00:00-01:00"));
    scene.point(gap_x, name_y - 24);
    CHECK(std::ranges::any_of(scene.draw(), [](const auto &run) {
        return run.text.starts_with("Peak ");
    }));
    scene.point(dawn_x, name_y);
    CHECK(std::ranges::count(scene.draw(), std::string_view("Dawn"), &ui::Painter::Run::text) == 2);
    scene.point(1, 1);

    Track t2 = test::Service::song(1);
    t2.source = Source::qq;
    scene.shell.env.store->record_listen(t2, 180, true);
    const auto stats_runs = scene.draw();
    CHECK(drew(stats_runs, "Listening stats"));
    CHECK(drew(stats_runs, "Listening time"));
    CHECK(drew(stats_runs, "By platform"));
    CHECK(drew(stats_runs, "Top artists"));
    CHECK(drew(stats_runs, "Most played"));
    CHECK(drew(stats_runs, "Night Train"));
    CHECK_FALSE(scene.ui.animating());

    // Old plays on two no-longer-connected servers share a song ID. All time includes both, even beyond four sources.
    scene.shell.env.store->record_listen({.id = "42", .title = "Past", .source = Source::local}, 150, true, 100);
    scene.shell.env.store->record_listen({.id = "42", .title = "Past", .source = Source::subsonic, .instance = "home"}, 120, true, 200);
    scene.shell.env.store->record_listen({.id = "42", .title = "Past", .source = Source::subsonic, .instance = "work"}, 90, true, 300);
    CHECK_FALSE(drew(scene.draw(), "work"));
    const auto *range_pill = scene.find("7 days");
    REQUIRE(range_pill != nullptr);
    scene.click(*range_pill);
    REQUIRE(scene.ui.menu_open());
    const auto *all_time = scene.find("All time");
    REQUIRE(all_time != nullptr);
    const auto all_stats = scene.click(*all_time);
    const auto list = std::ranges::find(all_stats, std::string_view("Most played"), &ui::Painter::Run::text);
    REQUIRE(list != all_stats.end());
    const std::span summary{all_stats.begin(), list};
    CHECK(drew(summary, "home"));
    CHECK(drew(summary, "work"));

    // Compact width renders the stacked layout cleanly too.
    const auto narrow_settled = scene.draw(640, 820);
    CHECK(drew(narrow_settled, "Listening stats"));
    CHECK(drew(narrow_settled, "By platform"));
    CHECK(drew(narrow_settled, "Most played"));
    scene.draw(1180, 760);

    // 3. Offline caching: cache an album from its header button and inspect Offline songs page.
    scene.shell.browser.open(Card{.kind = CardKind::album, .source = Source::netease, .id = "alb-1", .title = "Harbour Tapes"});
    scene.draw();
    const auto *pin_icon = scene.find("pin", true);
    REQUIRE(pin_icon != nullptr);
    // Find the header pin button (in page area x > 220, not sidebar pin icon).
    const ui::Painter::Run *header_pin = nullptr;
    for (const auto &run : scene.painter.runs()) {
        if (run.icon && run.text == "pin" && run.box.x > 220.f) {
            header_pin = &run;
            break;
        }
    }
    REQUIRE(header_pin != nullptr);
    scene.click(*header_pin);
    CHECK(scene.shell.pins.count() == 2);

    scene.shell.browser.open(Page::pinned);
    const auto pinned_runs = scene.draw();
    CHECK(drew(pinned_runs, "Offline songs"));
    CHECK(drew(pinned_runs, "Night Train"));

    // 4. Resident Local library does not appear in AccountDialog, and the header action clears the modal close button.
    local::LocalLibrary local_lib(scene.shell.env.loop);
    scene.shell.env.local = &local_lib;
    scene.shell.accounts.on_upsert_subsonic = [](Config::SubsonicServer) -> Result<std::string> {
        return std::string("sub");
    };
    scene.shell.account.open(scene.ui);
    const auto acct_runs = scene.draw();
    const auto *add_subsonic = scene.find("Add Subsonic");
    const auto *acct_sub = scene.find("Sign in to each platform to see its music");
    const auto close_it = std::ranges::find_if(std::views::reverse(acct_runs), [](const ui::Painter::Run &run) {
        return run.icon && run.text == "x";
    });
    REQUIRE(add_subsonic != nullptr);
    REQUIRE(acct_sub != nullptr);
    REQUIRE(close_it != std::views::reverse(acct_runs).end());
    CHECK_FALSE(drew(std::span(acct_runs).subspan(static_cast<size_t>(acct_sub - acct_runs.data())), "Local library"));
    CHECK_FALSE(acct_sub->cut);
    CHECK(add_subsonic->box.right() < close_it->box.x);
    const auto subsonic_form = scene.click(add_subsonic->box.right() - 2, add_subsonic->box.y + add_subsonic->box.h / 2);
    CHECK(scene.ui.modal_open());
    CHECK(drew(subsonic_form, "Add Subsonic server"));
    scene.ui.close_modal();
    scene.draw();
    scene.shell.env.local = nullptr;
}

TEST_CASE("share URL redirect, search source switcher, alternatives modal, and multi-artist navigation") {
    gfx::select_driver(GpuChoice::integrated);
    // Register a second platform (QQ Music) on the live registry (outlives Scene).
    test::Service qq;
    qq.on_search = [](std::string q, SearchKind kind, int, int) -> Task<Result<Batch>> {
        if (kind == SearchKind::tracks) {
            Track t{.id = "qq-1", .title = "Night Train", .artist = "Mira Chen", .album = "Tapes", .duration = 200, .source = Source::qq};
            co_return Batch{.tracks = {std::move(t)}, .total = 1};
        }
        co_return Batch{.cards = {{.kind = CardKind::album, .source = Source::qq, .id = "qq-alb-1", .title = "QQ Album " + q}}, .total = 1};
    };
    qq.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "http://127.0.0.1:1/qq.flac", .level = "lossless", .trial = false};
    };
    Scene scene;
    scene.shell.env.providers.add(Source::qq, qq);

    // 1. Pasting a share URL into the top search box shows a direct link action in the popover and opens without polluting history.
    scene.shell.browser.query = "https://music.163.com/album?id=alb-url-1";
    scene.ui.focus = scene.ui.id("search");
    const auto url_pop = scene.draw();
    CHECK(drew(url_pop, "Open NetEase Music link"));
    scene.key(XKB_KEY_Return);
    CHECK(scene.shell.browser.route().page == Page::album);
    CHECK(scene.shell.browser.route().card.id == "alb-url-1");
    CHECK(scene.shell.browser.query.empty());
    CHECK(scene.shell.env.store->search_history().empty());

    // Song share URL fetches track_detail and plays it.
    std::string opened_song_id;
    scene.service.on_track_detail = [&](std::string id) -> Task<Result<Track>> {
        opened_song_id = id;
        Track t = test::Service::song(0);
        t.id = id;
        t.artists = {{"art-1", "Mira Chen"}, {"art-2", "YOASOBI"}};
        t.artist = "Mira Chen / YOASOBI";
        t.artist_id = "art-1";
        co_return t;
    };
    REQUIRE(scene.shell.open_uri("https://music.163.com/#/song?id=424242"));
    CHECK(opened_song_id == "424242");
    REQUIRE(scene.shell.playback.current() != nullptr);
    CHECK(scene.shell.playback.current()->id == "424242");

    // 2. Multi-artist navigation on Stage opens a collaborator menu when clicking the artist line.
    scene.shell.stage.show(true);
    scene.draw();
    scene.draw();
    const auto *artist_run = scene.find("Mira Chen / YOASOBI");
    REQUIRE(artist_run != nullptr);
    const auto artist_menu = scene.click(*artist_run);
    CHECK(drew(artist_menu, "Mira Chen"));
    CHECK(drew(artist_menu, "YOASOBI"));
    const auto *second_artist = scene.find("YOASOBI");
    REQUIRE(second_artist != nullptr);
    scene.click(*second_artist);
    CHECK(scene.shell.browser.route().page == Page::artist);
    CHECK(scene.shell.browser.route().card.id == "art-2");

    // 3. Lightweight header platform switcher + pure single-platform rows + "Find on other platforms" modal.
    scene.service.on_search = [](std::string q, SearchKind kind, int, int) -> Task<Result<Batch>> {
        if (kind == SearchKind::tracks) {
            Track t = test::Service::song(0);
            t.id = "ncm-s1";
            t.artist = "Mira Chen / YOASOBI";
            t.artist_id = "art-1";
            t.artists = {{"art-1", "Mira Chen"}, {"art-2", "YOASOBI"}};
            co_return Batch{.tracks = {std::move(t)}, .total = 1};
        }
        co_return Batch{.cards = {{.kind = CardKind::album, .source = Source::netease, .id = "ncm-alb-1", .title = "NCM Album " + q}}, .total = 1};
    };
    scene.shell.browser.query = "Night Train";
    scene.shell.browser.search();
    const auto search_runs = scene.draw();
    auto drew_in_list = [](std::span<const ui::Painter::Run> runs, std::string_view text) {
        return std::ranges::any_of(runs, [&](const ui::Painter::Run &run) {
            return !run.icon && run.text == text && run.box.x > 260.f && run.box.y > 160.f && run.box.y < 600.f;
        });
    };
    CHECK(drew_in_list(search_runs, "Mira Chen / YOASOBI"));

    auto pick_search_source = [&](std::string_view current_short, std::string_view target_name) {
        const ui::Painter::Run *chip = nullptr;
        for (const auto &run : scene.painter.runs()) {
            if (!run.icon && run.text == current_short && run.box.y > Scene::titlebar && run.box.y < 140.f) {
                chip = &run;
                break;
            }
        }
        REQUIRE(chip != nullptr);
        scene.click(*chip);
        REQUIRE(scene.ui.menu_open());
        const auto *item = scene.find(target_name);
        REQUIRE(item != nullptr);
        return scene.click(*item);
    };

    const auto qq_runs = pick_search_source("NetEase", "QQ Music");
    CHECK(scene.shell.browser.search_source().source == Source::qq);
    CHECK(scene.shell.browser.active() == Source::netease);
    CHECK_FALSE(drew_in_list(qq_runs, "Mira Chen / YOASOBI"));
    CHECK(drew_in_list(qq_runs, "Mira Chen"));

    const auto restored_runs = pick_search_source("QQ Music", "NetEase Music");
    CHECK(scene.shell.browser.search_source().source == Source::netease);
    CHECK(drew_in_list(restored_runs, "Mira Chen / YOASOBI"));

    // Right-clicking a multi-artist track row shows compact "View artist" (which opens a collaborator picker) and "Find on other platforms".
    const ui::Painter::Run *row = nullptr;
    for (const auto &run : restored_runs) {
        if (!run.icon && run.text == "Night Train" && run.box.x > 260.f && run.box.y > 160.f && run.box.y < 600.f) {
            row = &run;
            break;
        }
    }
    REQUIRE(row != nullptr);
    const float row_x = row->box.x + 12, row_y = row->box.y + 8;
    const auto tmenu = scene.click(row_x, row_y, 1180, 760, BTN_RIGHT);
    CHECK(drew(tmenu, "View artist"));
    CHECK(drew(tmenu, "Find on other platforms"));

    // Clicking "View artist" opens the collaborator picker.
    const auto *view_art = scene.find("View artist");
    REQUIRE(view_art != nullptr);
    const auto collab_menu = scene.click(*view_art);
    CHECK(drew(collab_menu, "Mira Chen"));
    CHECK(drew(collab_menu, "YOASOBI"));
    scene.key(XKB_KEY_Escape);
    scene.draw();

    // Re-open menu and launch "Find on other platforms" modal; clicking a playable platform row plays it directly.
    scene.click(row_x, row_y, 1180, 760, BTN_RIGHT);
    const auto *find_alt = scene.find("Find on other platforms");
    REQUIRE(find_alt != nullptr);
    const auto alt_modal = scene.click(*find_alt);
    CHECK(drew(alt_modal, "Find on other platforms"));
    CHECK(drew(alt_modal, "QQ Music"));
    CHECK(drew(alt_modal, "Lossless"));
    const ui::Painter::Run *qq_row = nullptr;
    for (size_t ri = alt_modal.size(); ri > 0; --ri) {
        const auto &run = alt_modal[ri - 1];
        if (!run.icon && run.text == "QQ Music" && run.box.x > 300.f) {
            qq_row = &run;
            break;
        }
    }
    REQUIRE(qq_row != nullptr);
    scene.click(*qq_row);
    CHECK_FALSE(scene.ui.modal_open());
    REQUIRE(scene.shell.playback.current() != nullptr);
    CHECK(scene.shell.playback.current()->id == "qq-1");
    scene.draw();

    // Narrow viewport keeps the search platform switcher reachable without clipping.
    const auto narrow_search = scene.draw(720, 600);
    CHECK(drew(narrow_search, "NetEase"));
}

TEST_CASE("first-click playlist entry dissolves skeletons without blank flash or cover reload flicker") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.motion = 1.0});
    // Seed a 128px cover for the playlist card (as already visible on the grid before clicking).
    gfx::Image img128{.w = 128, .h = 128, .px = std::vector<uint8_t>(128 * 128 * 4, 200)};
    const std::string card_cover = "https://cdn.example/pl-small.jpg";
    const std::string detail_cover = "https://cdn.example/pl-detail-large.jpg";
    scene.shell.images.put(card_cover, 128, img128);

    // Block playlist fetch behind a gate so we observe the exact loading -> loaded transition frame.
    test::Gate gate;
    scene.service.on_playlist = [&](Card card) -> Task<Result<PlaylistInfo>> {
        co_await gate;
        co_return PlaylistInfo{
            .title = card.title,
            .cover = detail_cover,
            .creator = "Curator",
            .count = 3,
            .tracks = {test::Service::song(0), test::Service::song(1), test::Service::song(2)},
        };
    };

    const Card pl{.kind = CardKind::playlist, .source = Source::netease, .id = "pl-first-click", .title = "Midnight Mix", .cover = card_cover};
    scene.shell.browser.open_card(pl, 260, 180, 160, 160, false);

    // Loading frame: header cover uses ready card_cover and skeleton rows fill the body.
    scene.draw_dt(1180, 760, 0.4);
    auto is_hero_cover = [](const gfx::Prim &pr) {
        return static_cast<gfx::Kind>(pr.info[0]) == gfx::Kind::image && pr.rect[0] >= 220.f && pr.rect[1] <= 240.f && pr.rect[2] >= 100.f && pr.rect[3] >= 100.f &&
               pr.color[3] > 0.5f;
    };
    CHECK(std::ranges::any_of(scene.painter.prims(), is_hero_cover));

    // Release the network response: route.card.cover switches to uncached detail_cover and tracks arrive.
    gate.release();
    scene.flush_deferred();
    REQUIRE(scene.shell.browser.route().card.cover == detail_cover);

    // Immediately after arrival (dt = 0.001s):
    // 1. Cover must NOT flash back to an empty skeleton while detail_cover is uncached — previous ready cover stays drawn.
    // 2. Body must NOT flash blank white while rows cascade from alpha=0 — cross-dissolving skeletons remain drawn underneath.
    scene.draw_dt(1180, 760, 0.001);
    const auto arrival_prims = scene.painter.prims();
    CHECK(std::ranges::any_of(arrival_prims, is_hero_cover));

    // Count visible skeleton rects inside the main track-list body (right of sidebar, below header, above player bar).
    const size_t body_rects_on_arrival = static_cast<size_t>(std::ranges::count_if(arrival_prims, [](const gfx::Prim &pr) {
        return static_cast<gfx::Kind>(pr.info[0]) == gfx::Kind::rect && pr.rect[0] >= 240.f && pr.rect[1] >= 280.f && pr.rect[1] <= 640.f && pr.color[3] > 0.02f;
    }));
    CHECK(body_rects_on_arrival >= 10);

    // After the dissolve completes (0.5s later), the real track titles are visible at full opacity.
    const auto settled_runs = scene.draw_dt(1180, 760, 0.5);
    CHECK(drew(settled_runs, "Night Train"));
}

TEST_CASE("liked songs cover falls back past failed URLs, updates profile card, and survives playlist refresh") {
    gfx::select_driver(GpuChoice::integrated);
    test::Server server([](std::string_view req) -> std::string {
        if (req.empty() || static_cast<unsigned char>(req[0]) == 0x16) {
            return {};
        }
        return "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    });
    Scene scene;
    const std::string broken_cover = server.url() + "/missing-liked.jpg";
    const std::string broken_track = server.url() + "/missing-track.jpg";
    const std::string track_cover = "https://cdn.example/liked-fallback.jpg";
    gfx::Image fallback_img{.w = 128, .h = 128, .px = std::vector<uint8_t>(128 * 128 * 4, 210)};
    scene.shell.images.put(track_cover, 256, fallback_img);
    scene.shell.images.put(track_cover, 128, fallback_img);

    auto is_hero_cover = [](const gfx::Prim &pr) {
        return static_cast<gfx::Kind>(pr.info[0]) == gfx::Kind::image && pr.rect[0] >= 220.f && pr.rect[1] <= 240.f && pr.rect[2] >= 100.f && pr.rect[3] >= 100.f &&
               pr.color[3] > 0.5f;
    };
    auto is_hero_built_in = [](const gfx::Prim &pr) {
        return static_cast<gfx::Kind>(pr.info[0]) == gfx::Kind::rect && (pr.info[2] & gfx::flag_gradient) != 0 && pr.rect[0] >= 220.f && pr.rect[1] <= 240.f &&
               pr.rect[2] >= 100.f && pr.rect[2] <= 200.f && pr.rect[3] >= 100.f && pr.rect[3] <= 200.f;
    };

    Track no_cover = test::Service::song(0);
    no_cover.cover.clear();
    Track with_cover = test::Service::song(1);
    with_cover.cover = track_cover;

    // 1. A failed playlist cover falls back past an empty first track to the next working track cover.
    scene.service.on_playlist = [&](Card) -> Task<Result<PlaylistInfo>> {
        co_return PlaylistInfo{.title = "Liked", .cover = broken_cover, .count = 2, .tracks = {no_cover, with_cover}};
    };
    scene.shell.browser.open(Page::liked);
    scene.draw(1180, 760);
    REQUIRE(scene.wait_until([&] {
        return scene.shell.images.get(broken_cover, 256).failed;
    }));
    scene.draw(1180, 760);
    CHECK(std::ranges::any_of(scene.painter.prims(), is_hero_cover));

    // 2. When every candidate URL fails, Page::liked falls back to the built-in heart artwork instead of a blank box.
    Track dead_track = test::Service::song(2);
    dead_track.cover = broken_track;
    scene.service.on_playlist = [&](Card) -> Task<Result<PlaylistInfo>> {
        co_return PlaylistInfo{.title = "Liked", .cover = broken_track, .count = 1, .tracks = {dead_track}};
    };
    scene.shell.library.shelf(Source::netease).liked.cover.clear();
    scene.shell.browser.reload_list();
    scene.draw(1180, 760);
    REQUIRE(scene.wait_until([&] {
        return scene.shell.images.get(broken_track, 256).failed;
    }));
    scene.draw(1180, 760);
    CHECK_FALSE(std::ranges::any_of(scene.painter.prims(), is_hero_cover));
    CHECK(std::ranges::any_of(scene.painter.prims(), is_hero_built_in));

    // 3. Empty playlist cover backfills shelf().liked.cover from tracks, survives library refresh, and refreshes Own Profile.
    auto is_card_image = [](const gfx::Prim &pr) {
        return static_cast<gfx::Kind>(pr.info[0]) == gfx::Kind::image && pr.rect[0] >= 220.f && pr.rect[1] >= 150.f && pr.rect[2] >= 100.f && pr.rect[3] >= 100.f &&
               pr.color[3] > 0.5f;
    };
    scene.shell.library.shelf(Source::netease).liked.cover.clear();
    scene.shell.browser.open_own_profile();
    REQUIRE(scene.shell.browser.route().profile != nullptr);
    scene.shell.social.show(scene.shell.browser.route().profile, Social::Section::playlists);
    scene.draw(1180, 760);
    scene.draw(1180, 760);
    CHECK_FALSE(std::ranges::any_of(scene.painter.prims(), is_card_image));

    scene.service.on_playlist = [&](Card) -> Task<Result<PlaylistInfo>> {
        co_return PlaylistInfo{.title = "Liked", .cover = "", .count = 2, .tracks = {no_cover, with_cover}};
    };
    scene.shell.browser.open(Page::liked);
    scene.shell.browser.reload_list();
    scene.draw(1180, 760);
    CHECK(scene.shell.library.shelf(Source::netease).liked.cover == track_cover);

    // Re-running library load (user_playlists returns empty liked cover) must preserve the backfilled liked cover.
    spawn(scene.shell.library.load(Source::netease));
    scene.flush_deferred();
    CHECK(scene.shell.library.shelf(Source::netease).liked.cover == track_cover);

    scene.shell.browser.open_own_profile();
    scene.draw(1180, 760);
    scene.draw(1180, 760);
    CHECK(std::ranges::any_of(scene.painter.prims(), is_card_image));
}

TEST_CASE("multi-section artist bio renders every section without underflow or out-of-bounds reads") {
    gfx::select_driver(GpuChoice::integrated);
    struct BioService : test::Service {
        Task<Result<std::vector<std::pair<std::string, std::string>>>> artist_intro(std::string) override {
            co_return std::vector<std::pair<std::string, std::string>>{
                {"Early career", "First line of biography.\nSecond line of biography.\nThird line of biography."},
                {"Discography", "Short closing note."},
            };
        }
    } bio;
    bio.capabilities.artist_intro = true;

    Scene scene;
    scene.shell.env.providers.add({.source = Source::subsonic, .instance = "bio", .provider = &bio});
    scene.shell.browser.open(Card{.kind = CardKind::artist, .source = Source::subsonic, .instance = "bio", .id = "art-bio", .title = "Bio Artist"});
    scene.draw();
    const auto *about_tab = scene.find("About");
    REQUIRE(about_tab != nullptr);
    const auto runs = scene.click(*about_tab);
    CHECK(drew(runs, "Early career"));
    CHECK(drew(runs, "First line of biography."));
    CHECK(drew(runs, "Third line of biography."));
    CHECK(drew(runs, "Discography"));
    CHECK(drew(runs, "Short closing note."));
}

TEST_CASE("unliking on sorted liked page with same-frame Ctrl+A does not read stale track indices out of bounds") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.queue = {test::Service::song(1)}, .current = 0});
    scene.shell.library.toggle_like(test::Service::song(0));
    scene.shell.browser.open(Page::liked);
    scene.draw();
    scene.draw();
    REQUIRE(scene.shell.browser.route().list != nullptr);
    const size_t initial_count = scene.shell.browser.route().list->tracks.size();
    REQUIRE(initial_count >= 3);

    // Sort by Title so Tracks::prepare() populates view_order_ (projected TrackView).
    const auto *title_hdr = scene.find("Title");
    REQUIRE(title_hdr != nullptr);
    scene.click(*title_hdr);

    // 1. Unlike via bottom player-bar heart (runs in Stage::art after Tracks::list) + Ctrl+A in the same frame.
    const ui::Painter::Run *bar_heart = nullptr;
    for (const auto &run : scene.painter.runs()) {
        if (run.icon && run.text == "heart-fill" && run.box.y > 680.f) {
            bar_heart = &run;
            break;
        }
    }
    REQUIRE(bar_heart != nullptr);
    {
        const float hx = bar_heart->box.x + bar_heart->box.w * 0.5f;
        const float hy = bar_heart->box.y + bar_heart->box.h * 0.5f;
        ui::FrameInput in{.x = hx, .y = hy, .inside = true, .mods = wl::mod_ctrl};
        in.actions = {{.x = hx, .y = hy, .button = BTN_LEFT, .press = true}, {.x = hx, .y = hy, .button = BTN_LEFT, .press = false}};
        in.keys = {{.keysym = XKB_KEY_a, .mods = wl::mod_ctrl, .pressed = true}};
        scene.step(1180, 760, std::move(in), 1.0);
    }
    CHECK(scene.shell.browser.route().list->tracks.size() == initial_count - 1);
    scene.draw();

    // 2. Unlike via a row heart + Ctrl+A in the same frame.
    const ui::Painter::Run *row_heart = nullptr;
    for (const auto &run : scene.painter.runs()) {
        if (run.icon && run.text == "heart-fill" && run.box.x > 800.f && run.box.y > 220.f && run.box.y < 640.f) {
            row_heart = &run;
            break;
        }
    }
    REQUIRE(row_heart != nullptr);
    {
        const float hx = row_heart->box.x + row_heart->box.w * 0.5f;
        const float hy = row_heart->box.y + row_heart->box.h * 0.5f;
        ui::FrameInput in{.x = hx, .y = hy, .inside = true, .mods = wl::mod_ctrl};
        in.actions = {{.x = hx, .y = hy, .button = BTN_LEFT, .press = true}, {.x = hx, .y = hy, .button = BTN_LEFT, .press = false}};
        in.keys = {{.keysym = XKB_KEY_a, .mods = wl::mod_ctrl, .pressed = true}};
        scene.step(1180, 760, std::move(in), 1.0);
    }
    CHECK(scene.shell.browser.route().list->tracks.size() == initial_count - 2);

    // On the next frame, Ctrl+A cleanly selects all remaining tracks.
    scene.draw();
    scene.key(XKB_KEY_a, wl::mod_ctrl);
    CHECK(scene.shell.browser.selection().chosen.size() == initial_count - 2);
}

TEST_CASE("subsonic own profile overview preserves server instance for playlists shelf") {
    gfx::select_driver(GpuChoice::integrated);
    test::Service server;
    Scene scene;
    const SourceKey sk{Source::subsonic, "work"};
    scene.shell.env.providers.add({.source = Source::subsonic, .instance = "work", .provider = &server});
    spawn(scene.shell.library.load(sk));
    REQUIRE(scene.shell.browser.open_own_profile(sk));
    scene.draw();
    const auto overview = scene.draw();
    CHECK(drew(overview, "Mixtape 1"));
}

TEST_CASE("search_page rebinds source and tab state in the same frame after inline switches") {
    gfx::select_driver(GpuChoice::integrated);
    bool nas_fail = false;
    test::Service nas;
    nas.capabilities.search = {true, true, true, false, false};
    nas.on_search = [&](std::string, SearchKind kind, int, int) -> Task<Result<Batch>> {
        if (nas_fail) {
            co_return std::unexpected("offline");
        }
        if (kind == SearchKind::tracks) {
            Track t = test::Service::song(0);
            t.source = Source::subsonic;
            t.instance = "nas";
            t.id = "nas-1";
            t.title = "NAS Track";
            co_return Batch{.tracks = {std::move(t)}, .total = 1};
        }
        co_return Batch{};
    };

    Scene scene;
    scene.service.on_search = [](std::string, SearchKind kind, int, int) -> Task<Result<Batch>> {
        if (kind == SearchKind::tracks) {
            Batch out{.total = 30};
            for (int i = 0; i < 30; ++i) {
                Track t = test::Service::song(i);
                t.id = std::format("tr-{}", i);
                t.title = std::format("Track {}", i);
                out.tracks.push_back(std::move(t));
            }
            co_return out;
        }
        if (kind == SearchKind::albums) {
            co_return Batch{.cards = {Card{.kind = CardKind::album, .id = "alb-1", .title = "Album One"}}, .total = 1};
        }
        if (kind == SearchKind::users) {
            co_return Batch{.cards = {Card{.kind = CardKind::user, .id = "u-1", .title = "NetEase User"}}, .total = 1};
        }
        co_return Batch{};
    };
    scene.shell.env.providers.add({.source = Source::subsonic, .instance = "nas", .name = "Home NAS", .short_name = "NAS", .provider = &nas});

    auto click_once = [&](const ui::Painter::Run &run) {
        const float x = run.box.x + run.box.w * 0.5f;
        const float y = run.box.y + run.box.h * 0.5f;
        ui::FrameInput in{.x = x, .y = y, .inside = true};
        in.actions = {{.x = x, .y = y, .button = BTN_LEFT, .press = true}, {.x = x, .y = y, .button = BTN_LEFT, .press = false}};
        return scene.step(1180, 760, std::move(in), 1.0);
    };

    scene.shell.browser.query = "night";
    scene.shell.browser.search();
    const auto initial = scene.draw();
    REQUIRE(drew(initial, "Track 0"));

    // Scroll Tracks down so Track 0 leaves the viewport.
    for (int i = 0; i < 6; ++i) {
        scene.wheel(600, 420, 120.f, 1180, 760, 0.05);
    }
    scene.point(0, 0);
    const auto scrolled = scene.draw();
    REQUIRE_FALSE(drew(scrolled, "Track 0"));

    // 1. Clicking Albums rebinds scroll & shown on the click frame itself without clamping Tracks' saved scroll to 0.
    const auto *albums_tab = scene.find("Albums");
    REQUIRE(albums_tab != nullptr);
    const auto album_click = click_once(*albums_tab);
    CHECK(scene.shell.browser.search_tab() == 1);
    CHECK(drew(album_click, "1 albums found"));
    CHECK_FALSE(drew(album_click, "30 songs found"));
    CHECK(drew(album_click, "Album One"));

    const auto *tracks_tab = scene.find("Tracks");
    REQUIRE(tracks_tab != nullptr);
    const auto back_tracks = scene.click(*tracks_tab);
    CHECK(scene.shell.browser.search_tab() == 0);
    CHECK_FALSE(drew(back_tracks, "Track 0"));

    // 2. Switching from NetEase Users tab to NAS via the source dropdown re-resolves source, tab_enabled, and shown.
    const auto *users_tab = scene.find("Users");
    REQUIRE(users_tab != nullptr);
    const auto users_view = scene.click(*users_tab);
    REQUIRE(scene.shell.browser.search_tab() == 4);
    REQUIRE(drew(users_view, "NetEase User"));

    auto pick_nas = [&] {
        const ui::Painter::Run *chip = nullptr;
        for (const auto &run : scene.painter.runs()) {
            if (!run.icon && run.text == "NetEase" && run.box.y > Scene::titlebar && run.box.y < 140.f) {
                chip = &run;
                break;
            }
        }
        REQUIRE(chip != nullptr);
        scene.click(*chip);
        REQUIRE(scene.ui.menu_open());
        const auto *nas_item = scene.find("Home NAS");
        REQUIRE(nas_item != nullptr);
        return scene.click(*nas_item);
    };

    const auto nas_click = pick_nas();
    CHECK(scene.shell.browser.search_source() == SourceKey{Source::subsonic, "nas"});
    CHECK(scene.shell.browser.search_tab() == 0);
    CHECK(drew(nas_click, "1 songs found"));
    CHECK(drew(nas_click, "NAS Track"));
    CHECK_FALSE(drew(nas_click, "NetEase User"));
    CHECK(std::ranges::none_of(nas_click, [](const ui::Painter::Run &run) {
        return !run.icon && run.text == "Playlists" && run.box.x >= 220.f;
    }));
    CHECK_FALSE(drew(nas_click, "Users"));

    // 3. Error subtitle names the newly switched source immediately after switching.
    nas_fail = true;
    scene.shell.browser.search_on(Source::netease, "err");
    scene.draw();
    const auto err_click = pick_nas();
    CHECK(drew(err_click, "Could not search NAS"));
    CHECK_FALSE(drew(err_click, "Could not search NetEase"));
}

TEST_CASE("local_page albums toolbar switches grouping and date-sectioned sort cleanly") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    Store local_store(":memory:");
    const std::array seed{
        Store::LocalTrackCache{
            .track = {.id = "/music/OST/01.flac",
                      .title = "Track One",
                      .artist = "Singer A",
                      .album = "Shared OST",
                      .artist_id = "local_artist:Singer A",
                      .duration = 180,
                      .source = Source::local},
            .stamp = {100, 1000},
            .meta = {.date = "2025-04-01", .track_no = 1},
        },
        Store::LocalTrackCache{
            .track = {.id = "/music/OST/02.flac",
                      .title = "Track Two",
                      .artist = "Singer B",
                      .album = "Shared OST",
                      .artist_id = "local_artist:Singer B",
                      .duration = 200,
                      .source = Source::local},
            .stamp = {100, 1000},
            .meta = {.date = "2025-04-01", .track_no = 2},
        },
        Store::LocalTrackCache{
            .track = {.id = "/music/Classic/01.flac",
                      .title = "Old Song",
                      .artist = "Solo",
                      .album = "Old Album",
                      .artist_id = "local_artist:Solo",
                      .duration = 210,
                      .source = Source::local},
            .stamp = {90, 1000},
            .meta = {.date = "2023", .track_no = 1},
        },
        Store::LocalTrackCache{
            .track = {.id = "/music/LooseFolder/01.flac", .title = "Loose Song", .duration = 150, .source = Source::local},
            .stamp = {200, 1000},
            .meta = {},
        },
    };
    REQUIRE(local_store.update_local_tracks(seed, {}));

    local::LocalLibrary local_lib(scene.shell.env.loop, &local_store);
    local_lib.on_change = [&] {
        scene.shell.browser.on_local_changed();
    };
    scene.shell.env.local = &local_lib;

    scene.shell.browser.open(Page::local);
    scene.draw();
    const auto *albums_tab = scene.find("Albums");
    REQUIRE(albums_tab != nullptr);
    const auto initial = scene.click(*albums_tab);
    CHECK(drew(initial, "By tag"));
    CHECK(drew(initial, "Title"));
    CHECK(drew(initial, "Shared OST"));
    CHECK(drew(initial, "Old Album"));
    CHECK_FALSE(drew(initial, "LooseFolder"));

    // Toolbar selectors do not overlap at standard or narrow widths.
    const auto *group_btn = scene.find("By tag");
    const auto *sort_btn = scene.find("Title");
    REQUIRE(group_btn != nullptr);
    REQUIRE(sort_btn != nullptr);
    CHECK_FALSE(overlaps(group_btn->box, sort_btn->box));

    // Switch grouping to By folder via popup menu.
    scene.click(*group_btn);
    REQUIRE(scene.ui.menu_open());
    const auto *by_folder = scene.find("By folder");
    REQUIRE(by_folder != nullptr);
    const auto folder_runs = scene.click(*by_folder);
    CHECK(local_lib.album_group() == LocalAlbumGroup::folder);
    CHECK(drew(folder_runs, "LooseFolder"));
    CHECK(drew(folder_runs, "OST"));

    // Switch sort to Release date via popup menu -> renders year section headings.
    const auto *sort_again = scene.find("Title");
    REQUIRE(sort_again != nullptr);
    scene.click(*sort_again);
    REQUIRE(scene.ui.menu_open());
    const auto *by_date = scene.find("Release date");
    REQUIRE(by_date != nullptr);
    const auto date_runs = scene.click(*by_date);
    CHECK(local_lib.album_sort() == LocalAlbumSort::date);
    CHECK(drew(date_runs, "2025"));
    CHECK(drew(date_runs, "2023"));
    // Scroll down to reveal the undated section below the initial viewport.
    for (int i = 0; i < 6; ++i) {
        scene.wheel(600, 420, 120.f, 1180, 760, 0.05);
    }
    const auto scrolled_date = scene.draw();
    CHECK(drew(scrolled_date, "Unknown date"));
    // Scroll back to top before testing narrow layout and opening the 2025 album card.
    for (int i = 0; i < 8; ++i) {
        scene.wheel(600, 420, -120.f, 1180, 760, 0.05);
    }
    scene.draw();

    // Narrow viewport keeps both toolbar triggers cleanly separated.
    const auto narrow_runs = scene.draw(520, 760);
    const auto *narrow_g = scene.find("By folder");
    const auto *narrow_s = scene.find("Release date");
    REQUIRE(narrow_g != nullptr);
    REQUIRE(narrow_s != nullptr);
    CHECK_FALSE(overlaps(narrow_g->box, narrow_s->box));
    CHECK(drew(narrow_runs, "2025"));

    // Clicking a card in a date section opens its album detail with release date.
    scene.draw(1180, 760);
    const auto *ost_card = scene.find("OST");
    REQUIRE(ost_card != nullptr);
    const auto detail_runs = scene.click(*ost_card);
    CHECK(scene.shell.browser.route().page == Page::album);
    CHECK(drew(detail_runs, "2025-04-01"));
    CHECK(drew(detail_runs, "Various Artists"));

    scene.shell.env.local = nullptr;
}

TEST_CASE("a delayed share link does not replace a newer playback choice") {
    gfx::select_driver(GpuChoice::integrated);
    test::Scene scene;
    test::Gate details, stream;
    scene.service.on_track_detail = [&](std::string id) -> Task<Result<Track>> {
        co_await details;
        Track track = test::Service::song(0);
        track.id = std::move(id);
        co_return track;
    };
    scene.service.on_stream = [&](Track, Quality) -> Task<Result<Stream>> {
        co_await stream;
        co_return std::unexpected("Stopped");
    };

    scene.shell.playback.play({test::Service::song(1), test::Service::song(2)}, 0);
    REQUIRE(stream.waiting());
    REQUIRE(scene.shell.open_uri("https://music.163.com/#/song?id=late"));
    REQUIRE(details.waiting());
    scene.shell.playback.skip(1);
    REQUIRE(scene.shell.playback.current()->id == "song-2");
    details.release();

    REQUIRE(scene.shell.playback.queue().size() == 2);
    CHECK(scene.shell.playback.current()->id == "song-2");
    scene.shell.playback.stop();
}

TEST_CASE("a delayed local file open does not replace a newer playback choice") {
    gfx::select_driver(GpuChoice::integrated);
    test::TempDir dir;
    const auto file = dir.path / "Late local.flac";
    std::filesystem::copy_file(std::filesystem::path(__FILE__).parent_path() / "data/tone.flac", file);
    test::Scene scene;
    local::LocalLibrary library(scene.g.loop);
    scene.shell.env.local = &library;
    const std::array uris{file.string()};
    REQUIRE(scene.shell.open_uris(uris));
    scene.shell.playback.play({test::Service::song(1), test::Service::song(2)}, 0);
    scene.shell.playback.skip(1);
    REQUIRE(scene.shell.playback.current()->id == "song-2");

    const auto guard = scene.g.loop.after(std::chrono::milliseconds(500), [&] {
        scene.g.loop.quit();
    });
    scene.g.loop.run();
    scene.g.loop.cancel(guard);
    REQUIRE(scene.shell.playback.queue().size() == 2);
    CHECK(scene.shell.playback.current()->id == "song-2");
    scene.shell.playback.stop();
    scene.shell.env.local = nullptr;
}

TEST_CASE("failed local playlist import stays open and reports the write error") {
    gfx::select_driver(GpuChoice::integrated);
    test::TempDir dir;
    Store store(dir.path / "review.db");
    REQUIRE(store.open());
    sqlite3 *db = nullptr;
    REQUIRE(sqlite3_open((dir.path / "review.db").c_str(), &db) == SQLITE_OK);
    REQUIRE(sqlite3_exec(db, "CREATE TRIGGER reject_playlist BEFORE INSERT ON local_playlists BEGIN SELECT RAISE(ABORT, 'rejected'); END;", nullptr, nullptr, nullptr) ==
            SQLITE_OK);
    sqlite3_close(db);

    test::Scene scene;
    scene.shell.env.store = &store;
    scene.shell.dialogs.import_playlist(scene.ui, export_playlist_json("Example", std::array{test::Service::song(1)}), "Example");
    scene.draw();
    scene.draw();
    const auto *submit = scene.find("Import");
    REQUIRE(submit != nullptr);
    scene.click(*submit);
    scene.flush_deferred();
    const auto runs = scene.draw();

    CHECK(store.local_playlists().empty());
    CHECK(scene.ui.modal_open());
    CHECK(drew(runs, "Could not create playlist"));
    CHECK_FALSE(drew(runs, "Imported 1 songs"));
}

TEST_CASE("exporting beyond ninety-nine name collisions preserves existing exports") {
    gfx::select_driver(GpuChoice::integrated);
    test::TempDir dir;
    test::ScopedEnv music_dir("XDG_MUSIC_DIR", dir.path.c_str());
    test::Scene scene;
    const auto base = paths::music_dir();
    std::filesystem::create_directories(base);
    std::ofstream(base / "mix.json") << "original";
    for (int i = 1; i <= 99; ++i) {
        std::ofstream(base / std::format("mix-{}.json", i)) << "original";
    }
    auto actions = scene.shell.dialogs.export_playlist_items(scene.ui, "mix", [] {
        return std::vector{test::Service::song(2)};
    });
    const auto action = std::ranges::find_if(actions, [](const ui::MenuItem &item) {
        return item.label == "Export JSON";
    });
    REQUIRE(action != actions.end());
    action->action();

    std::string previous;
    {
        std::ifstream in(base / "mix-99.json");
        std::getline(in, previous);
    }
    CHECK(previous == "original");
    CHECK(std::filesystem::exists(base / "mix-100.json"));
}
