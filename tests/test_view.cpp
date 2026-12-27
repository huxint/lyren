#include <doctest/doctest.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "app/view/tray_menu.hpp"
#include "async.hpp"
#include "gfx/image.hpp"
#include "http_server.hpp"
#include "scene.hpp"
#include "sys/paths.hpp"
#include "temp_dir.hpp"

using namespace lyren;
using test::Scene;

namespace {
    // What a frame drew, by its words.
    bool drew(std::span<const ui::Painter::Run> runs, std::string_view text) {
        return std::ranges::any_of(runs, [&](const ui::Painter::Run &run) {
            return !run.icon && run.text == text;
        });
    }

    bool overlaps(ui::Rect a, ui::Rect b) {
        return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
    }
} // namespace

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

TEST_CASE("player bar context menu ignores page multi-selection") {
    gfx::select_driver(GpuChoice::integrated);
    Track playing = test::Service::song(4);
    playing.id = "playing-track";
    Scene scene({.queue = {playing}, .current = 0});
    scene.shell.browser.open(Page::daily);
    scene.draw();
    auto &list = scene.shell.browser.route().list;
    REQUIRE(list != nullptr);
    REQUIRE(list->tracks.size() >= 2);
    scene.shell.browser.choose(list->tracks, 0, false);
    scene.shell.browser.choose(list->tracks, 1, false);
    REQUIRE(scene.shell.browser.selection().choosing);
    REQUIRE(scene.shell.browser.selection().chosen.size() == 2);
    scene.draw();

    // Right-click the player bar cover (bottom-left of the window).
    const auto menu = scene.click(40, 760 - 40, 1180, 760, BTN_RIGHT);
    CHECK(drew(menu, "Play"));
    CHECK(drew(menu, "Play next"));
    CHECK(drew(menu, "Copy title and artist"));
    // The page's multi-select bar at the top draws "Play selected", but the player bar popup menu must not.
    CHECK(std::ranges::none_of(menu, [](const ui::Painter::Run &run) {
        return !run.icon && run.text == "Play selected" && run.box.y > 400;
    }));
}

TEST_CASE("player menu keeps the song's server and stays independent of the open local playlist") {
    struct Server : test::Service {
        Task<Result<std::vector<Track>>> similar(std::string id) override {
            co_return std::vector<Track>{{.id = "other", .title = std::format("Related to {}", id), .source = Source::subsonic, .instance = "work"}};
        }
    } server;
    server.capabilities.similar = true;
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.queue = {{.id = "42", .title = "Original", .source = Source::subsonic, .instance = "work"}}, .current = 0});
    scene.shell.env.providers.add({.source = Source::subsonic, .instance = "work", .provider = &server});
    auto &local = scene.shell.local_playlists;
    const auto id = local.create("Mix", std::array{test::Service::song(0)});
    scene.shell.browser.open(*local.card(id));
    scene.draw();
    const auto menu = scene.click(40, 720, 1180, 760, BTN_RIGHT);
    CHECK_FALSE(drew(menu, "Remove from playlist"));
    const auto *similar = scene.find("Similar songs");
    REQUIRE(similar);
    const auto related = scene.click(*similar);
    CHECK(drew(related, "Related to 42"));
    CHECK(scene.shell.browser.active_key().instance == "work");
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

TEST_CASE("profile overview, collection, people tabs and stat shortcuts work cleanly") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.shell.browser.open_own_profile();
    scene.draw();
    const auto overview = scene.draw();
    REQUIRE(scene.shell.browser.route().profile != nullptr);
    CHECK(scene.shell.browser.route().profile->section == Social::Section::overview);
    CHECK(drew(overview, "Daily mix"));
    CHECK(drew(overview, "Recently played"));
    CHECK(drew(overview, "Mixtape 1"));
    CHECK(drew(overview, "On repeat"));

    // Clicking the Followers stat jumps straight into the People section on the Followers sub-tab.
    const auto *followers_stat = scene.find("Followers");
    REQUIRE(followers_stat != nullptr);
    const auto fans = scene.click(*followers_stat);
    CHECK(scene.shell.browser.route().profile->section == Social::Section::people);
    CHECK(scene.shell.browser.route().profile->people_tab == 1);
    CHECK(drew(fans, "Tom"));

    // Switching to the Collection tab shows saved albums and lets the user toggle to followed artists.
    const auto *col_tab = scene.find("Collection");
    REQUIRE(col_tab != nullptr);
    const auto albums = scene.click(*col_tab);
    CHECK(scene.shell.browser.route().profile->section == Social::Section::collection);
    CHECK(drew(albums, "Harbour Tapes"));

    const auto *artists_btn = scene.find("Artists");
    REQUIRE(artists_btn != nullptr);
    const auto artists = scene.click(*artists_btn);
    CHECK(scene.shell.browser.route().profile->collection_tab == 1);
    CHECK(drew(artists, "YOASOBI"));

    // Switching platforms while on own profile stays on own profile when signed in on the target service.
    spawn(scene.shell.library.load(Source::qq));
    scene.shell.browser.switch_platform(Source::qq);
    const auto switched = scene.draw();
    CHECK(scene.shell.browser.active() == Source::qq);
    CHECK(scene.shell.browser.route().page == Page::profile);
    CHECK(scene.shell.browser.route().card.source == Source::qq);
    CHECK(scene.shell.browser.route().card.owned);
    CHECK(drew(switched, "Mira Chen"));
}

TEST_CASE("profile and settings settle idle after viewport resizes and category switches") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.motion = 1.0, .queue = {test::Service::song(0)}, .current = 0});

    scene.shell.browser.open_own_profile();
    for (int i = 0; i < 6; ++i) {
        scene.draw(1180, 760);
    }
    CHECK_FALSE(scene.ui.animating());

    for (int i = 0; i < 8; ++i) {
        scene.draw(760, 600);
    }
    CHECK_FALSE(scene.ui.animating());

    // Every settings category must settle completely idle when paused (zero background CPU/GPU burn).
    scene.shell.browser.open(Page::settings);
    for (int i = 0; i < 6; ++i) {
        scene.draw(1180, 760);
    }
    CHECK_FALSE(scene.ui.animating());
    for (std::string_view tab : {"Playback", "Lyrics", "Services", "General", "Appearance"}) {
        const auto *btn = scene.find(tab);
        REQUIRE(btn != nullptr);
        scene.click(*btn, 1180, 760);
        for (int i = 0; i < 6; ++i) {
            scene.draw(1180, 760);
        }
        CAPTURE(tab);
        CHECK_FALSE(scene.ui.animating());
    }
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

TEST_CASE("track context menu Play action owns a snapshot and survives source list mutation") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    std::vector<std::string> attempted;
    scene.service.on_stream = [&](Track track, Quality) -> Task<Result<Stream>> {
        attempted.push_back(track.id);
        co_return std::unexpected("Stopped");
    };
    scene.shell.browser.open(Page::daily);
    scene.draw();
    scene.draw();
    const auto *title = scene.find("Night Train");
    REQUIRE(title != nullptr);

    const auto menu = scene.click(title->box.x + 10, title->box.y + 8, 1180, 760, BTN_RIGHT);
    CHECK(drew(menu, "Play"));
    const auto *play_item = scene.find("Play");
    REQUIRE(play_item != nullptr);

    // Mutate and reallocate the backing list while the popup menu is open before clicking Play.
    REQUIRE(scene.shell.browser.route().list != nullptr);
    scene.shell.browser.route().list->tracks.clear();
    scene.shell.browser.route().list->tracks.shrink_to_fit();

    scene.click(*play_item);
    REQUIRE_FALSE(attempted.empty());
    CHECK(attempted.front() == "song-0");
}

TEST_CASE("structured session-import account dialog unpacks JSON, diagnoses steps, guards empty URL, and restores custom identity") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.signed_in = false});
    scene.service.capabilities.qr_login = false;
    scene.service.capabilities.session_import = true;

    int import_calls = 0;
    std::string last_imported;
    scene.service.on_check_session = [&](std::string) -> Task<SessionCheck> {
        SessionCheck c;
        c.signer = {SessionCheck::State::ok, "http://127.0.0.1:8000"};
        c.identity = {SessionCheck::State::ok, "device_id custom-did"};
        c.account = {SessionCheck::State::ok, "Mira Chen (me)"};
        co_return c;
    };
    scene.service.on_import_session = [&](std::string json) -> Task<Result<void>> {
        ++import_calls;
        last_imported = std::move(json);
        scene.service.session()["signer_url"] = "http://127.0.0.1:8000";
        scene.service.session()["cookie_jar"] = ".qishui.com\tTRUE\t/\tTRUE\t0\tsessionid\tabc\n";
        scene.service.session()["custom_device_id"] = "custom-did";
        scene.service.session()["custom_iid"] = "custom-iid";
        scene.service.signed_in = true;
        co_return Result<void>{};
    };

    scene.draw();
    scene.shell.account.open(scene.ui);
    const auto list_runs = scene.draw();
    CHECK(drew(list_runs, "Not signed in, anonymous playback ready"));
    const auto *connect_acct = scene.find("Connect account");
    REQUIRE(connect_acct != nullptr);
    const auto form_runs = scene.click(*connect_acct);
    CHECK(drew(form_runs, "Signing service URL"));
    CHECK(drew(form_runs, "Test connection"));

    // Paste full JSON into the cookie field; the next frame auto-unpacks it into structured fields and opens advanced identity.
    scene.shell.accounts.sign_in().cookie = R"({"signer_url":"http://127.0.0.1:8000","cookie":"sessionid=abc","device_id":"custom-did","iid":"custom-iid"})";
    scene.draw();
    CHECK(scene.shell.accounts.sign_in().signer_url == "http://127.0.0.1:8000");
    CHECK(scene.shell.accounts.sign_in().cookie == "sessionid=abc");
    CHECK(scene.shell.accounts.sign_in().device_id == "custom-did");
    CHECK(scene.shell.accounts.sign_in().iid == "custom-iid");
    CHECK(scene.shell.accounts.sign_in().show_advanced);

    const auto *test_btn = scene.find("Test connection");
    REQUIRE(test_btn != nullptr);
    scene.click(*test_btn);
    const auto diag_runs = scene.draw();
    CHECK(drew(diag_runs, "Signing service"));
    CHECK(drew(diag_runs, "Device identity"));
    CHECK(drew(diag_runs, "Account session"));
    CHECK(scene.shell.accounts.sign_in().check.has_value());

    // Clearing signer_url clears stale diagnostics and disables Connect instead of importing stale settings.
    scene.shell.accounts.sign_in().signer_url.clear();
    scene.draw();
    const auto *connect_btn = scene.find("Connect");
    REQUIRE(connect_btn != nullptr);
    scene.click(*connect_btn);
    CHECK(import_calls == 0);

    // Restoring signer_url and clicking Connect imports and signs in; Edit connection restores custom device identity.
    scene.shell.accounts.sign_in().signer_url = "http://127.0.0.1:8000";
    scene.draw();
    connect_btn = scene.find("Connect");
    REQUIRE(connect_btn != nullptr);
    scene.click(*connect_btn);
    CHECK(import_calls == 1);
    CHECK(last_imported.contains("custom-did"));
    CHECK(scene.service.signed_in);

    scene.shell.accounts.begin(Source::qishui);
    CHECK(scene.shell.accounts.sign_in().signer_url == "http://127.0.0.1:8000");
    CHECK(scene.shell.accounts.sign_in().device_id == "custom-did");
    CHECK(scene.shell.accounts.sign_in().iid == "custom-iid");
    CHECK(scene.shell.accounts.sign_in().show_advanced);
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
    auto count_daily_sleeves = [&](float min_img_a, float max_img_a) {
        size_t opaque_grad = 0, images = 0;
        for (const auto &pr : anim.painter.prims()) {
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
    CHECK(count_daily_sleeves(0.01f, 1.01f) == std::pair<size_t, size_t>{3, 0});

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
    CHECK(count_daily_sleeves(0.01f, 1.01f) == std::pair<size_t, size_t>{3, 0});

    for (int i = 0; i < 3; ++i) {
        anim.shell.images.put(std::format("https://cdn.example/daily-{}.jpg", i), 128, cover_img);
    }
    anim.draw_dt(1280, 800, 0.08);
    CHECK(count_daily_sleeves(0.05f, 0.95f) == std::pair<size_t, size_t>{3, 3});

    anim.draw_dt(1280, 800, 0.5);
    CHECK(count_daily_sleeves(0.99f, 1.01f) == std::pair<size_t, size_t>{0, 3});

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

TEST_CASE("playlist picker culls off-screen rows and stays valid through modal fade-out") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.motion = 1.0});
    auto &playlists = scene.shell.library.shelf(Source::netease).playlists;
    playlists.clear();
    for (int i = 0; i < 80; ++i) {
        playlists.push_back({.kind = CardKind::playlist, .source = Source::netease, .id = std::format("own-{}", i), .title = std::format("Owned {}", i), .owned = true});
    }
    auto drew_in_modal = [](std::span<const ui::Painter::Run> runs, std::string_view text) {
        return std::ranges::any_of(runs, [&](const ui::Painter::Run &run) {
            return !run.icon && run.text == text && run.box.x > 300.f;
        });
    };
    auto settle_modal = [&] {
        std::span<const ui::Painter::Run> out;
        for (int i = 0; i < 12; ++i) {
            out = scene.draw_dt(1180, 760, 0.05);
        }
        return out;
    };

    scene.shell.dialogs.pick_playlist(scene.ui, {test::Service::song(0)});
    const auto top = settle_modal();
    CHECK(drew_in_modal(top, "Add to playlist"));
    CHECK(drew_in_modal(top, "Night Train · Mira Chen"));
    CHECK(drew_in_modal(top, "New playlist"));
    CHECK(drew_in_modal(top, "Owned 0"));
    CHECK_FALSE(drew_in_modal(top, "Owned 50"));
    CHECK_FALSE(drew_in_modal(top, "Owned 79"));

    // Scrolling reveals lower rows and culls upper ones inside the picker.
    scene.ui.scroll_to(scene.ui.id("picker"), 60.f * 56.f);
    const auto scrolled = scene.draw_dt(1180, 760, 0.05);
    CHECK_FALSE(drew_in_modal(scrolled, "Owned 0"));
    const auto *row60 = scene.find("Owned 60");
    REQUIRE(row60 != nullptr);
    CHECK(row60->box.x > 300.f);

    // Picking a playlist moves tracks out and starts a 160ms fade-out; drawing mid-fade must stay valid and keep its subtitle.
    const float rx = row60->box.x + row60->box.w / 2, ry = row60->box.y + row60->box.h / 2;
    scene.button(rx, ry, true);
    scene.button(rx, ry, false);
    CHECK_FALSE(scene.ui.modal_open());
    const auto fading = scene.draw_dt(1180, 760, 0.05);
    CHECK(drew_in_modal(fading, "Add to playlist"));
    CHECK(drew_in_modal(fading, "Night Train · Mira Chen"));
    const auto closed = scene.draw_dt(1180, 760, 0.3);
    CHECK_FALSE(drew_in_modal(closed, "Add to playlist"));

    // Transitioning from picker to "New playlist" and cancelling closes cleanly without leaking pending tracks.
    scene.shell.dialogs.pick_playlist(scene.ui, {test::Service::song(0)});
    scene.ui.scroll_to(scene.ui.id("picker"), 0.f);
    settle_modal();
    const auto *create_row = scene.find("New playlist");
    REQUIRE(create_row != nullptr);
    const auto editor = scene.click(*create_row);
    CHECK(drew_in_modal(editor, "Create"));
    scene.ui.close_modal();
    scene.draw_dt(1180, 760, 0.05);
    const auto after_cancel = scene.draw_dt(1180, 760, 0.3);
    CHECK_FALSE(drew_in_modal(after_cancel, "Create"));
}

TEST_CASE("global shortcuts, keyboard list navigation, multi-select without playlist_edit, filter, sort, and VIP badge") {
    gfx::select_driver(GpuChoice::integrated);
    Track paid = test::Service::song(0);
    paid.entitlement = Entitlement::vip;
    Scene scene({.queue = {paid, test::Service::song(1)}, .current = 0});
    scene.service.capabilities.playlist_edit = false;
    scene.service.features.daily.songs = []() -> Task<Result<std::vector<Track>>> {
        std::vector<Track> out;
        for (int i = 0; i < 16; ++i) {
            Track t = test::Service::song(i);
            t.id = std::format("track-{:02}", i);
            t.title = i == 0 ? "Zeta Song" : i == 1 ? "Alpha Song" : std::format("Track {:02}", i);
            t.duration = 100 + static_cast<uint32_t>(i * 15);
            t.entitlement = i == 0 ? Entitlement::vip : i == 2 ? Entitlement::paid_album : Entitlement::free;
            out.push_back(std::move(t));
        }
        co_return out;
    };
    scene.shell.browser.open(Page::daily);
    scene.draw();
    const auto list_runs = scene.draw();

    // Track lists stay calm by default (inline filter collapsed); clicking the header search icon expands it in place,
    // and Escape clears and collapses it cleanly without vertical layout jump.
    CHECK_FALSE(drew(list_runs, "Filter songs"));
    CHECK(drew(list_runs, "VIP"));
    CHECK(drew(list_runs, "Paid"));
    const ui::Painter::Run *filter_icon = nullptr;
    for (const auto &run : list_runs) {
        if (run.icon && run.text == "search" && run.box.x > 800.f && run.box.y > 180.f && run.box.y < 320.f) {
            filter_icon = &run;
            break;
        }
    }
    REQUIRE(filter_icon != nullptr);
    const auto filter_open_runs = scene.click(*filter_icon);
    CHECK(scene.shell.tracks.filtering());
    CHECK(drew(filter_open_runs, "Filter songs"));
    scene.point(10, 10);
    scene.key(XKB_KEY_Escape);
    CHECK_FALSE(scene.shell.tracks.filtering());
    CHECK_FALSE(drew(scene.draw(), "Filter songs"));

    // Global shortcuts: M mute, L stage, Q queue, C comments, D desktop lyrics, ? shortcuts modal, Up/Down volume when no row selected.
    const float vol0 = scene.shell.playback.volume();
    scene.key(XKB_KEY_Down);
    CHECK(scene.shell.playback.volume() == doctest::Approx(vol0 - 0.05f));
    scene.key(XKB_KEY_m);
    CHECK(scene.shell.playback.muted());
    scene.key(XKB_KEY_m);
    CHECK_FALSE(scene.shell.playback.muted());

    scene.key(XKB_KEY_q);
    CHECK(scene.shell.panel.kind() == SidePanel::Kind::queue);
    scene.key(XKB_KEY_q);
    CHECK(scene.shell.panel.kind() == SidePanel::Kind::none);

    scene.key(XKB_KEY_c);
    CHECK(scene.shell.panel.kind() == SidePanel::Kind::comments);
    scene.key(XKB_KEY_c);
    CHECK(scene.shell.panel.kind() == SidePanel::Kind::none);

    scene.key(XKB_KEY_d);
    CHECK(scene.shell.desktop.enabled());
    scene.key(XKB_KEY_d);
    CHECK_FALSE(scene.shell.desktop.enabled());

    scene.key(XKB_KEY_l);
    CHECK(scene.shell.stage.open());
    scene.key(XKB_KEY_l);
    CHECK_FALSE(scene.shell.stage.open());

    const auto sheet = scene.key(XKB_KEY_question);
    CHECK(scene.ui.modal_open());
    CHECK(drew(sheet, "Keyboard shortcuts"));
    scene.ui.close_modal();
    scene.draw();

    // Selecting a row switches Up/Down to row navigation and Enter plays the selected row.
    std::vector<std::string> played;
    scene.service.on_stream = [&](Track track, Quality) -> Task<Result<Stream>> {
        played.push_back(track.title);
        co_return std::unexpected("Stopped");
    };
    const auto *zeta = scene.find("Zeta Song");
    REQUIRE(zeta != nullptr);
    scene.click(*zeta);
    CHECK(scene.shell.browser.selection().selected == 0);
    const float vol_before = scene.shell.playback.volume();
    scene.key(XKB_KEY_Down);
    CHECK(scene.shell.browser.selection().selected == 1);
    CHECK(scene.shell.playback.volume() == doctest::Approx(vol_before));
    scene.key(XKB_KEY_Return);
    REQUIRE_FALSE(played.empty());
    CHECK(played.front() == "Alpha Song");

    // Ctrl+A works even when playlist_edit is false; Add to playlist stays available for cross-platform local playlists.
    const auto multi = scene.key(XKB_KEY_a, wl::mod_ctrl);
    CHECK(scene.shell.browser.selection().choosing);
    CHECK(scene.shell.browser.selection().chosen.size() == 16);
    CHECK(drew(multi, "Play selected"));
    CHECK(drew(multi, "Play next"));
    CHECK(drew(multi, "Add to queue"));
    CHECK(drew(multi, "Add to playlist"));

    // Exit selection via Escape, then test header sort (Title asc -> desc -> default).
    scene.key(XKB_KEY_Escape);
    CHECK_FALSE(scene.shell.browser.selection().choosing);
    const auto *title_hdr = scene.find("Title");
    REQUIRE(title_hdr != nullptr);
    scene.click(*title_hdr);
    const auto *alpha_asc = scene.find("Alpha Song");
    const auto *zeta_asc = scene.find("Zeta Song");
    REQUIRE(alpha_asc != nullptr);
    CHECK((zeta_asc == nullptr || alpha_asc->box.y < zeta_asc->box.y));

    scene.click(*alpha_asc);
    scene.key(XKB_KEY_Return);
    REQUIRE(scene.shell.playback.queue().size() == 16);
    CHECK(scene.shell.playback.queue().front().title == "Alpha Song");
    CHECK(scene.shell.playback.queue().back().title == "Zeta Song");

    title_hdr = scene.find("Title");
    REQUIRE(title_hdr != nullptr);
    scene.click(*title_hdr);
    const auto *zeta_desc = scene.find("Zeta Song");
    const auto *alpha_desc = scene.find("Alpha Song");
    REQUIRE(zeta_desc != nullptr);
    CHECK((alpha_desc == nullptr || zeta_desc->box.y < alpha_desc->box.y));

    scene.config().theme.motion = 1;
    scene.apply_theme();
    title_hdr = scene.find("Title");
    REQUIRE(title_hdr != nullptr);
    scene.click(*title_hdr);
    scene.point(-1, -1);
    scene.draw();
    scene.draw();
    REQUIRE(scene.find("Zeta Song"));
    REQUIRE(scene.find("Alpha Song"));
    CHECK(scene.find("Zeta Song")->box.y < scene.find("Alpha Song")->box.y);
    CHECK_FALSE(scene.ui.animating());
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

TEST_CASE("queue panel reorders rows, trims to current, and restores cleared queue via Undo toast") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.queue = {test::Service::song(0), test::Service::song(1), test::Service::song(2)}, .current = 1});
    scene.shell.panel.show(SidePanel::Kind::queue);
    scene.draw();
    const auto qruns = scene.draw();
    CHECK(drew(qruns, "Queue"));

    // Right-click the third row ("Paper Planes...") and move it to top.
    const auto *third = scene.find("Paper Planes Over the Harbour at Dawn");
    REQUIRE(third != nullptr);
    const auto qmenu = scene.click(third->box.x + 10, third->box.y + 8, 1180, 760, BTN_RIGHT);
    CHECK(drew(qmenu, "Move to top"));
    const auto *to_top = scene.find("Move to top");
    REQUIRE(to_top != nullptr);
    scene.click(*to_top);
    REQUIRE(scene.shell.playback.queue().size() == 3);
    CHECK(scene.shell.playback.queue()[0].id == "song-2");
    CHECK(scene.shell.playback.index() == 2);

    // Queue header keeps batch actions in the overflow menu; Clear shows an actionable Undo toast.
    const ui::Painter::Run *queue_more = nullptr;
    for (const auto &run : scene.draw()) {
        if (run.icon && run.text == "ellipsis" && run.box.x > 800.f && run.box.y < 120.f) {
            queue_more = &run;
            break;
        }
    }
    REQUIRE(queue_more != nullptr);
    const ui::Rect more_box = queue_more->box;
    const auto more_runs = scene.click(more_box.x + more_box.w / 2, more_box.y + more_box.h / 2);
    CHECK(drew(more_runs, "Save queue as playlist"));
    CHECK(drew(more_runs, "Keep only current"));
    CHECK(drew(more_runs, "Sleep timer"));

    // Sleep timer stays hidden on the player bar while inactive, surfaces while active, and clears on cancel.
    auto bar_has_clock = [&](std::span<const ui::Painter::Run> runs) {
        return std::ranges::any_of(runs, [](const ui::Painter::Run &run) {
            return run.icon && run.text == "clock" && run.box.x > 860.f && run.box.y > 672.f;
        });
    };
    CHECK_FALSE(bar_has_clock(qruns));
    const auto *sleep_item = scene.find("Sleep timer");
    REQUIRE(sleep_item != nullptr);
    const auto sleep_modal = scene.click(*sleep_item);
    CHECK(drew(sleep_modal, "After current song"));
    const auto *after_chip = scene.find("After current song");
    REQUIRE(after_chip != nullptr);
    const auto after_sleep = scene.click(*after_chip);
    CHECK(scene.shell.playback.sleep_mode() == Playback::SleepMode::after_track);
    CHECK(bar_has_clock(after_sleep));

    scene.shell.playback.cancel_sleep_timer();
    CHECK_FALSE(bar_has_clock(scene.draw()));

    // Re-open queue overflow menu and test Clear + Undo toast.
    scene.click(more_box.x + more_box.w / 2, more_box.y + more_box.h / 2);
    const auto *clear_btn = scene.find("Clear");
    REQUIRE(clear_btn != nullptr);
    const auto after_clear = scene.click(*clear_btn);
    CHECK(scene.shell.playback.queue().empty());
    CHECK(drew(after_clear, "Queue cleared"));
    const auto *undo_btn = scene.find("Undo");
    REQUIRE(undo_btn != nullptr);
    scene.click(*undo_btn);
    REQUIRE(scene.shell.playback.queue().size() == 3);
    CHECK(scene.shell.playback.queue()[0].id == "song-2");
    CHECK(scene.shell.playback.index() == 2);
}

TEST_CASE("stage lyric menu, audio info modal, comment mentions/copy, and settings cache controls") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.queue = {test::Service::song(0)}, .current = 0});
    scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "", .level = "lossless", .highlight_from = 60.0, .highlight_to = 90.0, .gain = -3.2f, .peak = 0.91f};
    };
    scene.service.on_lyrics = [](Track) -> Task<Result<std::vector<LyricLine>>> {
        co_return std::vector<LyricLine>{
            {.time = 10.0, .text = "Midnight platform lights", .translation = "午夜站台灯光"},
            {.time = 25.0, .text = "Train pulls into rain"},
        };
    };
    scene.service.on_comments = [](Subject, std::string, bool, int, std::string) -> Task<Result<CommentPage>> {
        CommentPage page{.total = 1};
        page.comments.push_back({.id = "c1",
                                 .user_id = "ada",
                                 .user = "Ada Lovelace",
                                 .text = "Love #NightTrain# with @Ada",
                                 .time = "just now",
                                 .image = "https://example.invalid/pic.png",
                                 .image_w = 200,
                                 .image_h = 150});
        co_return page;
    };
    scene.service.on_search = [](std::string q, SearchKind kind, int, int) -> Task<Result<Batch>> {
        if (kind == SearchKind::users) {
            co_return Batch{.cards = {{.kind = CardKind::user, .source = Source::netease, .id = "ada", .title = "Ada"}}, .total = 1};
        }
        Track t = test::Service::song(0);
        t.title = "Found " + q;
        co_return Batch{.tracks = {std::move(t)}, .total = 1};
    };

    scene.shell.playback.jump(0);
    scene.shell.stage.show(true);
    scene.draw();
    const auto stage_runs = scene.draw();
    CHECK(drew(stage_runs, "Midnight platform lights"));
    CHECK(drew(stage_runs, "Lossless"));

    // Click quality trigger on Stage to open quality menu, then open Audio info modal from it.
    const auto *fmt = scene.find("Lossless");
    REQUIRE(fmt != nullptr);
    const auto q_menu = scene.click(*fmt);
    CHECK(drew(q_menu, "Audio info"));
    const auto *info_item = scene.find("Audio info");
    REQUIRE(info_item != nullptr);
    const auto info_runs = scene.click(*info_item);
    CHECK(scene.ui.modal_open());
    CHECK(drew(info_runs, "Audio info"));
    CHECK(drew(info_runs, "Output latency"));
    scene.ui.close_modal();
    scene.draw();

    // Right-click a lyric line to copy LRC, then quote in comment (verifying composer opens and inserts quote).
    const auto *lyric = scene.find("Midnight platform lights");
    REQUIRE(lyric != nullptr);
    const auto lmenu = scene.click(lyric->box.x + 10, lyric->box.y + 8, 1180, 760, BTN_RIGHT);
    CHECK(drew(lmenu, "Copy line"));
    CHECK(drew(lmenu, "Copy line with translation"));
    CHECK(drew(lmenu, "Copy all lyrics"));
    CHECK(drew(lmenu, "Copy LRC"));
    CHECK(drew(lmenu, "Quote in comment"));
    const auto *copy_lrc = scene.find("Copy LRC");
    REQUIRE(copy_lrc != nullptr);
    scene.click(*copy_lrc);
    REQUIRE(scene.ui.copy.has_value());
    CHECK(scene.ui.copy->contains("[00:10.00]Midnight platform lights"));
    scene.ui.copy.reset();

    lyric = scene.find("Midnight platform lights");
    REQUIRE(lyric != nullptr);
    scene.click(lyric->box.x + 10, lyric->box.y + 8, 1180, 760, BTN_RIGHT);
    const auto *quote_comment = scene.find("Quote in comment");
    REQUIRE(quote_comment != nullptr);
    scene.click(*quote_comment);
    scene.draw();
    CHECK(scene.shell.panel.kind() == SidePanel::Kind::comments);
    CHECK(scene.shell.comments.thread().draft->expanded);
    CHECK(scene.shell.comments.thread().draft->text == "\"Midnight platform lights\"");

    // Comment right-click copies comment text; clicking #NightTrain# searches and @Ada opens profile.
    const auto *topic = scene.find("#NightTrain#");
    REQUIRE(topic != nullptr);
    const auto cmenu = scene.click(topic->box.x + 10, topic->box.y + 6, 1180, 760, BTN_RIGHT);
    CHECK(drew(cmenu, "Copy comment"));
    CHECK(drew(cmenu, "Copy image"));
    CHECK(drew(cmenu, "Save image"));
    const auto *copy_comment = scene.find("Copy comment");
    REQUIRE(copy_comment != nullptr);
    scene.click(*copy_comment);
    REQUIRE(scene.ui.copy.has_value());
    CHECK(*scene.ui.copy == "Love #NightTrain# with @Ada");
    scene.ui.copy.reset();

    topic = scene.find("#NightTrain#");
    REQUIRE(topic != nullptr);
    scene.click(*topic);
    CHECK(scene.shell.browser.route().page == Page::search);
    CHECK(scene.shell.browser.searched() == "NightTrain");

    // Re-open comments and click @Ada to jump directly to Ada's profile.
    scene.shell.open_comments(Source::netease, Subject::song, "song-0", "Night Train · Mira Chen", "");
    scene.draw();
    scene.draw();
    const auto *mention = scene.find("@Ada");
    REQUIRE(mention != nullptr);
    scene.click(*mention);
    CHECK(scene.shell.browser.route().page == Page::profile);
    CHECK(scene.shell.browser.route().card.id == "ada");

    // Hovering near the on-rail chorus start cue shows Chorus in the seek preview bubble, and clicking snaps to 60s.
    scene.draw();
    {
        const ui::Rect strip{0, 760 - PlayerBar::height, 1180, PlayerBar::height};
        const auto bar_l = PlayerBar::layout(strip);
        const ui::Rect centre = ui::center(bar_l.centre, std::min(bar_l.centre.w, 600.f), bar_l.centre.h);
        // Reserve clock labels on both ends (approx 30px each + 10px inset); chorus start 60s / 200s = 30% of string.
        const auto clock_st = scene.ui.theme().style(ui::type::micro, scene.ui.theme().faint(), text::tabular_nums);
        const float clock_w = std::ceil(std::max(scene.painter.measure("3:20", clock_st), scene.painter.measure("0:00", clock_st))) + 2;
        ui::Rect r{centre.x + clock_w, bar_l.card.y + 46, centre.w - 2 * clock_w, 20};
        r = r.inset(10, 0);
        const float cx = r.x + r.w * 0.30f;
        const float cy = r.y + r.h / 2;
        scene.point(cx, cy);
        const auto hover_runs = scene.draw();
        CHECK(drew(hover_runs, "Chorus 1:00"));
        scene.click(cx, cy);
        CHECK(scene.shell.playback.song_time() == doctest::Approx(60.0));
    }

    // Settings -> General clears cache cleanly and settles idle.
    scene.shell.playback.stop();
    scene.shell.panel.show(SidePanel::Kind::none);
    scene.shell.browser.open(Page::settings);
    scene.draw();
    const auto *gen_tab = scene.find("General");
    REQUIRE(gen_tab != nullptr);
    scene.click(*gen_tab);
    const auto *clear_cache = scene.find("Clear");
    REQUIRE(clear_cache != nullptr);
    const auto cached_file = paths::cache_dir() / "audio" / audio::Spool::cache_hash("settings-clear");
    std::filesystem::create_directories(cached_file.parent_path());
    std::ofstream(cached_file) << "cached audio";
    REQUIRE(std::filesystem::exists(cached_file));
    scene.click(*clear_cache);
    REQUIRE(scene.wait_until([&] {
        return std::ranges::contains(scene.shell.env.notices, std::string_view("cache"), &Env::Notice::key);
    }));
    CHECK_FALSE(std::filesystem::exists(cached_file));
    CHECK(drew(scene.draw(), "Cache cleared"));
    scene.draw();
    CHECK_FALSE(scene.ui.animating());
}

TEST_CASE("search history popover, listening stats page, offline pinning UI, and accountless source render cleanly") {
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

    // 4. Accountless Local source does not appear in AccountDialog, and the header action clears the modal close button.
    test::Service local_srv;
    local_srv.capabilities.accounts = false;
    local_srv.signed_in = false;
    scene.shell.env.providers.add(Source::local, local_srv);
    scene.shell.accounts.on_upsert_subsonic = [](Config::SubsonicServer) -> Result<std::string> {
        return std::string("sub");
    };
    scene.shell.account.open(scene.ui);
    const auto acct_runs = scene.draw();
    CHECK_FALSE(drew(acct_runs, "Local library"));
    const auto *add_subsonic = scene.find("Add Subsonic");
    const auto *acct_sub = scene.find("Sign in to each platform to see its music");
    const auto close_it = std::ranges::find_if(std::views::reverse(acct_runs), [](const ui::Painter::Run &run) {
        return run.icon && run.text == "x";
    });
    REQUIRE(add_subsonic != nullptr);
    REQUIRE(acct_sub != nullptr);
    REQUIRE(close_it != std::views::reverse(acct_runs).end());
    CHECK_FALSE(acct_sub->cut);
    CHECK(add_subsonic->box.right() < close_it->box.x);
    const auto subsonic_form = scene.click(add_subsonic->box.right() - 2, add_subsonic->box.y + add_subsonic->box.h / 2);
    CHECK(scene.ui.modal_open());
    CHECK(drew(subsonic_form, "Add Subsonic server"));
    scene.ui.close_modal();
    scene.draw();
}

TEST_CASE("share URL redirect, search source switcher, alternatives modal, and multi-artist navigation") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;

    // Register a second platform (QQ Music) on the live registry.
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

TEST_CASE("queue drag reordering and stage lyric layout transitions") {
    gfx::select_driver(GpuChoice::integrated);

    SUBCASE("locate scrolls to the current song and dragging its neighbour preserves playback") {
        test::SceneOptions options{.motion = 1.0, .current = 61};
        for (int i = 0; i < 64; ++i) {
            Track song = test::Service::song(i);
            song.title = song.id;
            options.queue.push_back(std::move(song));
        }
        Scene scene(std::move(options));
        scene.shell.panel.show(SidePanel::Kind::queue);
        for (int i = 0; i < 40; ++i) {
            scene.draw_dt(1180, 760, 0.02);
        }
        const auto *locate = scene.find("locate", true);
        REQUIRE(locate != nullptr);
        scene.click(*locate);
        for (int i = 0; i < 40; ++i) {
            scene.draw_dt(1180, 760, 0.02);
        }
        const auto *row0 = scene.find("song-60");
        const auto *row1 = scene.find("song-61");
        const auto *row2 = scene.find("song-62");
        REQUIRE(row0 != nullptr);
        REQUIRE(row1 != nullptr);
        REQUIRE(row2 != nullptr);
        const float rest_x1 = row1->box.x;
        const float rest_y1 = row1->box.y;
        const float start_x = row0->box.x + 20.f;
        const float start_y = row0->box.y + 10.f;
        const float target_y = row2->box.y + 18.f;

        scene.button(start_x, start_y, true, 1180, 760, 0.016);
        for (int step = 1; step <= 10; ++step) {
            const float y = std::lerp(start_y, target_y, static_cast<float>(step) / 10.f);
            scene.move(start_x, y, true, 1180, 760, 0.016);
        }
        for (int i = 0; i < 6; ++i) {
            scene.move(start_x, target_y, true, 1180, 760, 0.016);
        }
        const auto *displaced1 = scene.find("song-61");
        REQUIRE(displaced1 != nullptr);
        CHECK(displaced1->box.y < rest_y1 - 10.f);

        scene.button(start_x, target_y, false, 1180, 760, 0.016);
        REQUIRE(scene.shell.playback.queue().size() == 64);
        CHECK(scene.shell.playback.queue()[60].id == "song-61");
        CHECK(scene.shell.playback.queue()[61].id == "song-62");
        CHECK(scene.shell.playback.queue()[62].id == "song-60");
        CHECK(scene.shell.playback.index() == 60);

        for (int i = 0; i < 80; ++i) {
            scene.draw_dt(1180, 760, 0.02);
        }
        const auto *settled1 = scene.find("song-61");
        REQUIRE(settled1 != nullptr);
        CHECK(std::abs(settled1->box.x - rest_x1) < 0.5f);
        CHECK_FALSE(scene.ui.animating());

        // A fast drag can cross the last row and release between two frames.
        scene.button(start_x, start_y, true, 1180, 760, 0.016);
        scene.button(start_x, target_y, false, 1180, 760, 0.016);
        CHECK(scene.shell.playback.queue()[62].id == "song-61");
        CHECK(scene.shell.playback.index() == 62);
    }

    SUBCASE("stage pause dots keep their dedicated vertical opening during manual lyric scrolling") {
        Scene scene({.motion = 1.0});
        scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
            co_return Stream{.url = "", .level = "lossless"};
        };
        scene.service.on_lyrics = [](Track) -> Task<Result<std::vector<LyricLine>>> {
            LyricLine first{.time = 1.0, .text = "First line before break"};
            first.words.push_back({1000, 1000, 0, static_cast<uint32_t>(first.text.size())});
            LyricLine second{.time = 15.0, .text = "Second line after break"};
            LyricLine third{.time = 20.0, .text = "Third line below"};
            co_return std::vector<LyricLine>{std::move(first), std::move(second), std::move(third)};
        };
        scene.shell.stage.show(true);
        scene.shell.playback.play({test::Service::song(0)}, 0);
        scene.shell.playback.seek(5.0);
        for (int i = 0; i < 60; ++i) {
            scene.draw_dt(720, 760, 0.02);
        }

        auto check_gap = [&] {
            const auto *line0 = scene.find("First line before break");
            const auto *line1 = scene.find("Second line after break");
            REQUIRE(line0 != nullptr);
            REQUIRE(line1 != nullptr);
            CHECK(line1->box.y - line0->box.bottom() > 50.f);
        };

        check_gap();
        const auto *line1 = scene.find("Second line after break");
        REQUIRE(line1 != nullptr);
        scene.wheel(line1->box.x + 20.f, line1->box.y + 10.f, 40.f, 720, 760, 0.016);
        for (int i = 0; i < 20; ++i) {
            scene.draw_dt(720, 760, 0.02);
        }
        check_gap();
    }

    SUBCASE("switching tracks resets stage manual lyric scroll instead of leaking into the next song") {
        Scene scene({.motion = 1.0});
        scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
            co_return Stream{.url = "", .level = "lossless"};
        };
        scene.service.on_lyrics = [](Track track) -> Task<Result<std::vector<LyricLine>>> {
            std::vector<LyricLine> lines;
            const std::string prefix = track.id == "song-0" ? "SongA line " : "SongB line ";
            for (int i = 0; i < 12; ++i) {
                lines.push_back({.time = 1.0 + i * 5.0, .text = prefix + std::to_string(i)});
            }
            co_return lines;
        };
        scene.shell.stage.show(true);
        scene.shell.playback.play({test::Service::song(0), test::Service::song(1)}, 0);
        scene.draw(1180, 760);
        const auto *a0 = scene.find("SongA line 0");
        REQUIRE(a0 != nullptr);
        const float fresh_y = a0->box.y;

        // Scroll Song A's lyrics far down manually.
        for (int i = 0; i < 6; ++i) {
            scene.wheel(a0->box.x + 20.f, a0->box.y + 20.f, 120.f, 1180, 760, 0.016);
        }
        scene.draw(1180, 760);
        const auto *a0_scrolled = scene.find("SongA line 0");
        CHECK((a0_scrolled == nullptr || a0_scrolled->box.y < fresh_y - 120.f));

        // Switching to the next song immediately drops Song A's lyrics and resets scroll to Song B's top.
        scene.shell.playback.skip(1);
        const auto next_runs = scene.draw(1180, 760);
        CHECK_FALSE(drew(next_runs, "SongA line 0"));
        const auto *b0 = scene.find("SongB line 0");
        REQUIRE(b0 != nullptr);
        CHECK(std::abs(b0->box.y - fresh_y) < 10.f);

        // Scrolling Song B and skipping back to Song A also resets cleanly.
        for (int i = 0; i < 6; ++i) {
            scene.wheel(b0->box.x + 20.f, b0->box.y + 20.f, 120.f, 1180, 760, 0.016);
        }
        scene.draw(1180, 760);
        scene.shell.playback.skip(-1);
        const auto prev_runs = scene.draw(1180, 760);
        CHECK_FALSE(drew(prev_runs, "SongB line 0"));
        const auto *a0_back = scene.find("SongA line 0");
        REQUIRE(a0_back != nullptr);
        CHECK(std::abs(a0_back->box.y - fresh_y) < 10.f);
    }

    SUBCASE("toggling translation or fullscreen keeps deep lyric lines anchored without jumping") {
        Scene scene({.motion = 1.0});
        scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
            co_return Stream{.url = "", .level = "lossless"};
        };
        scene.service.on_lyrics = [](Track) -> Task<Result<std::vector<LyricLine>>> {
            std::vector<LyricLine> lines;
            lines.reserve(100);
            for (int i = 0; i < 100; ++i) {
                lines.push_back({.time = 1.0 + i * 4.0, .text = "Lyric line " + std::to_string(i), .translation = "翻译行 " + std::to_string(i)});
            }
            co_return lines;
        };
        Track song = test::Service::song(0);
        song.duration = 600;
        scene.shell.stage.show(true);
        scene.shell.playback.play({song}, 0);
        scene.shell.playback.seek(1.0 + 75 * 4.0);
        for (int i = 0; i < 60; ++i) {
            scene.draw_dt(1180, 760, 0.02);
        }
        const auto *active_with_trans = scene.find("Lyric line 75");
        const auto *next_with_trans = scene.find("Lyric line 76");
        REQUIRE(active_with_trans != nullptr);
        REQUIRE(next_with_trans != nullptr);
        const float anchor_y = active_with_trans->box.y + active_with_trans->box.h * 0.5f;
        const float pitch_with_trans = next_with_trans->box.y - active_with_trans->box.y;

        // Turning translation off deep in the song animates row spacing smoothly while keeping line 75 anchored (no jump to line 95+).
        scene.shell.stage.set_aux(LyricAux::none);
        scene.draw_dt(1180, 760, 0.016);
        float mid_pitch_off = 0.f;
        for (int step = 0; step < 30; ++step) {
            const auto runs = scene.draw_dt(1180, 760, 0.02);
            const auto *cur = scene.find("Lyric line 75");
            const auto *nxt = scene.find("Lyric line 76");
            REQUIRE(cur != nullptr);
            REQUIRE(nxt != nullptr);
            CHECK(std::abs((cur->box.y + cur->box.h * 0.5f) - anchor_y) < 24.f);
            CHECK_FALSE(drew(runs, "Lyric line 95"));
            if (step == 3) {
                mid_pitch_off = nxt->box.y - cur->box.y;
            }
        }
        const auto settled_off = scene.draw_dt(1180, 760, 0.02);
        const auto *active_off = scene.find("Lyric line 75");
        const auto *next_off = scene.find("Lyric line 76");
        REQUIRE(active_off != nullptr);
        REQUIRE(next_off != nullptr);
        const float pitch_off = next_off->box.y - active_off->box.y;
        CHECK(pitch_off < pitch_with_trans - 10.f);
        CHECK(mid_pitch_off < pitch_with_trans - 1.f);
        CHECK(mid_pitch_off > pitch_off + 1.f);
        CHECK_FALSE(drew(settled_off, "翻译行 75"));

        // Turning translation back on smoothly expands spacing around line 75 (no jump back to line 50).
        scene.shell.stage.set_aux(LyricAux::translation);
        scene.draw_dt(1180, 760, 0.016);
        float mid_pitch_on = 0.f;
        for (int step = 0; step < 30; ++step) {
            const auto runs = scene.draw_dt(1180, 760, 0.02);
            const auto *cur = scene.find("Lyric line 75");
            const auto *nxt = scene.find("Lyric line 76");
            REQUIRE(cur != nullptr);
            REQUIRE(nxt != nullptr);
            CHECK(std::abs((cur->box.y + cur->box.h * 0.5f) - anchor_y) < 24.f);
            CHECK_FALSE(drew(runs, "Lyric line 50"));
            if (step == 3) {
                mid_pitch_on = nxt->box.y - cur->box.y;
            }
        }
        const auto settled_on = scene.draw_dt(1180, 760, 0.02);
        CHECK(mid_pitch_on > pitch_off + 1.f);
        CHECK(mid_pitch_on < pitch_with_trans - 1.f);
        CHECK(drew(settled_on, "翻译行 75"));

        // Entering fullscreen changes lyric font size and wrap width; line 75 must stay visible and anchored immediately.
        scene.shell.stage.toggle_fullscreen();
        REQUIRE(scene.fullscreen);
        scene.draw_dt(1600, 1000, 0.016);
        const auto *active_fs = scene.find("Lyric line 75");
        REQUIRE(active_fs != nullptr);
        CHECK_FALSE(scene.find("Lyric line 50") != nullptr);
        scene.shell.stage.exit_fullscreen();
        for (int i = 0; i < 60; ++i) {
            scene.draw_dt(1180, 760, 0.02);
        }

        // Manual wheel scroll: toggling translation preserves the scrolled line throughout the transition, and expiry glides instead of snapping.
        const auto *hit = scene.find("Lyric line 75");
        REQUIRE(hit != nullptr);
        for (int i = 0; i < 18; ++i) {
            scene.wheel(hit->box.x + 20.f, hit->box.y + 10.f, -200.f, 1180, 760, 0.016);
        }
        for (int i = 0; i < 30; ++i) {
            scene.draw_dt(1180, 760, 0.02);
        }
        CHECK(scene.find("Lyric line 75") == nullptr);
        int pinned = -1;
        float pinned_y = 0;
        for (int i = 0; i < 75; ++i) {
            if (const auto *r = scene.find("Lyric line " + std::to_string(i)); r && r->box.y > 220.f && r->box.y < 360.f) {
                pinned = i;
                pinned_y = r->box.y + r->box.h * 0.5f;
                break;
            }
        }
        REQUIRE(pinned >= 0);

        scene.shell.stage.set_aux(LyricAux::none);
        for (int i = 0; i < 30; ++i) {
            scene.draw_dt(1180, 760, 0.02);
            const auto *pinned_step = scene.find("Lyric line " + std::to_string(pinned));
            REQUIRE(pinned_step != nullptr);
            CHECK(std::abs((pinned_step->box.y + pinned_step->box.h * 0.5f) - pinned_y) < 32.f);
        }

        // After manual timeout expires following idle, return to line 75 must animate rather than snapping in one frame.
        scene.draw_dt(1180, 760, 3.5);
        CHECK(scene.ui.animating());
        CHECK(scene.find("Lyric line " + std::to_string(pinned)) != nullptr);
        for (int i = 0; i < 60; ++i) {
            scene.draw_dt(1180, 760, 0.02);
        }
        CHECK(scene.find("Lyric line 75") != nullptr);
    }
}

TEST_CASE("desktop lyrics style switching, floating options, and island controls") {
    gfx::select_driver(GpuChoice::integrated);

    SUBCASE("picking a style in settings switches mode without enabling the desktop overlay") {
        Scene scene({.queue = {test::Service::song(0)}, .current = 0});
        REQUIRE_FALSE(scene.shell.desktop.enabled());
        REQUIRE_FALSE(scene.shell.desktop.is_island());

        scene.shell.browser.open(Page::settings);
        scene.draw(1180, 760);
        const auto *lyrics_tab = scene.find("Lyrics");
        REQUIRE(lyrics_tab != nullptr);
        scene.click(*lyrics_tab, 1180, 760);

        const auto *island_label = scene.find("Dynamic Island");
        REQUIRE(island_label != nullptr);
        scene.click(*island_label, 1180, 760);
        CHECK(scene.shell.desktop.is_island());
        CHECK_FALSE(scene.shell.desktop.enabled());

        const auto *floating_label = scene.find("Floating lyrics");
        REQUIRE(floating_label != nullptr);
        scene.click(*floating_label, 1180, 760);
        CHECK_FALSE(scene.shell.desktop.is_island());
        CHECK_FALSE(scene.shell.desktop.enabled());
    }

    SUBCASE("the settings preview stands in sample lyrics only while nothing plays and stays apart from the overlay") {
        constexpr std::string_view sample = "Neon rain across the street", waiting = "Dawn waits past the last light";
        Scene scene({.motion = 1.0});
        scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
            co_return Stream{.url = "", .level = "lossless"};
        };
        scene.service.on_lyrics = [](Track) -> Task<Result<std::vector<LyricLine>>> {
            co_return std::vector<LyricLine>{{.time = 0.0, .text = "First real line"}};
        };
        scene.shell.browser.open(Page::settings);
        scene.draw(1180, 760);
        const auto *lyrics_tab = scene.find("Lyrics");
        REQUIRE(lyrics_tab != nullptr);
        scene.click(*lyrics_tab, 1180, 760);
        for (int i = 0; i < 4; ++i) {
            scene.draw(1180, 760);
        }
        const auto *settled = scene.find(sample);
        REQUIRE(settled != nullptr);
        const float alpha = settled->alpha;
        CHECK(scene.find(waiting) != nullptr);
        CHECK_FALSE(scene.ui.animating());

        // The overlay drawn between two frames of the page keeps its own words, and neither restarts the other's change.
        for (int i = 0; i < 3; ++i) {
            scene.draw_desktop();
        }
        CHECK(scene.find("Nothing playing") != nullptr);
        CHECK(scene.find(sample) == nullptr);
        scene.draw_dt(1180, 760, 0.016);
        const auto *steady = scene.find(sample);
        REQUIRE(steady != nullptr);
        CHECK(steady->alpha == alpha);
        CHECK_FALSE(scene.ui.animating());

        scene.shell.playback.play({test::Service::song(0)}, 0);
        for (int i = 0; i < 3; ++i) {
            scene.draw(1180, 760);
        }
        CHECK(scene.find("First real line") != nullptr);
        CHECK(scene.find(sample) == nullptr);
    }

    SUBCASE("floating mode honors single-line, left alignment, and auto-hide click-through") {
        Scene scene;
        scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
            co_return Stream{.url = "", .level = "lossless"};
        };
        scene.service.on_lyrics = [](Track track) -> Task<Result<std::vector<LyricLine>>> {
            if (track.id == "song-1") {
                co_return std::vector<LyricLine>{};
            }
            co_return std::vector<LyricLine>{
                {.time = 0.0, .text = "First floating line", .translation = "第一行翻译"},
                {.time = 10.0, .text = "Second floating line"},
            };
        };

        // Paused with auto-hide enabled: hidden with an empty input region for click-through.
        scene.config().desktop_lyrics.auto_hide = true;
        const ui::Rect hidden_hit = scene.draw_desktop(1280, 720);
        CHECK(hidden_hit.w == 0.f);
        CHECK(hidden_hit.h == 0.f);
        CHECK(scene.painter.runs().empty());

        // Playing a track with lyrics reveals both lines by default.
        scene.shell.playback.play({test::Service::song(0), test::Service::song(1)}, 0);
        const ui::Rect shown_hit = scene.draw_desktop(1280, 720);
        CHECK(shown_hit.w > 0.f);
        CHECK(shown_hit.h > 0.f);
        CHECK(scene.find("First floating line") != nullptr);
        CHECK(scene.find("Second floating line") != nullptr);
        const float centered_x = scene.find("First floating line")->box.x;

        // Switching to left alignment shifts text toward the panel's left margin; single-line hides the queued line.
        scene.config().desktop_lyrics.align = LyricAlign::left;
        scene.config().desktop_lyrics.lines = 1;
        scene.draw_desktop(1280, 720);
        const auto *left_line = scene.find("First floating line");
        REQUIRE(left_line != nullptr);
        CHECK(left_line->box.x < centered_x);
        CHECK(scene.find("Second floating line") == nullptr);

        // Skipping to a lyric-less track with auto-hide enabled fades back out and drops input.
        scene.shell.playback.skip(1);
        const ui::Rect no_lyrics_hit = scene.draw_desktop(1280, 720);
        CHECK(no_lyrics_hit.w == 0.f);
        CHECK(no_lyrics_hit.h == 0.f);
    }

    SUBCASE("expanded dynamic island shows optional translation and toggles song like") {
        Scene scene;
        scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
            co_return Stream{.url = "", .level = "lossless"};
        };
        scene.service.on_lyrics = [](Track) -> Task<Result<std::vector<LyricLine>>> {
            co_return std::vector<LyricLine>{
                {.time = 0.0,
                 .text = "At the end of a long afternoon we watched the first lights come on over the water and waited for the last ferry to take us home",
                 .translation = "灵动岛翻译行"},
            };
        };
        const Track song = test::Service::song(0);
        scene.shell.desktop.set_island(true);
        scene.config().desktop_lyrics.island.translation = true;
        scene.shell.playback.play({song}, 0);
        REQUIRE_FALSE(scene.shell.library.liked(song));

        // Hover the collapsed pill long enough to expand it into the full card.
        const ui::Rect pill = scene.draw_desktop(1280, 720);
        ui::FrameInput hover{.x = pill.x + pill.w / 2, .y = pill.y + pill.h / 2, .inside = true};
        scene.draw_desktop(1280, 720, hover, 0.5);
        scene.draw_desktop(1280, 720, hover, 1.0);
        // A lyric longer than two rows keeps its beginning and truncates the rest on the second row.
        const auto runs = scene.painter.runs();
        const auto first = std::ranges::find_if(runs, [](const auto &run) {
            return run.text.starts_with("At the end");
        });
        REQUIRE(first != runs.end());
        CHECK_FALSE(first->cut);
        CHECK(std::ranges::any_of(runs, [](const auto &run) {
            return run.cut && run.text.ends_with("take us home");
        }));
        CHECK(scene.find("灵动岛翻译行") != nullptr);

        // Click the heart icon inside the expanded island to like the track.
        const auto *heart_icon = scene.find("heart", true);
        REQUIRE(heart_icon != nullptr);
        const float hx = heart_icon->box.x + heart_icon->box.w / 2;
        const float hy = heart_icon->box.y + heart_icon->box.h / 2;
        ui::FrameInput click_like{.x = hx, .y = hy, .inside = true};
        click_like.actions = {{.x = hx, .y = hy, .button = BTN_LEFT, .press = true}, {.x = hx, .y = hy, .button = BTN_LEFT, .press = false}};
        scene.draw_desktop(1280, 720, click_like, 0.05);
        scene.draw_desktop(1280, 720, {.x = hx, .y = hy, .inside = true}, 0.05);
        CHECK(scene.shell.library.liked(song));
        CHECK(scene.find("heart-fill", true) != nullptr);

        // Disabling island translation hides the secondary translation line.
        scene.config().desktop_lyrics.island.translation = false;
        scene.draw_desktop(1280, 720, {.x = hx, .y = hy, .inside = true}, 0.5);
        CHECK(scene.find("灵动岛翻译行") == nullptr);
    }
}

TEST_CASE("appearance settings switch schemes by polarity and open interactive font picker") {
    gfx::select_driver(GpuChoice::integrated);
    using Change = std::tuple<std::string, std::string, std::string>;

    SUBCASE("theme mode and color scheme cards follow dark/light polarity") {
        Scene scene({.dark = true});
        scene.shell.browser.open(Page::settings);
        const auto dark_runs = scene.draw(1180, 760);
        CHECK(drew(dark_runs, "Obsidian"));
        CHECK(drew(dark_runs, "Mocha"));
        CHECK_FALSE(drew(dark_runs, "Ivory"));

        const auto *mocha = scene.find("Mocha");
        REQUIRE(mocha != nullptr);
        scene.click(mocha->box.x + mocha->box.w / 2, mocha->box.y - 36.f, 1180, 760);
        REQUIRE_FALSE(scene.setting_changes.empty());
        CHECK(scene.setting_changes.back() == Change{"theme", "dark_scheme", "\"mocha\""});

        const auto *light_btn = scene.find("Light");
        REQUIRE(light_btn != nullptr);
        scene.click(*light_btn, 1180, 760);
        CHECK(scene.setting_changes.back() == Change{"theme", "mode", "\"light\""});

        scene.config().theme.mode = ThemeMode::light;
        scene.apply_theme();
        const auto light_runs = scene.draw(1180, 760);
        CHECK(drew(light_runs, "Ivory"));
        CHECK_FALSE(drew(light_runs, "Mocha"));
        const auto *ivory = scene.find("Ivory");
        REQUIRE(ivory != nullptr);
        scene.click(ivory->box.x + ivory->box.w / 2, ivory->box.y - 36.f, 1180, 760);
        CHECK(scene.setting_changes.back() == Change{"theme", "light_scheme", "\"ivory\""});

        // Enabling Follow system persists mode="system" and disables manual Dark/Light clicks.
        const auto *follow_lbl = scene.find("Follow system");
        REQUIRE(follow_lbl != nullptr);
        const ui::Rect follow_box = follow_lbl->box;
        float toggle_right = follow_box.x;
        for (const auto &run : scene.painter.runs()) {
            if (!run.icon && run.text == "Light") {
                toggle_right = std::max(toggle_right, run.box.x + run.box.w);
            }
        }
        const float toggle_y = follow_box.y + follow_box.h * 0.5f;
        scene.click(toggle_right, toggle_y, 1180, 760);
        CHECK(scene.setting_changes.back() == Change{"theme", "mode", "\"system\""});
        scene.config().theme.mode = ThemeMode::system;
        scene.apply_theme();
        scene.draw(1180, 760);
        const size_t before_disabled_click = scene.setting_changes.size();
        const auto *dark_btn = scene.find("Dark");
        REQUIRE(dark_btn != nullptr);
        scene.click(*dark_btn, 1180, 760);
        CHECK(scene.setting_changes.size() == before_disabled_click);

        // Turning Follow system back off preserves the active system-resolved polarity ("dark") without flashing.
        REQUIRE(scene.ui.theme().dark);
        scene.click(toggle_right, toggle_y, 1180, 760);
        CHECK(scene.setting_changes.back() == Change{"theme", "mode", "\"dark\""});
    }

    SUBCASE("font picker focuses search, picks exact family, and resets scroll on filter switch") {
        const auto installed = text::list_system_fonts();
        const auto mono_it = std::ranges::find_if(installed, &text::FontInfo::mono);
        REQUIRE(mono_it != installed.end());
        const std::string target = mono_it->family;

        Scene scene({.dark = true});
        scene.shell.browser.open(Page::settings);
        scene.draw(1180, 760);
        for (int i = 0; i < 6; ++i) {
            scene.wheel(760, 420, 140.f, 1180, 760, 0.05);
        }
        scene.draw(1180, 760);

        const auto open_numeric_picker = [&] {
            const auto *numeric_lbl = scene.find("Numeric font");
            REQUIRE(numeric_lbl != nullptr);
            const std::string_view expected_pill = scene.config().theme.fonts.numeric.empty() ? "Follow UI font" : std::string_view(scene.config().theme.fonts.numeric);
            const auto pill = std::ranges::find_if(scene.painter.runs(), [&](const auto &run) {
                return !run.icon && run.text == expected_pill && std::abs(run.box.y - numeric_lbl->box.y) < 30.f;
            });
            REQUIRE(pill != scene.painter.runs().end());
            scene.click(*pill, 1180, 760);
            REQUIRE(scene.ui.modal_open());
        };
        open_numeric_picker();

        const auto *apply = scene.find("Apply"), *all_chip = scene.find("All");
        REQUIRE(apply != nullptr);
        REQUIRE(all_chip != nullptr);
        const float list_top = all_chip->box.bottom(), footer_y = apply->box.y;
        const auto filtered = scene.type(target, 1180, 760);
        const auto match = std::ranges::find_if(filtered, [&](const auto &run) {
            return !run.icon && run.text == target && run.box.y > list_top && run.box.y < footer_y - 20.f;
        });
        REQUIRE(match != filtered.end());
        // Single-clicking previews the font globally without persisting yet.
        scene.click(*match, 1180, 760);
        CHECK(scene.setting_changes.empty());
        REQUIRE(scene.previewed_fonts.has_value());
        CHECK(scene.previewed_fonts->numeric == target);
        CHECK(scene.ui.modal_open());

        // Closing via the top-right close button reverts the live preview and does not save.
        const auto *close_btn = scene.find("x", true);
        REQUIRE(close_btn != nullptr);
        scene.click(*close_btn, 1180, 760);
        CHECK_FALSE(scene.ui.modal_open());
        CHECK_FALSE(scene.previewed_fonts.has_value());
        CHECK(scene.setting_changes.empty());

        // Pressing Esc while the search box is focused closes in one press and reverts immediately.
        open_numeric_picker();
        const auto filtered_esc = scene.type(target, 1180, 760);
        const auto match_esc = std::ranges::find_if(filtered_esc, [&](const auto &run) {
            return !run.icon && run.text == target && run.box.y > list_top && run.box.y < footer_y - 20.f;
        });
        REQUIRE(match_esc != filtered_esc.end());
        scene.click(*match_esc, 1180, 760);
        REQUIRE(scene.previewed_fonts.has_value());
        const auto *search_icon = scene.find("search", true);
        REQUIRE(search_icon != nullptr);
        scene.click(*search_icon, 1180, 760);
        scene.key(XKB_KEY_Escape, 0, 1180, 760);
        CHECK_FALSE(scene.ui.modal_open());
        CHECK_FALSE(scene.previewed_fonts.has_value());
        CHECK(scene.setting_changes.empty());

        // Clicking outside the modal backdrop also closes and reverts immediately.
        open_numeric_picker();
        const auto filtered_bg = scene.type(target, 1180, 760);
        const auto match_bg = std::ranges::find_if(filtered_bg, [&](const auto &run) {
            return !run.icon && run.text == target && run.box.y > list_top && run.box.y < footer_y - 20.f;
        });
        REQUIRE(match_bg != filtered_bg.end());
        scene.click(*match_bg, 1180, 760);
        REQUIRE(scene.previewed_fonts.has_value());
        scene.click(20.f, 20.f, 1180, 760);
        CHECK_FALSE(scene.ui.modal_open());
        CHECK_FALSE(scene.previewed_fonts.has_value());
        CHECK(scene.setting_changes.empty());

        // Reopen, pick the font, verify filter scroll reset, and persist via Enter even after clicking rows/filters.
        open_numeric_picker();
        const auto filtered2 = scene.type(target, 1180, 760);
        const auto match2 = std::ranges::find_if(filtered2, [&](const auto &run) {
            return !run.icon && run.text == target && run.box.y > list_top && run.box.y < footer_y - 20.f;
        });
        REQUIRE(match2 != filtered2.end());
        scene.click(*match2, 1180, 760);
        CHECK(scene.setting_changes.empty());
        REQUIRE(scene.previewed_fonts.has_value());
        CHECK(scene.previewed_fonts->numeric == target);

        const auto *clear_btn = scene.find("circle-x", true);
        REQUIRE(clear_btn != nullptr);
        scene.click(*clear_btn, 1180, 760);
        for (int i = 0; i < 6; ++i) {
            scene.wheel(460.f, footer_y - 160.f, 200.f, 1180, 760, 0.05);
        }
        all_chip = scene.find("All");
        REQUIRE(all_chip != nullptr);
        const auto after_filter = scene.click(*all_chip, 1180, 760);
        CHECK(std::ranges::any_of(after_filter, [&](const auto &run) {
            return !run.icon && run.text == "Follow UI font" && run.box.y > list_top && run.box.y < footer_y - 180.f;
        }));
        // Enter still confirms the staged draft even though focus left the search box when clicking rows/filters.
        scene.key(XKB_KEY_Return, 0, 1180, 760);
        CHECK_FALSE(scene.ui.modal_open());
        CHECK_FALSE(scene.previewed_fonts.has_value());
        REQUIRE_FALSE(scene.setting_changes.empty());
        CHECK(scene.setting_changes.back() == Change{"theme.fonts", "numeric", toml_quote(target)});
        scene.config().theme.fonts.numeric = target;

        // Reopen with a saved non-mono font: initial filter switches to All and scrolls to it.
        const auto non_mono = std::ranges::find_if(installed, [](const text::FontInfo &f) {
            return !f.mono;
        });
        if (non_mono != installed.end()) {
            scene.config().theme.fonts.numeric = non_mono->family;
            scene.draw(1180, 760);
            open_numeric_picker();
            const auto non_mono_runs = scene.draw(1180, 760);
            CHECK(std::ranges::any_of(non_mono_runs, [&](const auto &run) {
                return !run.icon && run.text == non_mono->family && run.box.y > list_top && run.box.y < footer_y - 20.f;
            }));
            // Up/Down updates specimen preview even when the pointer rests stationary over the list.
            scene.point(420.f, list_top + 40.f);
            scene.draw(1180, 760);
            const auto after_down = scene.key(XKB_KEY_Down, 0, 1180, 760);
            CHECK(std::ranges::any_of(after_down, [&](const auto &run) {
                return !run.icon && run.text == "Preview";
            }));
            scene.key(XKB_KEY_Escape, 0, 1180, 760);
            CHECK_FALSE(scene.ui.modal_open());
            scene.config().theme.fonts.numeric = target;
        }

        // Reopen with saved font: Reset stages default live preview, Apply saves "".
        scene.draw(1180, 760);
        open_numeric_picker();
        const auto reopened = scene.draw(1180, 760);
        const auto reset = std::ranges::find_if(reopened | std::views::reverse, [&](const auto &run) {
            return !run.icon && run.text == "Reset" && std::abs(run.box.y - footer_y) < 20.f;
        });
        REQUIRE(reset != reopened.rend());
        scene.click(*reset, 1180, 760);
        CHECK(scene.setting_changes.size() == 1);
        REQUIRE(scene.previewed_fonts.has_value());
        CHECK(scene.previewed_fonts->numeric.empty());
        apply = scene.find("Apply");
        REQUIRE(apply != nullptr);
        scene.click(*apply, 1180, 760);
        CHECK_FALSE(scene.ui.modal_open());
        CHECK_FALSE(scene.previewed_fonts.has_value());
        CHECK(scene.setting_changes.back() == Change{"theme.fonts", "numeric", "\"\""});
    }

    SUBCASE("stage pre-caches next and previous large covers, survives browsing eviction, and re-warms after trim or full budget") {
        static constexpr uint8_t webp_bytes[]{
#embed "data/cover.webp"
        };
        test::TempDir dir;
        auto write_cover = [&](std::string_view name) {
            const auto path = dir.path / name;
            std::ofstream out(path, std::ios::binary);
            out.write(reinterpret_cast<const char *>(webp_bytes), sizeof(webp_bytes));
            return path.string();
        };
        std::vector<Track> queue{test::Service::song(0), test::Service::song(1), test::Service::song(2), test::Service::song(3)};
        for (size_t i = 0; i < queue.size(); ++i) {
            queue[i].cover = write_cover(std::format("cover-{}.webp", i));
        }

        Scene scene({.signed_in = false, .dark = true, .queue = queue, .current = 1});
        scene.shell.stage.show(true);
        scene.draw(1180, 760);
        // Each 512x512 cover reserves 1 MiB plus its 64x64 blurred backdrop; all three tracks (current, next, prev) are queued.
        CHECK(scene.shell.images.bytes() >= 3u * 512u * 512u * 4u);
        REQUIRE(scene.wait_until([&] {
            return scene.shell.images.bytes() < 512u * 512u * 4u;
        }));
        // Off-screen preloaded cover is ready immediately (no 240ms fade-in over a blurry thumbnail).
        {
            const auto hit = scene.shell.images.cover(queue[2].cover, 512);
            CHECK(hit.image.ready);
            CHECK_FALSE(hit.loading);
            CHECK(hit.image.ready_at <= scene.now - 1.0);
        }

        // Flood VRAM past the 24 MiB budget with unrelated covers while browsing; Stage keeps next-track art alive.
        scene.shell.stage.show(false);
        const gfx::Image big{1024, 1024, std::vector<uint8_t>(1024u * 1024u * 4u, 180)};
        for (int i = 0; i < 7; ++i) {
            scene.shell.images.put(std::format("https://example.invalid/browse-{}.jpg", i), 1024, big);
        }
        scene.draw(1180, 760);
        scene.draw(1180, 760);
        CHECK(scene.shell.images.bytes() <= (24u << 20));
        {
            const auto kept = scene.shell.images.cover(queue[2].cover, 512);
            CHECK(kept.image.ready);
            CHECK_FALSE(kept.loading);
        }

        // Trimming VRAM while hidden to tray evicts cached textures; the next frame re-warms adjacent covers.
        scene.shell.images.trim_to(1);
        CHECK(scene.shell.images.bytes() == 0);
        scene.draw(1180, 760);
        CHECK(scene.shell.images.bytes() >= 3u * 512u * 512u * 4u);
        REQUIRE(scene.wait_until([&] {
            return scene.shell.images.bytes() < 512u * 512u * 4u;
        }));
        {
            const auto rewarmed = scene.shell.images.cover(queue[2].cover, 512);
            CHECK(rewarmed.image.ready);
            CHECK_FALSE(rewarmed.loading);
        }

        // Even when VRAM sits right at the 24 MiB budget, queueing a new next track urgently preloads it instead of dropping it.
        for (int i = 0; i < 6; ++i) {
            scene.shell.images.put(std::format("https://example.invalid/full-{}.jpg", i), 1024, big);
        }
        scene.draw(1180, 760);
        const size_t full_bytes = scene.shell.images.bytes();
        REQUIRE(full_bytes >= (24u << 20));
        scene.shell.playback.play_next(queue[3]);
        CHECK(scene.shell.images.bytes() >= full_bytes + 512u * 512u * 4u);
        scene.draw(1180, 760);
        const size_t after_evict = scene.shell.images.bytes();
        CHECK(after_evict <= (24u << 20));
        REQUIRE(scene.wait_until([&] {
            return scene.shell.images.bytes() + 512u * 512u * 2u < after_evict;
        }));
        const auto next3 = scene.shell.images.cover(queue[3].cover, 512);
        CHECK(next3.image.ready);
        CHECK_FALSE(next3.loading);
        CHECK(next3.image.ready_at <= scene.now - 1.0);
    }

    SUBCASE("clearing queue resets cover accent instead of leaking previous track") {
        Scene scene({.dark = true});
        const ui::Color fallback{0.5f, 0.5f, 0.6f, 1.f};
        bool moving = false;
        CHECK(scene.shell.accent(1.0, true, moving, fallback) == fallback);

        scene.shell.playback.play({Track{.id = "a", .title = "A", .artist = "X", .cover = "", .source = Source::netease}}, 0);
        CHECK(scene.shell.accent(2.0, true, moving, fallback) != fallback);
        scene.shell.playback.clear();
        CHECK(scene.shell.accent(3.0, true, moving, fallback) == fallback);
        scene.shell.playback.play({Track{.id = "b", .title = "B", .artist = "Y", .cover = "https://example.invalid/cover-b.jpg", .source = Source::netease}}, 0);
        CHECK(scene.shell.accent(4.0, true, moving, fallback) == fallback);
    }
}

TEST_CASE("stage fullscreen mode toggles cleanly via F11, button, Esc, and stage close") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.queue = {test::Service::song(0)}, .current = 0});
    scene.draw();
    REQUIRE_FALSE(scene.shell.stage.open());
    REQUIRE_FALSE(scene.fullscreen);

    // 1. Pressing F11 on a normal page opens Stage in fullscreen; pressing F11 again exits both.
    scene.key(XKB_KEY_F11);
    CHECK(scene.shell.stage.open());
    CHECK(scene.fullscreen);
    CHECK(scene.find("minimize", true) != nullptr);

    scene.key(XKB_KEY_F11);
    CHECK_FALSE(scene.fullscreen);
    CHECK_FALSE(scene.shell.stage.open());

    // 2. Opening Stage first, then clicking the fullscreen button, keeps Stage open when Esc exits fullscreen.
    scene.shell.stage.show(true);
    scene.draw();
    const auto *enter_btn = scene.find("maximize", true);
    REQUIRE(enter_btn != nullptr);
    scene.click(*enter_btn);
    CHECK(scene.fullscreen);
    CHECK(scene.shell.stage.open());

    scene.key(XKB_KEY_Escape);
    CHECK_FALSE(scene.fullscreen);
    CHECK(scene.shell.stage.open());

    scene.key(XKB_KEY_Escape);
    CHECK_FALSE(scene.shell.stage.open());

    // 2b. Esc dismisses an open Queue panel before closing Stage, and also dismisses Queue on a regular page.
    scene.shell.stage.show(true);
    scene.shell.panel.show(SidePanel::Kind::queue);
    scene.draw();
    REQUIRE(scene.shell.stage.open());
    REQUIRE(scene.shell.panel.kind() == SidePanel::Kind::queue);
    scene.key(XKB_KEY_Escape);
    CHECK(scene.shell.panel.kind() == SidePanel::Kind::none);
    CHECK(scene.shell.stage.open());
    scene.key(XKB_KEY_Escape);
    CHECK_FALSE(scene.shell.stage.open());

    scene.shell.panel.show(SidePanel::Kind::queue);
    scene.draw();
    REQUIRE(scene.shell.panel.kind() == SidePanel::Kind::queue);
    scene.key(XKB_KEY_Escape);
    CHECK(scene.shell.panel.kind() == SidePanel::Kind::none);

    // 3. Closing Stage while fullscreen exits fullscreen too.
    scene.key(XKB_KEY_F11);
    REQUIRE(scene.fullscreen);
    REQUIRE(scene.shell.stage.open());
    scene.shell.stage.show(false);
    scene.draw();
    CHECK_FALSE(scene.shell.stage.open());
    CHECK_FALSE(scene.fullscreen);

    // 4. Compositor fullscreen rejection or external WM exit reconciles Stage state so the next F11 enters fullscreen.
    scene.reject_fullscreen = true;
    scene.key(XKB_KEY_F11);
    CHECK(scene.shell.stage.open());
    CHECK_FALSE(scene.fullscreen);
    CHECK(scene.find("maximize", true) != nullptr);

    scene.reject_fullscreen = false;
    scene.key(XKB_KEY_F11);
    CHECK(scene.shell.stage.open());
    CHECK(scene.fullscreen);
    CHECK(scene.find("minimize", true) != nullptr);

    scene.fullscreen = false;
    scene.shell.stage.on_window_configure(false);
    scene.draw();
    CHECK(scene.shell.stage.open());
    CHECK(scene.find("maximize", true) != nullptr);
    scene.key(XKB_KEY_F11);
    CHECK(scene.fullscreen);
    CHECK(scene.shell.stage.open());
}

TEST_CASE("stage lyric card selection previews and exports PNG to clipboard and Pictures directory") {
    gfx::select_driver(GpuChoice::integrated);
    Track song0 = test::Service::song(0);
    song0.cover = "https://example.invalid/cover-0.jpg";
    Scene scene({.queue = {song0, test::Service::song(1)}, .current = 0});
    scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "", .level = "lossless"};
    };
    scene.service.on_lyrics = [](Track track) -> Task<Result<std::vector<LyricLine>>> {
        if (track.id == "song-1") {
            co_return std::vector<LyricLine>{{0.0, "Second track line", "", ""}};
        }
        co_return std::vector<LyricLine>{
            {0.0, "Midnight platform lights", "午夜月台的灯火", "mayonaka no akari"},
            {4.0, "Paper planes over the bay", "海湾上空的纸飞机", ""},
            {8.0, "Quiet static on the wire", "线路上轻柔的杂音", ""},
        };
    };
    // Seed only a 64px thumbnail first so 512px cover and blurred backdrop are still loading.
    const gfx::Image thumb{64, 64, std::vector<uint8_t>(64u * 64u * 4u, 90)};
    scene.shell.images.put(song0.cover, 64, thumb);

    scene.shell.playback.jump(0);
    scene.shell.stage.show(true);
    scene.draw();
    const auto stage_runs = scene.draw();
    REQUIRE(drew(stage_runs, "Midnight platform lights"));

    // 1. A right-click menu opened before a track change does not start selection on the next song's lyrics.
    const auto *line0 = scene.find("Midnight platform lights");
    REQUIRE(line0 != nullptr);
    const auto stale_menu = scene.click(line0->box.x + 12, line0->box.y + 8, 1180, 760, BTN_RIGHT);
    REQUIRE(drew(stale_menu, "Share lyric card"));
    const auto *stale_share = scene.find("Share lyric card");
    REQUIRE(stale_share != nullptr);
    scene.shell.playback.jump(1);
    scene.click(*stale_share);
    CHECK_FALSE(scene.shell.stage.selecting());
    scene.shell.playback.jump(0);
    scene.draw();

    // 2. Right-click a lyric line -> Share lyric card enters selection mode and stays visible in compact viewports.
    line0 = scene.find("Midnight platform lights");
    REQUIRE(line0 != nullptr);
    const auto menu = scene.click(line0->box.x + 12, line0->box.y + 8, 1180, 760, BTN_RIGHT);
    REQUIRE(drew(menu, "Share lyric card"));
    const auto *share_item = scene.find("Share lyric card");
    REQUIRE(share_item != nullptr);
    const auto selecting = scene.click(*share_item);
    CHECK(scene.shell.stage.selecting());
    CHECK(drew(selecting, "1 / 10 selected"));
    CHECK(drew(scene.draw(720, 480), "Midnight platform lights"));
    scene.draw(1180, 760);

    // Select a second line and open the live preview modal.
    const auto *line2 = scene.find("Quiet static on the wire");
    REQUIRE(line2 != nullptr);
    const auto picked_two = scene.click(*line2);
    CHECK(drew(picked_two, "2 / 10 selected"));

    const auto *create_btn = scene.find("Create card");
    REQUIRE(create_btn != nullptr);
    const auto modal_runs = scene.click(*create_btn);
    REQUIRE(scene.ui.modal_open());
    CHECK(drew(modal_runs, "Lyric card"));
    CHECK(drew(modal_runs, "Copy image"));
    CHECK(drew(modal_runs, "Save image"));

    // Export buttons stay disabled until the 512px cover and blurred backdrop finish loading.
    const auto *copy_btn = scene.find("Copy image");
    REQUIRE(copy_btn != nullptr);
    scene.click(*copy_btn);
    CHECK(scene.ui.modal_open());
    CHECK_FALSE(scene.copied_data.has_value());

    std::vector<uint8_t> warm_px(64u * 64u * 4u);
    for (size_t i = 0; i < warm_px.size(); i += 4) {
        warm_px[i + 0] = 220;
        warm_px[i + 1] = 90;
        warm_px[i + 2] = 40;
        warm_px[i + 3] = 255;
    }
    const gfx::Image full_cover{64, 64, warm_px};
    scene.shell.images.put(song0.cover, 512, full_cover);
    scene.shell.images.put(song0.cover, 0, thumb);
    scene.draw();

    // 3. Copy PNG asynchronously to clipboard; clipboard commits immediately with click serial without another frame.
    scene.input_serial = 777;
    copy_btn = scene.find("Copy image");
    REQUIRE(copy_btn != nullptr);
    scene.click(*copy_btn);
    // Dismiss this preview and begin a new selection before the old export completes.
    scene.key(XKB_KEY_Escape);
    REQUIRE_FALSE(scene.ui.modal_open());
    scene.shell.stage.start_selection(1);
    REQUIRE(scene.wait_until([&] {
        return scene.copied_data.has_value();
    }));
    CHECK(scene.copied_data->serial == 777);
    CHECK(drew(scene.last_offscreen_runs, "Midnight platform lights"));
    CHECK(drew(scene.last_offscreen_runs, "Quiet static on the wire"));
    CHECK(drew(scene.last_offscreen_runs, song0.title));
    CHECK(drew(scene.last_offscreen_runs, "Lyren"));

    std::string err;
    const auto &bytes = scene.copied_data->bytes;
    const gfx::Image copied = gfx::decode_fit({reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()}, 4096, err);
    CHECK(err.empty());
    REQUIRE(copied.w == 880);
    REQUIRE(copied.h > 900);
    REQUIRE(copied.px.size() == static_cast<size_t>(copied.w) * copied.h * 4u);
    // Dark card background corner is dark and opaque; cover interior carries the uploaded warm-red art.
    CHECK(copied.px[0] < 80);
    CHECK(copied.px[3] == 255);
    const uint8_t *cov_px = copied.px.data() + (static_cast<size_t>(300) * copied.w + 300) * 4u;
    CHECK(cov_px[0] > 180);
    CHECK(cov_px[2] < 80);
    CHECK(cov_px[3] == 255);

    scene.draw();
    CHECK_FALSE(scene.ui.modal_open());
    CHECK(scene.shell.stage.selecting());
    scene.key(XKB_KEY_Escape);
    if (scene.ui.needs_redraw()) {
        scene.draw();
    }

    // 4. Save PNG twice to XDG_PICTURES_DIR/Lyren/ and verify exclusive creation produces two distinct files.
    test::TempDir temp_pics;
    test::ScopedEnv pictures("XDG_PICTURES_DIR", temp_pics.path.c_str());
    const auto out_dir = temp_pics.path / "Lyren";
    auto saved_files = [&] {
        std::vector<std::filesystem::path> files;
        if (std::filesystem::is_directory(out_dir)) {
            for (const auto &entry : std::filesystem::directory_iterator(out_dir)) {
                if (entry.path().extension() == ".png" && entry.path().filename().string().starts_with("lyren-lyrics-")) {
                    files.push_back(entry.path());
                }
            }
        }
        return files;
    };

    for (size_t expected = 1; expected <= 2; ++expected) {
        scene.shell.stage.start_selection(0);
        scene.draw();
        REQUIRE(scene.shell.stage.selecting());
        create_btn = scene.find("Create card");
        REQUIRE(create_btn != nullptr);
        scene.click(*create_btn);
        const auto *save_btn = scene.find("Save image");
        REQUIRE(save_btn != nullptr);
        scene.click(*save_btn);
        REQUIRE(scene.wait_until([&] {
            return !scene.shell.stage.selecting() && saved_files().size() == expected;
        }));
        scene.draw();
        CHECK_FALSE(scene.ui.modal_open());
        if (scene.ui.needs_redraw()) {
            scene.draw();
        }
    }

    const auto files = saved_files();
    REQUIRE(files.size() == 2);
    std::ifstream in(files[0], std::ios::binary);
    const std::string disk_png{std::istreambuf_iterator<char>(in), {}};
    const gfx::Image saved_img = gfx::decode_fit({reinterpret_cast<const uint8_t *>(disk_png.data()), disk_png.size()}, 4096, err);
    CHECK(err.empty());
    REQUIRE(saved_img.w == 880);
    REQUIRE(saved_img.h > 900);
    REQUIRE(saved_img.px.size() == static_cast<size_t>(saved_img.w) * saved_img.h * 4u);
    CHECK(saved_img.px[0] < 80);
    CHECK(saved_img.px[3] == 255);

    // 5. Esc exits selection mode without closing Stage, and track switch clears selection mode.
    scene.shell.stage.start_selection(0);
    scene.draw();
    REQUIRE(scene.shell.stage.selecting());
    scene.key(XKB_KEY_Escape);
    CHECK_FALSE(scene.shell.stage.selecting());
    CHECK(scene.shell.stage.open());

    scene.shell.stage.start_selection(0);
    scene.draw();
    REQUIRE(scene.shell.stage.selecting());
    scene.shell.playback.play({test::Service::song(1)}, 0);
    scene.draw();
    CHECK_FALSE(scene.shell.stage.selecting());
}

TEST_CASE("customizable shortcuts, single-key toggle, and CLI copy") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.queue = {test::Service::song(0), test::Service::song(1)}, .current = 0});
    scene.draw();

    // 1. Shortcuts modal shows CLI remote commands with one-click copy and supports interactive keybinding & conflict resolution.
    const auto sc_modal = scene.key(XKB_KEY_question);
    REQUIRE(scene.ui.modal_open());
    CHECK(drew(sc_modal, "Single-key shortcuts"));
    CHECK(drew(sc_modal, "lyren --toggle"));
    CHECK(drew(sc_modal, "lyren --lyrics"));

    const auto *cli_toggle = scene.find("lyren --toggle");
    REQUIRE(cli_toggle != nullptr);
    scene.click(*cli_toggle);
    REQUIRE(scene.ui.copy.has_value());
    CHECK(*scene.ui.copy == "lyren --toggle");
    scene.ui.copy.reset();

    // Click Mute keycap ("M") -> enters "Press keys..." -> same-frame [Control_L, Esc] cancels recording WITHOUT closing the modal.
    const auto *mute_cap = scene.find("M");
    REQUIRE(mute_cap != nullptr);
    const auto rec_runs = scene.click(*mute_cap);
    CHECK(drew(rec_runs, "Press keys..."));
    scene.keys({
        {.keysym = XKB_KEY_Control_L, .mods = wl::mod_ctrl, .pressed = true},
        {.keysym = XKB_KEY_Escape, .mods = 0, .pressed = true},
    });
    CHECK(scene.ui.modal_open());
    CHECK_FALSE(drew(scene.draw(), "Press keys..."));

    // Pressing Ctrl+Q while the shortcuts modal is open (but NOT recording) still triggers application quit.
    scene.key(XKB_KEY_q, wl::mod_ctrl);
    CHECK(scene.quit_calls == 1);

    // Reserved structural shortcuts (e.g. Alt+Left) are rejected with a toast and leave the binding unchanged.
    scene.setting_changes.clear();
    mute_cap = scene.find("M");
    REQUIRE(mute_cap != nullptr);
    scene.click(*mute_cap);
    const auto reserved_runs = scene.key(XKB_KEY_Left, wl::mod_alt);
    CHECK(drew(reserved_runs, "This shortcut is reserved"));
    CHECK(scene.setting_changes.empty());

    // Pressing Ctrl+Q WHILE recording captures Ctrl+Q instead of quitting the app.
    mute_cap = scene.find("M");
    REQUIRE(mute_cap != nullptr);
    scene.click(*mute_cap);
    scene.key(XKB_KEY_q, wl::mod_ctrl);
    CHECK(scene.quit_calls == 1);
    REQUIRE(scene.setting_changes.size() == 2);
    CHECK(scene.setting_changes[0] == std::tuple<std::string, std::string, std::string>{"shortcuts", "mute", "\"Ctrl+Q\""});
    CHECK(scene.setting_changes[1] == std::tuple<std::string, std::string, std::string>{"shortcuts", "quit", "\"\""});

    // Rebind Mute using same-frame [Control_L, Shift_L, Ctrl+Shift+M], then rebind Queue to the same chord (conflict clears Mute).
    scene.setting_changes.clear();
    mute_cap = scene.find("M");
    REQUIRE(mute_cap != nullptr);
    scene.click(*mute_cap);
    scene.keys({
        {.keysym = XKB_KEY_Control_L, .mods = wl::mod_ctrl, .pressed = true},
        {.keysym = XKB_KEY_Shift_L, .mods = wl::mod_ctrl | wl::mod_shift, .pressed = true},
        {.keysym = XKB_KEY_m, .mods = wl::mod_ctrl | wl::mod_shift, .pressed = true},
    });
    REQUIRE(scene.setting_changes.size() == 1);
    CHECK(scene.setting_changes.back() == std::tuple<std::string, std::string, std::string>{"shortcuts", "mute", "\"Ctrl+Shift+M\""});
    scene.config().shortcuts.mute = "Ctrl+Shift+M";
    scene.shell.reload_shortcuts();
    scene.draw();

    scene.setting_changes.clear();
    const auto *queue_cap = scene.find("Q");
    REQUIRE(queue_cap != nullptr);
    scene.click(*queue_cap);
    scene.key(XKB_KEY_m, wl::mod_ctrl | wl::mod_shift);
    REQUIRE(scene.setting_changes.size() == 2);
    CHECK(scene.setting_changes[0] == std::tuple<std::string, std::string, std::string>{"shortcuts", "queue", "\"Ctrl+Shift+M\""});
    CHECK(scene.setting_changes[1] == std::tuple<std::string, std::string, std::string>{"shortcuts", "mute", "\"\""});
    scene.config().shortcuts.queue = "Ctrl+Shift+M";
    scene.config().shortcuts.mute.clear();

    scene.ui.close_modal();
    scene.draw();

    // 2. Rebinding Mute to Ctrl+F while search stays "/" dispatches Mute instead of focusing search.
    scene.config().shortcuts.mute = "Ctrl+F";
    scene.shell.reload_shortcuts();
    const bool muted_before = scene.shell.playback.muted();
    scene.key(XKB_KEY_f, wl::mod_ctrl);
    CHECK(scene.shell.playback.muted() != muted_before);
    CHECK(scene.ui.focus != scene.ui.id("search"));
    scene.config().shortcuts.mute.clear();

    // 3. Disabling single-key shortcuts suppresses single keys (D, L, /, ?) while keeping F11, Ctrl+F, Ctrl+Q, and rebound Ctrl+Shift+M.
    scene.config().shortcuts.single_key = false;
    scene.shell.reload_shortcuts();
    const auto no_single_runs = scene.draw();
    CHECK(drew(no_single_runs, "Ctrl+F"));
    CHECK_FALSE(drew(no_single_runs, "/"));

    scene.key(XKB_KEY_d);
    CHECK_FALSE(scene.shell.desktop.enabled());
    scene.key(XKB_KEY_question);
    CHECK_FALSE(scene.ui.modal_open());

    scene.key(XKB_KEY_m, wl::mod_ctrl | wl::mod_shift);
    CHECK(scene.shell.panel.kind() == SidePanel::Kind::queue);
    scene.key(XKB_KEY_F11);
    CHECK(scene.fullscreen);
    scene.key(XKB_KEY_F11);
    CHECK_FALSE(scene.fullscreen);
    scene.key(XKB_KEY_q, wl::mod_ctrl);
    CHECK(scene.quit_calls == 2);
}

TEST_CASE("tray popup anchors cleanly around screen edges, controls playback, and dismisses on Esc or outside press") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.queue = {test::Service::song(0), test::Service::song(1)}, .current = 0});
    scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "", .level = "lossless"};
    };
    scene.draw();
    TrayMenu menu(scene.shell);
    ui::Ui tray_ui;
    double now = 1.0;

    auto frame = [&](float w, float h, ui::FrameInput input = {}) {
        now += 1.0;
        scene.painter.begin(1, 0, 0);
        tray_ui.begin(scene.painter, scene.theme(), w, h, now, input);
        const auto action = menu.draw(tray_ui, w, h);
        tray_ui.end();
        input.consumed();
        return action;
    };
    auto click_at = [&](float x, float y, uint32_t button = BTN_LEFT) {
        ui::FrameInput in{.x = x, .y = y, .inside = true};
        in.actions = {{.x = x, .y = y, .button = button, .press = true}, {.x = x, .y = y, .button = button, .press = false}};
        return frame(1920, 1080, std::move(in));
    };
    auto click_run = [&](const ui::Painter::Run &run) {
        return click_at(run.box.x + run.box.w * 0.5f, run.box.y + run.box.h * 0.5f);
    };

    // 1. Smart positioning: bottom-right opens above and clamps inside right margin; top opens below; left dock opens right.
    menu.open(1860, 1060, true, now);
    CHECK(frame(1920, 1080) == TrayMenu::Action::none);
    CHECK(menu.card_rect().bottom() < 1060);
    CHECK(menu.card_rect().right() <= 1920 - 12);
    CHECK(menu.card_rect().x >= 12);

    menu.open(1860, 20, true, now);
    CHECK(frame(1920, 1080) == TrayMenu::Action::none);
    CHECK(menu.card_rect().y > 20);
    CHECK(menu.card_rect().right() <= 1920 - 12);

    menu.open(24, 540, true, now);
    CHECK(frame(1920, 1080) == TrayMenu::Action::none);
    CHECK(menu.card_rect().x > 24);

    // 2. Live controls keep the popup open while mutating playback and icon-only toggle state.
    menu.open(1860, 1060, true, now);
    CHECK(frame(1920, 1080) == TrayMenu::Action::none);
    CHECK(drew(scene.painter.runs(), test::Service::song(0).title));

    const auto *mode_btn = scene.find("repeat", true);
    REQUIRE(mode_btn != nullptr);
    CHECK(click_run(*mode_btn) == TrayMenu::Action::none);
    CHECK(scene.shell.playback.mode() == PlayMode::one);

    const auto *next_btn = scene.find("skip-forward-fill", true);
    REQUIRE(next_btn != nullptr);
    CHECK(click_run(*next_btn) == TrayMenu::Action::none);
    CHECK(scene.shell.playback.index() == 1);
    CHECK(frame(1920, 1080) == TrayMenu::Action::none);

    const auto *lyrics_btn = scene.find("captions", true);
    REQUIRE(lyrics_btn != nullptr);
    CHECK(click_run(*lyrics_btn) == TrayMenu::Action::none);
    CHECK(scene.shell.desktop.enabled());

    // 3. Closing actions return the expected action.
    const auto *title_lbl = scene.find(test::Service::song(1).title);
    REQUIRE(title_lbl != nullptr);
    CHECK(click_run(*title_lbl) == TrayMenu::Action::show_window);

    const auto *quit_btn = scene.find("log-out", true);
    REQUIRE(quit_btn != nullptr);
    CHECK(click_run(*quit_btn) == TrayMenu::Action::quit);

    // 4. Dismissal: Esc and outside press dismiss, while stray release outside (e.g. from the right-click that opened the menu) does not.
    {
        ui::FrameInput esc;
        esc.keys.push_back({.keysym = XKB_KEY_Escape, .pressed = true});
        CHECK(frame(1920, 1080, std::move(esc)) == TrayMenu::Action::dismiss);
    }
    {
        ui::FrameInput stray_release{.x = 20, .y = 20, .inside = true};
        stray_release.actions.push_back({.x = 20, .y = 20, .button = BTN_RIGHT, .press = false});
        CHECK(frame(1920, 1080, std::move(stray_release)) == TrayMenu::Action::none);
    }
    {
        ui::FrameInput outside_press{.x = 20, .y = 20, .inside = true};
        outside_press.actions.push_back({.x = 20, .y = 20, .button = BTN_LEFT, .press = true});
        CHECK(frame(1920, 1080, std::move(outside_press)) == TrayMenu::Action::dismiss);
    }
}

TEST_CASE("multi-frame clicks on hover-revealed row controls succeed without vanishing") {
    test::Scene scene({.motion = 0});
    scene.shell.browser.open(Page::playlist, scene.shell.library.shelf(Source::netease).playlists.front());
    scene.draw();

    // 1. Track list unliked heart button pressed on frame 1, held across frame 2, released on frame 3.
    const Track target = test::Service::song(2);
    REQUIRE_FALSE(scene.shell.library.liked(target));
    const auto *row_title = scene.find(target.title);
    REQUIRE(row_title != nullptr);
    const float row_x = row_title->box.x, row_y = row_title->box.y + row_title->box.h * 0.5f;
    scene.point(row_x + 20.f, row_y);
    scene.draw();
    const ui::Painter::Run *heart = nullptr;
    for (const auto &run : scene.painter.runs()) {
        if (run.icon && run.text == "heart" && std::abs((run.box.y + run.box.h * 0.5f) - row_y) < 20.f && run.box.x > 600.f) {
            heart = &run;
            break;
        }
    }
    REQUIRE(heart != nullptr);
    const float hx = heart->box.x + heart->box.w * 0.5f, hy = heart->box.y + heart->box.h * 0.5f;
    scene.button(hx, hy, true, 1180, 760, 0.016);
    scene.move(hx, hy, true, 1180, 760, 0.016);
    CHECK(std::ranges::any_of(scene.painter.runs(), [&](const ui::Painter::Run &r) {
        return r.icon && r.text == "heart" && std::abs((r.box.y + r.box.h * 0.5f) - row_y) < 20.f && r.box.x > 600.f;
    }));
    scene.button(hx, hy, false, 1180, 760, 0.016);
    scene.draw();
    CHECK(scene.shell.library.liked(target));

    // 2. Track list play button pressed on frame 1, held across frame 2, released on frame 3.
    std::string played_id;
    scene.service.on_stream = [&](Track track, Quality) -> Task<Result<Stream>> {
        played_id = track.id;
        co_return Stream{.url = "http://127.0.0.1:1/test.mp3"};
    };
    const ui::Painter::Run *play = nullptr;
    scene.point(row_x + 20.f, row_y);
    scene.draw();
    for (const auto &run : scene.painter.runs()) {
        if (run.icon && run.text == "play-fill" && std::abs((run.box.y + run.box.h * 0.5f) - row_y) < 20.f && run.box.x < row_x) {
            play = &run;
            break;
        }
    }
    REQUIRE(play != nullptr);
    const float px = play->box.x + play->box.w * 0.5f, py = play->box.y + play->box.h * 0.5f;
    scene.button(px, py, true, 1180, 760, 0.016);
    scene.move(px, py, true, 1180, 760, 0.016);
    CHECK(std::ranges::any_of(scene.painter.runs(), [&](const ui::Painter::Run &r) {
        return r.icon && r.text == "play-fill" && std::abs((r.box.y + r.box.h * 0.5f) - row_y) < 20.f && r.box.x < row_x;
    }));
    scene.button(px, py, false, 1180, 760, 0.016);
    scene.draw();
    CHECK(played_id == target.id);
    REQUIRE(scene.shell.playback.current() != nullptr);
    CHECK(same(*scene.shell.playback.current(), target));

    // 3. Search history popover delete button pressed across multiple frames actually removes the entry.
    scene.shell.browser.query = "Dreamscape";
    scene.shell.browser.search();
    scene.shell.browser.query.clear();
    scene.draw();
    const auto *search = scene.find("Search music");
    REQUIRE(search != nullptr);
    scene.click(*search);
    const auto *hist = scene.find("Dreamscape");
    REQUIRE(hist != nullptr);
    const float hist_y = hist->box.y + hist->box.h * 0.5f;
    scene.point(hist->box.x + 20.f, hist_y);
    scene.draw();
    const ui::Painter::Run *del = nullptr;
    for (const auto &run : scene.painter.runs()) {
        if (run.icon && run.text == "x" && std::abs((run.box.y + run.box.h * 0.5f) - hist_y) < 16.f) {
            del = &run;
            break;
        }
    }
    REQUIRE(del != nullptr);
    const float dx = del->box.x + del->box.w * 0.5f, dy = del->box.y + del->box.h * 0.5f;
    scene.button(dx, dy, true, 1180, 760, 0.016);
    scene.move(dx, dy, true, 1180, 760, 0.016);
    scene.button(dx, dy, false, 1180, 760, 0.016);
    scene.draw();
    CHECK(scene.shell.browser.suggestions().empty());
}

TEST_CASE("context menu clamps height and scrolls to reach bottom items on short windows") {
    test::Scene scene({.motion = 0});
    scene.draw(720, 480);

    bool picked_last = false;
    std::vector<ui::MenuItem> items;
    for (int i = 0; i < 18; ++i) {
        items.push_back({"music", std::format("Action {:02d}", i), [i, &picked_last] {
                             if (i == 17) {
                                 picked_last = true;
                             }
                         }});
    }
    scene.ui.open_menu(240, 200, std::move(items));
    scene.draw(720, 480);

    const auto *first = scene.find("Action 00");
    REQUIRE(first != nullptr);
    CHECK(first->box.y >= 4.f);
    CHECK(scene.find("Action 17") == nullptr); // scrolled below viewport until user scrolls down

    // Scroll menu to bottom and click the final item.
    for (int k = 0; k < 6; ++k) {
        scene.wheel(280, 240, 180.f, 720, 480);
    }
    scene.draw(720, 480);
    const auto *last = scene.find("Action 17");
    REQUIRE(last != nullptr);
    CHECK(last->box.bottom() <= 476.f);
    scene.click(*last, 720, 480);
    CHECK(picked_last);
}

TEST_CASE("picture lightbox resizes to stay inside shrinking windows") {
    test::Scene scene({.motion = 0});
    scene.draw(1180, 760);
    scene.shell.dialogs.show_picture(scene.ui, "", 1.6f);
    scene.draw(1180, 760);
    // Shrink to minimum window size and verify the lightbox fits cleanly inside with backdrop clickable outside.
    scene.draw(720, 480);
    scene.draw(720, 480);
    CHECK(scene.ui.modal_open());
    // Clicking the outer corner (6, 6) hits the dimmed backdrop and closes the modal (proving the image did not overflow it).
    scene.click(6, 6, 720, 480);
    CHECK_FALSE(scene.ui.modal_open());
}

TEST_CASE("text_area wraps mixed ASCII and CJK cleanly and IME preedit stays outside reversed selection") {
    test::Scene scene({.motion = 0});
    ui::Ui box_ui;
    double now = 1.0;

    // 1. Mixed ASCII + CJK multiline wrap should keep CJK text on line 0 instead of stranding "Line 2: " alone.
    std::string area_text = "Line 2: 第二行中文输入测试用来验证自动换行效果";
    {
        ui::FrameInput in{};
        scene.painter.begin(1, 0, 0);
        box_ui.begin(scene.painter, scene.theme(), 400, 300, now, in);
        box_ui.text_area(box_ui.id("ta"), {20, 20, 220, 120}, area_text, "");
        box_ui.end();
    }
    const auto *first_line = scene.find("Line 2:", false);
    // Exact match "Line 2:" or "Line 2: " alone would mean the CJK text got stranded onto line 2.
    CHECK(first_line == nullptr);
    bool found_mixed_line = false;
    for (const auto &run : scene.painter.runs()) {
        if (!run.icon && run.text.starts_with("Line 2: ") && run.text.contains("第二")) {
            found_mixed_line = true;
            break;
        }
    }
    CHECK(found_mixed_line);

    // 2. Single-line text_box with right-to-left selection + IME preedit must shift selection past preedit instead of covering it.
    std::string input_text = "abcdef";
    const ui::Id tid = box_ui.id("tb");
    box_ui.focus = tid;
    // Focus, move to end, then Shift+Left 3 times so anchor=6, cursor=3 (cursor == lo()).
    {
        ui::FrameInput in{};
        in.keys.push_back({.keysym = XKB_KEY_End, .pressed = true});
        for (int i = 0; i < 3; ++i) {
            in.keys.push_back({.keysym = XKB_KEY_Left, .mods = wl::mod_shift, .pressed = true});
        }
        in.preedit = "zhong";
        in.preedit_cursor = 5;
        now += 0.1;
        scene.painter.begin(1, 0, 0);
        box_ui.begin(scene.painter, scene.theme(), 400, 300, now, in);
        box_ui.text_box(tid, {20, 20, 280, 36}, input_text, "");
        box_ui.end();
    }
    // Check primitives directly: the selection highlight (accent alpha 0.35) must start at or after the end of the 1px preedit underline!
    float preedit_right = -1.f, sel_left = -1.f;
    for (const auto &prim : scene.painter.prims()) {
        if (prim.info[0] == std::to_underlying(gfx::Kind::rect) && std::abs(prim.rect[3] - 1.f) < 0.1f && prim.rect[2] > 10.f) {
            preedit_right = prim.rect[0] + prim.rect[2];
        }
        if (prim.info[0] == std::to_underlying(gfx::Kind::rect) && prim.rect[3] > 10.f && prim.rect[3] < 30.f && std::abs(prim.color[3] - 0.35f) < 0.05f) {
            sel_left = prim.rect[0];
        }
    }
    REQUIRE(preedit_right > 0.f);
    REQUIRE(sel_left > 0.f);
    CHECK(sel_left >= preedit_right - 0.5f);
}

TEST_CASE("context menu fades out non-interactively on close and replaces cleanly on submenu open") {
    test::Scene scene({.motion = 1});
    scene.draw_dt(1180, 760, 0.016);

    bool main_fired = false, sub_fired = false;
    auto open_root = [&] {
        std::vector<ui::MenuItem> items;
        items.push_back({"music", "Open submenu", [&] {
                             main_fired = true;
                             std::vector<ui::MenuItem> sub;
                             sub.push_back({"check", "Submenu action", [&] {
                                                sub_fired = true;
                                            }});
                             scene.ui.open_menu(300, 240, std::move(sub));
                         }});
        items.push_back({});
        items.push_back({"trash", "Second action", [] {}});
        scene.ui.open_menu(240, 220, std::move(items));
    };

    // 1. Escape sets menu_open() false immediately while keeping items fading out non-interactively over ~120ms.
    open_root();
    scene.draw_dt(1180, 760, 0.25);
    REQUIRE(scene.ui.menu_open());
    REQUIRE(scene.find("Second action") != nullptr);

    {
        ui::FrameInput esc;
        esc.keys.push_back({.keysym = XKB_KEY_Escape, .pressed = true});
        scene.step(1180, 760, esc, 0.016);
    }
    CHECK_FALSE(scene.ui.menu_open());
    scene.draw_dt(1180, 760, 0.05);
    // Mid-exit: menu text is still rendered (fading out), and clicking an underlying button is NOT blocked by it.
    CHECK(scene.find("Second action") != nullptr);
    CHECK(scene.ui.animating());
    // After 120ms exit completes, menu items vanish cleanly.
    scene.draw_dt(1180, 760, 0.12);
    CHECK(scene.find("Second action") == nullptr);

    // 2. Clicking a menu item that opens a submenu replaces the menu cleanly instead of fading it away.
    open_root();
    scene.draw_dt(1180, 760, 0.25);
    const auto *sub_item = scene.find("Open submenu");
    REQUIRE(sub_item != nullptr);
    {
        const float cx = sub_item->box.x + sub_item->box.w * 0.5f, cy = sub_item->box.y + sub_item->box.h * 0.5f;
        ui::FrameInput click{.x = cx, .y = cy, .inside = true};
        click.actions = {{.x = cx, .y = cy, .button = BTN_LEFT, .press = true}, {.x = cx, .y = cy, .button = BTN_LEFT, .press = false}};
        scene.step(1180, 760, click, 0.016);
    }
    CHECK(main_fired);
    CHECK(scene.ui.menu_open());
    scene.draw_dt(1180, 760, 0.25);
    const auto *leaf = scene.find("Submenu action");
    REQUIRE(leaf != nullptr);
    {
        const float cx = leaf->box.x + leaf->box.w * 0.5f, cy = leaf->box.y + leaf->box.h * 0.5f;
        ui::FrameInput click{.x = cx, .y = cy, .inside = true};
        click.actions = {{.x = cx, .y = cy, .button = BTN_LEFT, .press = true}, {.x = cx, .y = cy, .button = BTN_LEFT, .press = false}};
        scene.step(1180, 760, click, 0.016);
    }
    CHECK(sub_fired);
    CHECK_FALSE(scene.ui.menu_open());
    // Clicked row still renders during its exit fade (not collapsed into a separator after moving action).
    scene.draw_dt(1180, 760, 0.05);
    CHECK(scene.find("Submenu action") != nullptr);
    scene.draw_dt(1180, 760, 0.12);
    CHECK(scene.find("Submenu action") == nullptr);
}

TEST_CASE("slider springs on external jump while tracking drags immediately, and icon_button animates active color") {
    test::Scene scene({.motion = 1});
    ui::Ui wui;
    double now = 1.0;
    float val = 0.8f;
    bool active = false;

    auto draw_widgets = [&](ui::FrameInput in, double dt) {
        now += dt;
        scene.painter.begin(1, 0, 0);
        wui.begin(scene.painter, scene.theme(), 400, 200, now, in);
        wui.slider(wui.id("vol"), {20, 40, 200, 20}, val, true);
        wui.icon_button(wui.id("tog"), {260, 34, 32, 32}, "list-music", 18, active);
        wui.end();
    };
    auto slider_fill_w = [&] {
        for (const auto &pr : scene.painter.prims()) {
            if (pr.info[0] == std::to_underlying(gfx::Kind::wave) && std::abs(pr.rect[0] - 20.f) < 0.5f && pr.rect[1] >= 30.f && pr.rect[1] <= 60.f) {
                return pr.uv[0];
            }
        }
        return -1.f;
    };
    auto icon_color = [&] {
        for (const auto &pr : scene.painter.prims()) {
            if (pr.info[0] == std::to_underlying(gfx::Kind::glyph) && pr.rect[0] >= 260.f && pr.rect[0] <= 292.f) {
                return ui::Color{pr.color[0], pr.color[1], pr.color[2], pr.color[3]};
            }
        }
        return ui::Color{};
    };

    draw_widgets({}, 0.016);
    CHECK(slider_fill_w() == doctest::Approx(160.f).epsilon(1.f));
    const ui::Color rest_col = icon_color();

    // 1. External jump (e.g. Mute) springs smoothly instead of snapping to 0 in one frame.
    val = 0.0f;
    active = true;
    draw_widgets({}, 0.016); // initiates target change
    draw_widgets({}, 0.048); // mid-transition
    const float mid_w = slider_fill_w();
    CHECK(mid_w > 10.f);
    CHECK(mid_w < 150.f);
    const ui::Color mid_col = icon_color();
    const auto acc = scene.theme().accent;
    CHECK(mid_col != rest_col);
    CHECK(mid_col != acc);

    // After settling, slider reaches 0 and icon_button reaches accent.
    for (int i = 0; i < 20; ++i) {
        draw_widgets({}, 0.032);
    }
    CHECK(slider_fill_w() < 1.f);
    const ui::Color end_col = icon_color();
    CHECK(end_col.r == doctest::Approx(acc.r).epsilon(0.02f));
    CHECK(end_col.g == doctest::Approx(acc.g).epsilon(0.02f));
    CHECK(end_col.b == doctest::Approx(acc.b).epsilon(0.02f));

    // 2. Direct drag tracks pointer immediately with zero lag.
    {
        ui::FrameInput press{.x = 120, .y = 50, .inside = true, .left_down = true};
        press.actions = {{.x = 120, .y = 50, .button = BTN_LEFT, .press = true}};
        draw_widgets(press, 0.016);
    }
    {
        ui::FrameInput drag{.x = 180, .y = 50, .inside = true, .left_down = true};
        draw_widgets(drag, 0.016);
    }
    CHECK(val == doctest::Approx(0.8f).epsilon(0.01f));
    CHECK(slider_fill_w() == doctest::Approx(160.f).epsilon(1.5f));
}

TEST_CASE("toast action dismissal fades out cleanly without firing twice") {
    test::Scene scene({.motion = 1});
    int undo_count = 0;
    scene.draw_dt(1180, 760, 0.016);
    scene.ui.toast("Queue cleared", "trash", false, "Undo", [&] {
        ++undo_count;
    });
    scene.draw_dt(1180, 760, 0.016); // stamps toast start time
    scene.draw_dt(1180, 760, 0.35);  // settled fully visible
    const auto *undo = scene.find("Undo");
    REQUIRE(undo != nullptr);
    const float ux = undo->box.x + undo->box.w * 0.5f, uy = undo->box.y + undo->box.h * 0.5f;

    // First click invokes Undo once and begins exit fade rather than popping out in 1 frame.
    {
        ui::FrameInput click{.x = ux, .y = uy, .inside = true};
        click.actions = {{.x = ux, .y = uy, .button = BTN_LEFT, .press = true}, {.x = ux, .y = uy, .button = BTN_LEFT, .press = false}};
        scene.step(1180, 760, click, 0.016);
    }
    CHECK(undo_count == 1);
    scene.draw_dt(1180, 760, 0.08);
    CHECK(scene.find("Queue cleared") != nullptr);

    // Second click on the fading toast must be ignored (non-interactive during exit fade).
    {
        ui::FrameInput click{.x = ux, .y = uy, .inside = true};
        click.actions = {{.x = ux, .y = uy, .button = BTN_LEFT, .press = true}, {.x = ux, .y = uy, .button = BTN_LEFT, .press = false}};
        scene.step(1180, 760, click, 0.016);
    }
    CHECK(undo_count == 1);

    // After fade finishes (~220ms), the toast is gone.
    scene.draw_dt(1180, 760, 0.25);
    CHECK(scene.find("Queue cleared") == nullptr);
}

TEST_CASE("track multi-select header and search popover crossfade out cleanly on exit") {
    test::Scene scene({.motion = 1});
    scene.shell.browser.open(Page::playlist, scene.shell.library.shelf(Source::netease).playlists.front());
    scene.draw_dt(1180, 760, 0.5);

    // 1. Multi-select tray crossfades out when exiting selection mode instead of snapping away.
    scene.shell.tracks.select_all();
    scene.draw_dt(1180, 760, 0.016); // starts enter fade
    scene.draw_dt(1180, 760, 0.25);  // settled visible
    REQUIRE(scene.find("Done selecting") != nullptr);
    const auto *done = scene.find("Done selecting");
    {
        const float dx = done->box.x + done->box.w * 0.5f, dy = done->box.y + done->box.h * 0.5f;
        ui::FrameInput click{.x = dx, .y = dy, .inside = true};
        click.actions = {{.x = dx, .y = dy, .button = BTN_LEFT, .press = true}, {.x = dx, .y = dy, .button = BTN_LEFT, .press = false}};
        scene.step(1180, 760, click, 0.016);
    }
    CHECK_FALSE(scene.shell.browser.selection().choosing);
    // Split-phase exit: first half fades out the selection bar without ghosting column labels; second half fades column labels in.
    scene.draw_dt(1180, 760, 0.016); // starts exit fade
    scene.draw_dt(1180, 760, 0.02);  // first half: tray fading out, header not ghosting
    CHECK(scene.find("Done selecting") != nullptr);
    CHECK(scene.find("Title") == nullptr);
    scene.draw_dt(1180, 760, 0.06); // second half: tray gone, header fading in
    CHECK(scene.find("Done selecting") == nullptr);
    CHECK(scene.find("Title") != nullptr);
    scene.draw_dt(1180, 760, 0.20);
    CHECK(scene.find("Done selecting") == nullptr);
    CHECK(scene.find("Title") != nullptr);

    // 2. Search suggestions popover fades out when search box loses focus.
    scene.shell.browser.query = "Aurora";
    scene.shell.browser.search();
    scene.shell.browser.query.clear();
    scene.draw_dt(1180, 760, 0.3);
    const auto *search = scene.find("Search music");
    REQUIRE(search != nullptr);
    {
        const float sx = search->box.x + search->box.w * 0.5f, sy = search->box.y + search->box.h * 0.5f;
        ui::FrameInput click{.x = sx, .y = sy, .inside = true};
        click.actions = {{.x = sx, .y = sy, .button = BTN_LEFT, .press = true}, {.x = sx, .y = sy, .button = BTN_LEFT, .press = false}};
        scene.step(1180, 760, click, 0.016);
    }
    scene.draw_dt(1180, 760, 0.016); // opens popover
    scene.draw_dt(1180, 760, 0.25);  // settled visible
    REQUIRE(scene.find("Recent searches") != nullptr);

    // Unfocus search box -> popover fades out over ~110ms instead of vanishing on the first frame.
    scene.ui.focus = 0;
    scene.draw_dt(1180, 760, 0.016); // starts exit fade
    scene.draw_dt(1180, 760, 0.04);  // mid-exit
    CHECK(scene.find("Recent searches") != nullptr);
    scene.draw_dt(1180, 760, 0.15);
    CHECK(scene.find("Recent searches") == nullptr);
}

TEST_CASE("desktop lyrics and tray menu fade out click-through on close") {
    test::Scene scene({.motion = 1, .queue = {test::Service::song(0)}, .current = 0});
    scene.service.on_lyrics = [](Track) -> Task<Result<std::vector<LyricLine>>> {
        co_return std::vector<LyricLine>{{.time = 0.0, .text = "Overlay lyric line"}};
    };
    scene.shell.playback.play({test::Service::song(0)}, 0);

    // 1. Desktop lyrics fade in when enabled, then fade out click-through when disabled.
    scene.shell.desktop.set_island(true);
    scene.shell.desktop.set_enabled(true);
    scene.draw_desktop(1280, 720, {}, 0.016);
    const ui::Rect live_hit = scene.draw_desktop(1280, 720, {}, 0.25);
    CHECK(live_hit.w > 0.f);
    CHECK_FALSE(scene.shell.desktop.overlay_closed());

    scene.shell.desktop.set_enabled(false);
    const ui::Rect closing_hit = scene.draw_desktop(1280, 720, {}, 0.05);
    CHECK(closing_hit.w == 0.f);
    CHECK(closing_hit.h == 0.f);
    CHECK_FALSE(scene.shell.desktop.overlay_closed());
    CHECK_FALSE(scene.painter.prims().empty());
    scene.draw_desktop(1280, 720, {}, 0.20);
    CHECK(scene.shell.desktop.overlay_closed());

    // 2. TrayMenu fades out non-interactively after close() and reports dismissed() once finished.
    TrayMenu menu(scene.shell);
    ui::Ui tui;
    double now = 1.0;
    auto frame = [&](ui::FrameInput in, double dt) {
        now += dt;
        scene.painter.begin(1, 0, 0);
        tui.begin(scene.painter, scene.theme(), 1920, 1080, now, in);
        const auto act = menu.draw(tui, 1920, 1080);
        tui.end();
        return act;
    };
    menu.open(1860, 1060, true, now);
    frame({}, 0.25);
    CHECK_FALSE(menu.closing());
    CHECK_FALSE(menu.dismissed());

    menu.close(now);
    CHECK(menu.closing());
    {
        ui::FrameInput esc;
        esc.keys.push_back({.keysym = XKB_KEY_Escape, .pressed = true});
        CHECK(frame(esc, 0.04) == TrayMenu::Action::none);
    }
    CHECK_FALSE(menu.dismissed());
    CHECK_FALSE(scene.painter.prims().empty());
    CHECK(frame({}, 0.15) == TrayMenu::Action::none);
    CHECK(menu.dismissed());
}

TEST_CASE("list and artist headers adapt without clipping actions and fold overflow into More") {
    test::Scene scene({.queue = {test::Service::song(0), test::Service::song(1)}, .current = 0});
    std::string seed;
    scene.service.features.heartbeat = [&](std::string id, std::string) -> Task<Result<std::vector<Track>>> {
        seed = std::move(id);
        co_return std::vector<Track>{test::Service::song(0)};
    };
    scene.service.features.recent_plays = []() -> Task<Result<std::vector<Track>>> {
        co_return std::vector<Track>{test::Service::song(0)};
    };
    scene.service.on_artist = [](std::string) -> Task<Result<ArtistInfo>> {
        co_return ArtistInfo{.name = "Harbour Band", .songs = 20, .albums = 4, .followed = false};
    };
    scene.shell.library.shelf(Source::netease).liked.commentable = true;

    // 1. Liked songs with all NetEase actions: wide at 1180, sidebar auto-folds at 940 + Queue, stacks + overflows at 720 + Queue.
    scene.shell.browser.open(Page::liked);
    scene.draw(1180, 760);
    const auto wide = scene.draw(1180, 760);
    CHECK(drew(wide, "Heartbeat"));
    const auto *title = scene.find("Title");
    REQUIRE(title);
    scene.click(*title);
    const auto *song = scene.find("Paper Planes Over the Harbour at Dawn");
    REQUIRE(song);
    scene.click(*song);
    const auto *heartbeat = scene.find("Heartbeat");
    REQUIRE(heartbeat);
    scene.click(*heartbeat);
    CHECK(seed == test::Service::song(2).id);

    scene.shell.panel.show(SidePanel::Kind::queue);
    scene.draw(940, 760);
    const auto half = scene.draw(940, 760);
    CHECK_FALSE(scene.shell.compact());
    CHECK_FALSE(drew(half, "For you")); // sidebar auto-folded to 64px rail so the page is not crushed
    const float half_page_right = 940.f - 8.f - SidePanel::width(SidePanel::Kind::queue, 940.f);
    const auto *half_play = scene.find("Play all");
    REQUIRE(half_play != nullptr);
    CHECK(half_play->box.right() <= half_page_right);
    for (const auto &run : half) {
        if (run.icon && run.box.y >= test::Scene::titlebar && run.box.y < 230.f && run.box.x >= 64.f && run.box.x < half_page_right) {
            CHECK(run.box.right() <= half_page_right);
        }
    }

    // At minimum window width (720) with Queue open, actions stack below the 84px cover and overflow tail icons into More.
    scene.draw(720, 600);
    const auto narrow = scene.draw(720, 600);
    const float narrow_page_right = 720.f - 8.f - SidePanel::width(SidePanel::Kind::queue, 720.f);
    const auto *narrow_play = scene.find("Play all");
    const auto *narrow_hb = scene.find("heart-pulse", true);
    REQUIRE(narrow_play != nullptr);
    REQUIRE(narrow_hb != nullptr);
    CHECK(narrow_play->box.y >= test::Scene::titlebar + 28.f + 84.f);
    CHECK(narrow_hb->box.right() <= narrow_page_right);

    const ui::Painter::Run *hdr_more = nullptr;
    for (const auto &run : narrow) {
        if (run.icon && run.text == "ellipsis" && run.box.x >= 64.f && run.box.x < narrow_page_right && run.box.y < 240.f) {
            hdr_more = &run;
            break;
        }
    }
    REQUIRE(hdr_more != nullptr);
    CHECK(hdr_more->box.right() <= narrow_page_right);
    for (const auto &run : narrow) {
        if (run.icon && run.box.x >= 64.f && run.box.x < narrow_page_right && run.box.y >= narrow_play->box.y - 12.f && run.box.y <= narrow_play->box.bottom() + 12.f) {
            CHECK(run.box.right() <= narrow_page_right);
        }
    }

    // Clicking the More button exposes overflowed Cache offline & Refresh alongside Export, and Cache offline works.
    const auto menu = scene.click(*hdr_more, 720, 600);
    CHECK(drew(menu, "Cache offline"));
    CHECK(drew(menu, "Refresh"));
    CHECK(drew(menu, "Export"));
    const auto *pin_item = scene.find("Cache offline");
    REQUIRE(pin_item != nullptr);
    scene.click(*pin_item, 720, 600);
    CHECK(scene.shell.pins.count() > 0);

    // 2. Recently played wraps its segmented switcher cleanly onto row 2 at 720 + Queue without clipping Listening stats.
    scene.shell.browser.open(Page::recent);
    scene.draw(720, 600);
    scene.draw(720, 600);
    const auto *recent_play = scene.find("Play all");
    const auto *recent_dev = scene.find("This device");
    const auto *recent_stats = scene.find("bar-chart", true);
    REQUIRE(recent_play != nullptr);
    REQUIRE(recent_dev != nullptr);
    REQUIRE(recent_stats != nullptr);
    CHECK(recent_dev->box.y > recent_play->box.bottom());
    CHECK(recent_dev->box.right() <= narrow_page_right);
    CHECK(recent_stats->box.right() <= narrow_page_right);

    // 3. Artist page stacks Follow cleanly below the portrait at 720 + Queue without clipping.
    scene.shell.browser.open(Card{.kind = CardKind::artist, .source = Source::netease, .id = "art-99", .title = "Harbour Band"});
    scene.draw(720, 600);
    scene.draw(720, 600);
    const auto *artist_play = scene.find("Play all");
    const auto *artist_follow = scene.find("user-plus", true);
    REQUIRE(artist_play != nullptr);
    REQUIRE(artist_follow != nullptr);
    CHECK(artist_play->box.y >= test::Scene::titlebar + 28.f + 84.f);
    CHECK(artist_follow->box.right() <= narrow_page_right);

    // 4. Search error page at 720x480 with Queue open folds overflowing tabs into More without overlapping Retry.
    scene.service.on_search = [](std::string, SearchKind, int, int) -> Task<Result<Batch>> {
        co_return std::unexpected("Network connection failed");
    };
    scene.shell.browser.query = "night";
    scene.shell.browser.search();
    scene.draw(720, 480);
    const auto search_narrow = scene.draw(720, 480);
    CHECK(drew(search_narrow, "Could not search NetEase"));
    CHECK_FALSE(drew(search_narrow, "Searching NetEase"));
    const auto *retry_btn = scene.find("Retry");
    REQUIRE(retry_btn != nullptr);
    const ui::Painter::Run *search_more = nullptr;
    for (const auto &run : search_narrow) {
        if (run.icon && run.text == "ellipsis" && run.box.x >= 64.f && run.box.x < retry_btn->box.x && std::abs(run.box.y - retry_btn->box.y) < 16.f) {
            search_more = &run;
        }
        if (!run.icon && (run.text == "Tracks" || run.text == "Albums" || run.text == "Artists" || run.text == "Playlists" || run.text == "Users")) {
            CHECK(run.box.right() < retry_btn->box.x);
        }
    }
    REQUIRE(search_more != nullptr);
    CHECK(search_more->box.right() < retry_btn->box.x);
    const auto search_menu = scene.click(*search_more, 720, 480);
    CHECK(drew(search_menu, "Playlists"));
    CHECK(drew(search_menu, "Users"));
    const auto *users_item = scene.find("Users");
    REQUIRE(users_item != nullptr);
    scene.click(*users_item, 720, 480);
    scene.draw(720, 480);
    CHECK(scene.shell.browser.search_tab() == 4);
    const auto *users_tab = scene.find("Users");
    REQUIRE(users_tab != nullptr);
    CHECK(users_tab->box.right() < retry_btn->box.x);

    // 5. Settings top tabs at 720x480 with Queue open fold Services & General into More instead of clipping them.
    scene.shell.browser.open(Page::settings);
    scene.draw(720, 480);
    const auto settings_narrow = scene.draw(720, 480);
    const ui::Painter::Run *settings_more = nullptr;
    for (const auto &run : settings_narrow) {
        if (run.icon && run.text == "ellipsis" && run.box.x >= 64.f && run.box.x < narrow_page_right && run.box.y >= test::Scene::titlebar + 60.f &&
            run.box.y <= test::Scene::titlebar + 125.f) {
            settings_more = &run;
        }
        if (!run.icon && (run.text == "Appearance" || run.text == "Playback" || run.text == "Lyrics" || run.text == "Services" || run.text == "General")) {
            CHECK(run.box.right() <= narrow_page_right);
        }
    }
    REQUIRE(settings_more != nullptr);
    CHECK(settings_more->box.right() <= narrow_page_right);
    const auto settings_menu = scene.click(*settings_more, 720, 480);
    CHECK(drew(settings_menu, "Services"));
    CHECK(drew(settings_menu, "General"));
    const auto *general_item = scene.find("General");
    REQUIRE(general_item != nullptr);
    scene.click(*general_item, 720, 480);
    scene.draw(720, 480);
    const auto *general_tab = scene.find("General");
    REQUIRE(general_tab != nullptr);
    CHECK(general_tab->box.right() <= narrow_page_right);

    // 6. Private FM keeps its transport buttons inside the page card on short windows (both wide and with Queue open).
    scene.shell.library.shelf(Source::netease).radio = {test::Service::song(0), test::Service::song(1)};
    scene.shell.library.shelf(Source::netease).radio_pos = 0;
    scene.shell.panel.show(SidePanel::Kind::none);
    scene.shell.browser.open(Page::fm);
    auto check_fm_bounds = [&](float w, float h, float max_right) {
        scene.draw(w, h);
        const auto runs = scene.draw(w, h);
        const float page_bottom = h - PlayerBar::height;
        const ui::Painter::Run *trash = nullptr;
        const ui::Painter::Run *next = nullptr;
        for (const auto &run : runs) {
            if (run.icon && run.text == "thumbs-down") {
                trash = &run;
            } else if (run.icon && run.text == "skip-forward" && run.box.y < page_bottom) {
                next = &run;
            }
        }
        REQUIRE(trash != nullptr);
        REQUIRE(next != nullptr);
        CHECK(trash->box.y >= test::Scene::titlebar + 90.f);
        CHECK(trash->box.bottom() <= page_bottom - 4.f);
        CHECK(next->box.bottom() <= page_bottom - 4.f);
        CHECK(trash->box.right() <= max_right);
        CHECK(next->box.right() <= max_right);
    };
    check_fm_bounds(720.f, 480.f, 712.f);
    scene.shell.panel.show(SidePanel::Kind::queue);
    check_fm_bounds(720.f, 480.f, narrow_page_right);
    scene.shell.panel.show(SidePanel::Kind::none);
    check_fm_bounds(1180.f, 760.f, 1172.f);

    // 7. Resizing Private FM across the breakpoint smoothly spring-morphs cover, caption, and transport buttons in formation.
    test::Scene anim({.motion = 1.0});
    anim.shell.library.shelf(Source::netease).radio = {test::Service::song(0), test::Service::song(1)};
    anim.shell.library.shelf(Source::netease).radio_pos = 0;
    anim.shell.browser.open(Page::fm);
    anim.draw_dt(720.f, 640.f, 1.0);
    const auto fm_tall = anim.draw_dt(720.f, 640.f, 1.0);
    auto fm_icon = [&](const auto &runs, float h, std::string_view icon) -> ui::Rect {
        const float page_bottom = h - PlayerBar::height;
        for (const auto &run : runs) {
            if (run.icon && run.text == icon && run.box.y < page_bottom) {
                return run.box;
            }
        }
        return {};
    };
    REQUIRE(fm_icon(fm_tall, 640.f, "thumbs-down").w > 0.f);

    // Trigger resize into short wide layout and sample mid-flight before the 380ms spring settles.
    const auto fm_start = anim.draw_dt(720.f, 480.f, 0.016);
    const ui::Rect start_trash = fm_icon(fm_start, 480.f, "thumbs-down");
    const auto fm_mid = anim.draw_dt(720.f, 480.f, 0.10);
    const ui::Rect mid_trash = fm_icon(fm_mid, 480.f, "thumbs-down");
    const ui::Rect mid_next = fm_icon(fm_mid, 480.f, "skip-forward");
    CHECK(anim.ui.animating());
    CHECK(mid_trash.x < mid_next.x);
    const auto fm_end = anim.draw_dt(720.f, 480.f, 1.0);
    const ui::Rect end_trash = fm_icon(fm_end, 480.f, "thumbs-down");
    CHECK(mid_trash.x > start_trash.x + 4.f);
    CHECK(mid_trash.x < end_trash.x - 4.f);
    CHECK(mid_trash.y < start_trash.y - 4.f);
    CHECK(mid_trash.y > end_trash.y + 4.f);
    CHECK(end_trash.x < fm_icon(fm_end, 480.f, "skip-forward").x);
}

TEST_CASE("omni-search quick jump navigates pages, playlists, and queue without hijacking plain Enter") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.queue = {test::Service::song(0), test::Service::song(2)}, .current = 0});
    std::vector<std::string> streamed;
    scene.service.on_stream = [&](Track track, Quality) -> Task<Result<Stream>> {
        streamed.push_back(track.id);
        co_return std::unexpected("Stopped");
    };
    const std::array init_study{test::Service::song(1)};
    const std::string local_id = scene.shell.local_playlists.create("Harbour Study", init_study);
    scene.draw();

    // Ctrl+K focuses the unified top search bar without opening a competing modal.
    scene.key(XKB_KEY_k, wl::mod_ctrl);
    CHECK(scene.ui.focus == scene.ui.id("search"));
    CHECK_FALSE(scene.ui.modal_open());

    // Typing surfaces instant local quick-jump matches, while pressing Enter with search_sel_ == -1 keeps standard online search untouched.
    const auto typed = scene.type("Paper");
    CHECK(drew(typed, "Queue"));
    scene.key(XKB_KEY_Return);
    CHECK(scene.shell.browser.route().page == Page::search);
    CHECK(scene.shell.browser.searched() == "Paper");
    CHECK(streamed.empty());

    // Highlighting a Queue quick-jump row via Down + Enter jumps playback directly and clears search focus.
    scene.shell.browser.query.clear();
    scene.key(XKB_KEY_slash);
    scene.type("Paper");
    scene.key(XKB_KEY_Down);
    scene.key(XKB_KEY_Return);
    REQUIRE_FALSE(streamed.empty());
    CHECK(streamed.front() == "song-2");
    CHECK(scene.ui.focus == 0);

    // Clicking a Playlist quick-jump row opens the local playlist directly.
    scene.shell.browser.query.clear();
    scene.key(XKB_KEY_f, wl::mod_ctrl);
    const auto pl_pop = scene.type("Harbour Study");
    CHECK(drew(pl_pop, "Playlist"));
    const ui::Painter::Run *pl_row = nullptr;
    for (const auto &run : pl_pop) {
        if (!run.icon && run.text == "Harbour Study" && run.box.y >= Scene::titlebar && run.box.y < 320.f) {
            pl_row = &run;
            break;
        }
    }
    REQUIRE(pl_row != nullptr);
    scene.click(*pl_row);
    CHECK(scene.shell.browser.route().page == Page::local_playlist);
    CHECK(scene.shell.browser.route().card.id == LocalPlaylists::card_id(local_id));
    CHECK(scene.ui.focus == 0);

    // Translated Chinese page labels match in omni-search and navigate cleanly.
    set_language(Language::zh);
    scene.shell.browser.query.clear();
    scene.key(XKB_KEY_k, wl::mod_ctrl);
    const auto zh_pop = scene.type("听歌统计");
    CHECK(drew(zh_pop, "页面"));
    scene.key(XKB_KEY_Down);
    scene.key(XKB_KEY_Return);
    CHECK(scene.shell.browser.route().page == Page::stats);
    CHECK(scene.ui.focus == 0);
}

TEST_CASE("spatial navigation, card-to-detail cover morph, sticky detail bar, local playlist Undo, and Appearance controls") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.motion = 1.0});
    scene.service.on_tracks = [](Card) -> Task<Result<std::vector<Track>>> {
        std::vector<Track> out;
        for (int i = 0; i < 24; ++i) {
            out.push_back(test::Service::song(i));
        }
        co_return out;
    };
    scene.draw();

    // 1. Peer sidebar switches use a vertical micro-rise with zero horizontal x-shift.
    scene.shell.browser.open(Page::toplist);
    CHECK(scene.shell.browser.peer_switch);
    auto find_page_title = [&](std::span<const ui::Painter::Run> runs, std::string_view text) -> const ui::Painter::Run * {
        for (const auto &run : runs) {
            if (!run.icon && run.text == text && run.box.x > 220.f) {
                return &run;
            }
        }
        return nullptr;
    };
    const auto mid_peer = scene.draw_dt(1180, 760, 0.05);
    const auto *charts_mid = find_page_title(mid_peer, "Charts");
    REQUIRE(charts_mid != nullptr);
    const ui::Rect peer_mid_box = charts_mid->box;
    const auto end_peer = scene.draw_dt(1180, 760, 1.0);
    const auto *charts_end = find_page_title(end_peer, "Charts");
    REQUIRE(charts_end != nullptr);
    CHECK(peer_mid_box.x == doctest::Approx(charts_end->box.x));
    CHECK(peer_mid_box.y > charts_end->box.y);

    // 2. Clicking a card morphs its cover smoothly into the detail header, while back()/forward() skip the morph cleanly.
    scene.shell.browser.open(Page::recommend);
    scene.draw_dt(1180, 760, 1.0);
    const auto *card_lbl = scene.find("Late Night Tape 1");
    REQUIRE(card_lbl != nullptr);
    const float click_x = card_lbl->box.x + 24.f;
    const float click_y = card_lbl->box.y - 40.f;
    scene.button(click_x, click_y, true, 1180, 760, 0.01);
    scene.button(click_x, click_y, false, 1180, 760, 0.01);
    REQUIRE(scene.shell.browser.route().page == Page::playlist);
    CHECK_FALSE(scene.shell.browser.peer_switch);
    const auto orig = scene.shell.browser.cover_origin();
    REQUIRE(orig.w > 0.f);

    auto find_header_cover_icon = [&](std::span<const ui::Painter::Run> runs) -> const ui::Painter::Run * {
        for (const auto &run : runs) {
            if (run.icon && run.text == "list-music" && run.box.x > 200.f && run.box.w >= 32.f) {
                return &run;
            }
        }
        return nullptr;
    };
    const auto morph_runs = scene.draw_dt(1180, 760, 0.06);
    const auto *cov_mid = find_header_cover_icon(morph_runs);
    REQUIRE(cov_mid != nullptr);
    const float mid_cy = cov_mid->box.y + cov_mid->box.h * 0.5f;

    const auto settled_runs = scene.draw_dt(1180, 760, 1.0);
    const auto *cov_end = find_header_cover_icon(settled_runs);
    REQUIRE(cov_end != nullptr);
    const float end_cx = cov_end->box.x + cov_end->box.w * 0.5f;
    const float end_cy = cov_end->box.y + cov_end->box.h * 0.5f;
    const float orig_cy = orig.y + orig.h * 0.5f;
    CHECK(mid_cy > end_cy + 10.f);
    CHECK(mid_cy < orig_cy - 10.f);

    REQUIRE(scene.shell.browser.back());
    scene.draw_dt(1180, 760, 1.0);
    REQUIRE(scene.shell.browser.forward());
    CHECK_FALSE(scene.shell.browser.peer_switch);
    CHECK(scene.shell.browser.cover_origin().w == doctest::Approx(0.f));
    const auto fwd_runs = scene.draw_dt(1180, 760, 0.06);
    const auto *cov_fwd = find_header_cover_icon(fwd_runs);
    REQUIRE(cov_fwd != nullptr);
    CHECK(cov_fwd->box.y + cov_fwd->box.h * 0.5f == doctest::Approx(end_cy));
    CHECK(cov_fwd->box.x + cov_fwd->box.w * 0.5f > end_cx);
    scene.draw_dt(1180, 760, 1.0);

    // 3. Scrolling past the hero header docks the sticky bar, clips tracks below it without bleed-through, and plays all.
    const ui::Id pl_scroll = ui::sub_id(scene.ui.id("tracks"), scene.shell.browser.route().serial);
    scene.ui.scroll_to(pl_scroll, 340.f, false);
    const auto sticky_runs = scene.draw_dt(1180, 760, 0.5);
    CHECK_FALSE(drew(sticky_runs, "Play all"));
    const ui::Painter::Run *sticky_title = nullptr;
    const ui::Painter::Run *sticky_play = nullptr;
    for (const auto &run : sticky_runs) {
        if (!run.icon && run.text == "Late Night Tape 1" && run.box.y >= Scene::titlebar && run.box.bottom() <= Scene::titlebar + metrics::sticky_h) {
            sticky_title = &run;
        } else if (run.icon && run.text == "play-fill" && run.box.x > 600.f && run.box.y >= Scene::titlebar && run.box.bottom() <= Scene::titlebar + metrics::sticky_h) {
            sticky_play = &run;
        }
    }
    REQUIRE(sticky_title != nullptr);
    REQUIRE(sticky_play != nullptr);

    // Clicking the sticky bar title area must not bleed through to occluded track rows underneath.
    scene.click(sticky_title->box.x + 24.f, sticky_title->box.y + sticky_title->box.h * 0.5f);
    CHECK(scene.shell.browser.selection().selected == -1);

    // Clicking the sticky Play button starts playing the collection.
    scene.click(*sticky_play);
    CHECK(scene.shell.playback.queue().size() == 24);

    // 4. Removing songs from a local playlist offers an Undo toast that restores the exact track list.
    const std::array init_undo{test::Service::song(0), test::Service::song(1), test::Service::song(2)};
    const std::string lid = scene.shell.local_playlists.create("Undo Mix", init_undo);
    const auto lcard = scene.shell.local_playlists.card(lid);
    REQUIRE(lcard.has_value());
    scene.shell.browser.open(*lcard);
    scene.draw_dt(1180, 760, 1.0);
    const auto *middle_song = scene.find("夜に駆ける");
    REQUIRE(middle_song != nullptr);
    const auto ctx_menu = scene.click(middle_song->box.x + 12.f, middle_song->box.y + 8.f, 1180, 760, BTN_RIGHT);
    CHECK(drew(ctx_menu, "Remove from playlist"));
    const auto *remove_item = scene.find("Remove from playlist");
    REQUIRE(remove_item != nullptr);
    scene.click(*remove_item);
    CHECK(scene.shell.local_playlists.tracks(lid).size() == 2);
    const auto *undo_btn = scene.find("Undo");
    REQUIRE(undo_btn != nullptr);
    scene.click(*undo_btn);
    const auto restored = scene.shell.local_playlists.tracks(lid);
    REQUIRE(restored.size() == 3);
    CHECK(restored[0].id == "song-0");
    CHECK(restored[1].id == "song-1");
    CHECK(restored[2].id == "song-2");

    // 5. Settings -> Appearance -> Motion switches between Standard and Relaxed, Text size opens a compact dropdown,
    // and entering Settings auto-folds the outer sidebar to the icon rail and restores it on leave.
    scene.shell.browser.open(Page::settings);
    scene.draw_dt(1180, 1080, 0.01);
    scene.draw_dt(1180, 1080, 1.0);
    CHECK(scene.shell.sidebar_width(scene.ui, 1180.f) == doctest::Approx(metrics::rail_w));
    const auto *relaxed = scene.find("Relaxed");
    REQUIRE(relaxed != nullptr);
    scene.setting_changes.clear();
    scene.click(*relaxed, 1180, 1080);
    REQUIRE_FALSE(scene.setting_changes.empty());
    CHECK(scene.setting_changes.back() == std::tuple<std::string, std::string, std::string>{"theme", "motion", "1.5"});

    const auto *size_lbl = scene.find("Text size");
    REQUIRE(size_lbl != nullptr);
    const auto size_pill = std::ranges::find_if(scene.painter.runs(), [&](const auto &run) {
        return !run.icon && run.text == "Default" && std::abs(run.box.y - size_lbl->box.y) < 30.f;
    });
    REQUIRE(size_pill != scene.painter.runs().end());
    scene.click(*size_pill, 1180, 1080);
    REQUIRE(scene.ui.menu_open());
    const auto *large_item = scene.find("Large");
    REQUIRE(large_item != nullptr);
    scene.click(*large_item, 1180, 1080);
    CHECK_FALSE(scene.ui.menu_open());
    CHECK(scene.setting_changes.back() == std::tuple<std::string, std::string, std::string>{"theme", "font_size", "15"});

    // 6. Direct card play populates Browser's cache and triggers playback without leaving Recommend (opening the card
    // afterward reuses the cache with no second fetch); track rows expose hover ellipsis and clickable artist/album links.
    int card_fetches = 0;
    scene.service.on_tracks = [&card_fetches](Card) -> Task<Result<std::vector<Track>>> {
        ++card_fetches;
        std::vector<Track> out;
        Track t0 = test::Service::song(0);
        t0.artist = "Solstice Duo";
        t0.artist_id = "art-solstice";
        t0.album = "Midnight Echoes";
        t0.album_id = "alb-midnight";
        out.push_back(std::move(t0));
        out.push_back(test::Service::song(1));
        co_return out;
    };
    scene.shell.browser.open(Page::recommend);
    scene.draw_dt(1280, 800, 0.01);
    scene.draw_dt(1280, 800, 1.0);
    CHECK(scene.shell.sidebar_width(scene.ui, 1280.f) == doctest::Approx(metrics::sidebar_w));
    const auto *rec_lbl = scene.find("Late Night Tape 2");
    REQUIRE(rec_lbl != nullptr);
    const float rec_x = rec_lbl->box.x + 40.f, rec_y = rec_lbl->box.y - 50.f;
    scene.point(rec_x, rec_y);
    scene.draw_dt(1280, 800, 0.01);
    const auto rec_hover = scene.draw_dt(1280, 800, 1.0);
    const ui::Painter::Run *card_play = nullptr;
    for (const auto &run : rec_hover) {
        if (run.icon && run.text == "play-fill" && run.box.y > 460.f && run.box.y < 700.f) {
            card_play = &run;
            break;
        }
    }
    REQUIRE(card_play != nullptr);
    scene.click(*card_play, 1280, 800);
    scene.draw_dt(1280, 800, 1.0);
    CHECK(scene.shell.browser.route().page == Page::recommend);
    CHECK(card_fetches == 1);
    REQUIRE(scene.shell.playback.queue().size() == 2);
    CHECK(scene.shell.playback.queue().front().id == "song-0");

    scene.click(rec_x, rec_y, 1280, 800);
    REQUIRE(scene.shell.browser.route().page == Page::playlist);
    scene.draw_dt(1280, 800, 0.01);
    scene.draw_dt(1280, 800, 1.0);
    CHECK(card_fetches == 1);
    const auto *artist_run = scene.find("Solstice Duo");
    const auto *album_run = scene.find("Midnight Echoes");
    REQUIRE(artist_run != nullptr);
    REQUIRE(album_run != nullptr);
    scene.point(artist_run->box.x, artist_run->box.y - 8.f);
    scene.draw_dt(1280, 800, 0.01);
    const auto row_hover = scene.draw_dt(1280, 800, 1.0);
    const ui::Painter::Run *row_more = nullptr;
    for (const auto &run : row_hover) {
        if (run.icon && run.text == "ellipsis" && std::abs(run.box.y - artist_run->box.y) < 36.f) {
            row_more = &run;
            break;
        }
    }
    REQUIRE(row_more != nullptr);
    const auto more_menu = scene.click(*row_more, 1280, 800);
    CHECK(drew(more_menu, "Play next"));
    scene.click(10.f, 10.f, 1280, 800);
    scene.draw_dt(1280, 800, 1.0);
    const auto *album_again = scene.find("Midnight Echoes");
    REQUIRE(album_again != nullptr);
    scene.click(*album_again, 1280, 800);
    CHECK(scene.shell.browser.route().page == Page::album);
    REQUIRE(scene.shell.browser.back());
    scene.draw_dt(1280, 800, 0.01);
    scene.draw_dt(1280, 800, 1.0);
    const auto *artist_again = scene.find("Solstice Duo");
    REQUIRE(artist_again != nullptr);
    scene.click(*artist_again, 1280, 800);
    CHECK(scene.shell.browser.route().page == Page::artist);
}

TEST_CASE("Settings displays version and update actions") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.queue = {test::Service::song(0)}, .current = 0});

    // Settings -> General displays current version, checks for updates, and opens the release page when available.
    test::Server server([](std::string_view) {
        return std::string("HTTP/1.1 302 Found\r\nLocation: https://github.com/huxint/lyren/releases/tag/v99.0.0\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    });
    scene.shell.updates.set_endpoint(server.url() + "/releases/latest");
    scene.shell.browser.open(Page::settings);
    scene.draw(1180, 980);
    const auto *gen = scene.find("General");
    REQUIRE(gen != nullptr);
    const auto gen_runs = scene.click(*gen, 1180, 980);
    CHECK(drew(gen_runs, std::format("v{}", app_version())));
    CHECK(drew(gen_runs, "Check for updates"));

    const auto *check_btn = scene.find("Check for updates");
    REQUIRE(check_btn != nullptr);
    scene.click(*check_btn, 1180, 980);
    REQUIRE(scene.wait_until([&] {
        return scene.shell.updates.status() != Updates::Status::checking;
    }));
    const auto avail_runs = scene.draw(1180, 980);
    CHECK(drew(avail_runs, "Update available: v99.0.0"));
    CHECK(drew(avail_runs, "View release"));

    const auto *view_btn = scene.find("View release");
    REQUIRE(view_btn != nullptr);
    scene.click(*view_btn, 1180, 980);
    REQUIRE(scene.opened_urls.size() == 1);
    CHECK(scene.opened_urls[0] == "https://github.com/huxint/lyren/releases/tag/v99.0.0");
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

TEST_CASE("stage multi-selected contiguous lyric lines join seamlessly without pinched corners") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.dark = true});
    scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "", .level = "lossless"};
    };
    scene.service.on_lyrics = [](Track) -> Task<Result<std::vector<LyricLine>>> {
        co_return std::vector<LyricLine>{
            {.time = 0.0, .text = "Line One Lyric"},
            {.time = 4.0, .text = "Line Two Lyric"},
            {.time = 8.0, .text = "Line Three Lyric"},
        };
    };
    scene.shell.playback.play({test::Service::song(0)}, 0);
    scene.flush_deferred();
    scene.shell.stage.show(true);
    // Settle stage raise animation and lyrics cascade.
    scene.draw(1180, 760);
    scene.draw(1180, 760);

    // Enter lyric selection on line 0, settle the selection bar, then click lines 1 and 2 to select all three rows.
    scene.shell.stage.start_selection(0);
    scene.draw(1180, 760);
    scene.draw(1180, 760);
    const auto *l2 = scene.find("Line Two Lyric");
    REQUIRE(l2 != nullptr);
    const ui::Rect b2 = l2->box;
    scene.click(b2.x + b2.w * 0.5f, b2.y + b2.h * 0.5f, 1180, 760);
    const auto *l3 = scene.find("Line Three Lyric");
    REQUIRE(l3 != nullptr);
    const ui::Rect b3 = l3->box;
    scene.click(b3.x + b3.w * 0.5f, b3.y + b3.h * 0.5f, 1180, 760);
    // Advance past quick selection animation and move pointer away so hover does not perturb fills.
    scene.step(1180, 760, {.x = 4, .y = 4, .inside = true}, 1.0);

    // Locate the three lyric selection background rects (spanning each lyric line's y band, wide rect).
    const auto *r1 = scene.find("Line One Lyric");
    const auto *r2 = scene.find("Line Two Lyric");
    const auto *r3 = scene.find("Line Three Lyric");
    REQUIRE(r1 != nullptr);
    REQUIRE(r2 != nullptr);
    REQUIRE(r3 != nullptr);

    auto find_sel_rect = [&](float cy) -> const gfx::Prim * {
        for (const auto &pr : scene.painter.prims()) {
            if (static_cast<gfx::Kind>(pr.info[0]) == gfx::Kind::rect && pr.color[3] > 0.01f && pr.rect[2] > 200.f && pr.rect[1] <= cy && pr.rect[1] + pr.rect[3] >= cy &&
                pr.rect[3] < 140.f) {
                return &pr;
            }
        }
        return nullptr;
    };
    const auto *p1 = find_sel_rect(r1->box.y + r1->box.h * 0.5f);
    const auto *p2 = find_sel_rect(r2->box.y + r2->box.h * 0.5f);
    const auto *p3 = find_sel_rect(r3->box.y + r3->box.h * 0.5f);
    REQUIRE(p1 != nullptr);
    REQUIRE(p2 != nullptr);
    REQUIRE(p3 != nullptr);

    // Top row: rounded top, flat bottom. Middle row: all flat. Bottom row: flat top, rounded bottom.
    CHECK(p1->radii[0] > 0.f);
    CHECK(p1->radii[1] > 0.f);
    CHECK(p1->radii[2] == 0.f);
    CHECK(p1->radii[3] == 0.f);

    CHECK(p2->radii[0] == 0.f);
    CHECK(p2->radii[1] == 0.f);
    CHECK(p2->radii[2] == 0.f);
    CHECK(p2->radii[3] == 0.f);

    CHECK(p3->radii[0] == 0.f);
    CHECK(p3->radii[1] == 0.f);
    CHECK(p3->radii[2] > 0.f);
    CHECK(p3->radii[3] > 0.f);

    // Shared boundaries snap exactly with zero gap and zero overlap.
    CHECK(p1->rect[1] + p1->rect[3] == doctest::Approx(p2->rect[1]));
    CHECK(p2->rect[1] + p2->rect[3] == doctest::Approx(p3->rect[1]));

    // Deselecting the middle row splits rows 1 and 3 into separate rounded cards with a clean gap.
    const ui::Rect r2_box = r2->box;
    scene.click(r2_box.x + r2_box.w * 0.5f, r2_box.y + r2_box.h * 0.5f, 1180, 760);
    scene.step(1180, 760, {.x = 4, .y = 4, .inside = true}, 1.0);
    const auto *r1_after = scene.find("Line One Lyric");
    const auto *r3_after = scene.find("Line Three Lyric");
    REQUIRE(r1_after != nullptr);
    REQUIRE(r3_after != nullptr);
    const auto *s1 = find_sel_rect(r1_after->box.y + r1_after->box.h * 0.5f);
    const auto *s3 = find_sel_rect(r3_after->box.y + r3_after->box.h * 0.5f);
    REQUIRE(s1 != nullptr);
    REQUIRE(s3 != nullptr);
    CHECK(s1->radii[2] > 0.f);
    CHECK(s3->radii[0] > 0.f);
}

TEST_CASE("play mode uses immediate tooltip without stacking toasts, fullscreen stage auto-hides, offline page hides on local, and island cover raises window") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.queue = {test::Service::song(0), test::Service::song(1)}, .current = 0});
    scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "", .level = "lossless"};
    };
    scene.service.on_lyrics = [](Track) -> Task<Result<std::vector<LyricLine>>> {
        co_return std::vector<LyricLine>{{0.0, "Original line", "Translated line", "Romaji line"}};
    };
    scene.shell.playback.jump(0);
    scene.draw();

    // 1. Rapidly clicking the play mode button updates its immediate tooltip in place without stacking mode toasts.
    const auto *mode_btn = scene.find("repeat", true);
    REQUIRE(mode_btn != nullptr);
    const float mx = mode_btn->box.x + mode_btn->box.w * 0.5f, my = mode_btn->box.y + mode_btn->box.h * 0.5f;
    auto click_mode = [&](double dt) {
        ui::FrameInput in{.x = mx, .y = my, .inside = true};
        in.actions = {{.x = mx, .y = my, .button = BTN_LEFT, .press = true}, {.x = mx, .y = my, .button = BTN_LEFT, .press = false}};
        return scene.step(1180, 760, std::move(in), dt);
    };
    const auto r1 = click_mode(0.05);
    CHECK(scene.shell.playback.mode() == PlayMode::one);
    CHECK(drew(r1, "Repeat one"));
    CHECK_FALSE(drew(r1, "Repeat all"));
    const auto r2 = click_mode(0.05);
    CHECK(scene.shell.playback.mode() == PlayMode::shuffle);
    CHECK(drew(r2, "Shuffle"));
    CHECK_FALSE(drew(r2, "Repeat one"));
    const auto r3 = click_mode(0.05);
    CHECK(scene.shell.playback.mode() == PlayMode::list);
    CHECK(drew(r3, "Repeat all"));
    CHECK_FALSE(drew(r3, "Shuffle"));

    // Radio mode disables the play mode button.
    scene.shell.playback.play_radio(Source::netease, {test::Service::song(0)}, 0);
    scene.draw();
    click_mode(0.05);
    CHECK(scene.shell.playback.mode() == PlayMode::list);

    // 2. On the stage the translation toggle joins the player's tools; the lyric menu toggles translation & romanization
    // independently.
    scene.shell.playback.jump(0);
    scene.shell.stage.show(true);
    scene.draw();
    const auto stage_runs = scene.draw();
    CHECK(drew(stage_runs, "Original line"));
    CHECK(drew(stage_runs, "Translated line"));
    const auto *aux_btn = scene.find("languages", true);
    REQUIRE(aux_btn != nullptr);
    CHECK(aux_btn->box.y >= 760.f - PlayerBar::height); // in the player bar, not floating beside the lyrics
    scene.click(*aux_btn);
    CHECK(scene.shell.stage.aux() == LyricAux::romanization);
    scene.click(*aux_btn);
    CHECK(scene.shell.stage.aux() == LyricAux::both);
    CHECK(scene.find("image", true) == nullptr); // player bar omits the share lyric card button

    const auto *lyric_run = scene.find("Original line");
    REQUIRE(lyric_run != nullptr);
    const auto lmenu = scene.click(lyric_run->box.x + 20.f, lyric_run->box.y + 10.f, 1180, 760, BTN_RIGHT);
    CHECK(drew(lmenu, "Translation"));
    CHECK(drew(lmenu, "Romanization"));
    const auto *trans_item = scene.find("Translation");
    REQUIRE(trans_item != nullptr);
    scene.click(*trans_item);
    CHECK(scene.shell.stage.aux() == LyricAux::romanization);

    // 3. Fullscreen stage auto-hides chrome and cursor after idle while playing, wakes on motion, and never hides windowed.
    scene.point(600.f, 360.f);
    scene.draw_dt(1180, 760, 4.0);
    CHECK(scene.shell.stage.chrome() == doctest::Approx(1.f)); // windowed stage stays visible

    scene.shell.stage.toggle_fullscreen();
    REQUIRE(scene.fullscreen);
    if (!scene.shell.playback.playing()) {
        scene.shell.playback.toggle();
    }
    scene.draw_dt(1180, 760, 0.1);
    CHECK(scene.shell.stage.chrome() == doctest::Approx(1.f));
    scene.draw_dt(1180, 760, 3.0);
    scene.draw_dt(1180, 760, 1.0);
    CHECK(scene.shell.stage.chrome() == doctest::Approx(0.f));
    CHECK(scene.ui.cursor == wl::Cursor::hidden);

    scene.point(620.f, 360.f);
    scene.draw_dt(1180, 760, 0.2);
    CHECK(scene.shell.stage.chrome() == doctest::Approx(1.f));
    CHECK(scene.ui.cursor != wl::Cursor::hidden);
    scene.shell.stage.show(false);
    scene.draw();

    // 4. Local library hides Offline songs from sidebar and redirects away from Page::pinned when switching to Local.
    test::Service local_srv;
    local_srv.capabilities.accounts = false;
    scene.shell.env.providers.add(Source::local, local_srv);
    scene.shell.browser.open(Page::pinned);
    CHECK(scene.shell.browser.route().page == Page::pinned);
    scene.shell.browser.switch_platform(Source::local);
    CHECK(scene.shell.browser.route().page == Page::local);
    const auto local_runs = scene.draw();
    CHECK_FALSE(drew(local_runs, "Offline songs"));

    // 5. Clicking the cover on an expanded Dynamic Island raises the main window.
    scene.shell.desktop.set_island(true);
    scene.shell.desktop.set_enabled(true);
    const ui::Rect pill = scene.draw_desktop(1280, 720, {}, 0.1);
    const float cx = pill.x + pill.w * 0.5f, cy = pill.y + pill.h * 0.5f;
    scene.draw_desktop(1280, 720, {.x = cx, .y = cy, .inside = true}, 0.05);
    scene.draw_desktop(1280, 720, {.x = cx, .y = cy, .inside = true}, 0.4);
    const ui::Rect expanded = scene.draw_desktop(1280, 720, {.x = cx, .y = cy, .inside = true}, 0.6);
    REQUIRE(expanded.h > 180.f);
    const float ax = expanded.x + 44.f, ay = expanded.y + 44.f;
    ui::FrameInput click_art{.x = ax, .y = ay, .inside = true};
    click_art.actions = {{.x = ax, .y = ay, .button = BTN_LEFT, .press = true}, {.x = ax, .y = ay, .button = BTN_LEFT, .press = false}};
    scene.draw_desktop(1280, 720, std::move(click_art), 0.05);
    CHECK(scene.show_calls == 1);
}

TEST_CASE("stage backdrop respects floating window rounded corners across render-texture updates") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.queue = {test::Service::song(0)}, .current = 0});
    scene.ui.window_radius = 16.f;
    scene.shell.stage.show(true);
    scene.draw(640, 640);
    const auto first = scene.g.renderer.render_offscreen(640, 640, scene.painter.prims());
    REQUIRE(first.pixels().size() == 640u * 640u * 4u);
    auto alpha_at = [](const gfx::Readback &img, uint32_t x, uint32_t y) {
        return img.pixels()[(static_cast<size_t>(y) * img.w + x) * 4 + 3];
    };
    CHECK(alpha_at(first, 0, 0) == 0);
    CHECK(alpha_at(first, 639, 0) == 0);
    CHECK(alpha_at(first, 0, 639) == 0);
    CHECK(alpha_at(first, 639, 639) == 0);
    CHECK(alpha_at(first, 320, 320) == 255);

    // Re-baking the low-res float backdrop in place on a second frame must preserve clean barriers and rounded clips.
    scene.shell.stage.toggle_fullscreen();
    scene.draw(640, 640);
    const auto second = scene.g.renderer.render_offscreen(640, 640, scene.painter.prims());
    CHECK(alpha_at(second, 0, 0) == 0);
    CHECK(alpha_at(second, 639, 639) == 0);
    CHECK(alpha_at(second, 320, 320) == 255);
}

TEST_CASE("player bar string keeps light-mode bead legible, bends chorus with pluck, and hides guide while dragging") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.dark = false, .motion = 1, .queue = {test::Service::song(0)}, .current = 0});
    scene.config().theme.accent = "amber";
    scene.apply_theme();
    scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "", .level = "lossless", .highlight_from = 75.0, .highlight_to = 120.0};
    };
    scene.shell.playback.jump(0);
    REQUIRE(scene.wait_until([&] {
        return scene.shell.playback.highlight().second > 0.0;
    }));
    scene.shell.playback.seek(50.0);
    scene.draw();

    const ui::Rect strip{0, 760 - PlayerBar::height, 1180, PlayerBar::height};
    const auto bar_l = PlayerBar::layout(strip);
    const ui::Rect centre = ui::center(bar_l.centre, std::min(std::max(120.f, bar_l.centre.w - 16.f), 600.f), bar_l.centre.h);
    const auto clock_st = scene.ui.theme().style(ui::type::micro, scene.ui.theme().faint(), text::tabular_nums);
    const float clock_w = std::ceil(std::max(scene.painter.measure("3:20", clock_st), scene.painter.measure("0:00", clock_st))) + 2;
    ui::Rect rail{centre.x + clock_w, bar_l.card.y + 46, centre.w - 2 * clock_w, 20};
    rail = rail.inset(10, 0);
    const float cy = rail.y + rail.h * 0.5f;

    auto x_at = [&](double sec) {
        return rail.x + rail.w * static_cast<float>(sec / 200.0);
    };
    auto count_guide_ticks = [&] {
        int n = 0;
        for (const auto &pr : scene.painter.prims()) {
            if (pr.info[0] == std::to_underlying(gfx::Kind::rect) && pr.rect[2] <= 1.5f && pr.rect[3] >= 13.f && pr.rect[3] <= 15.f && pr.rect[1] >= cy - 9.f &&
                pr.rect[1] <= cy - 5.f) {
                ++n;
            }
        }
        return n;
    };

    auto ring_contrast = [&](const gfx::Readback &img, float px, float py, int r_min, int r_max) {
        const ui::Color surf = scene.theme().surface;
        const int kx = static_cast<int>(std::lround(px));
        const int ky = static_cast<int>(std::lround(py));
        double max_diff = 0.0;
        for (int dy = -r_max; dy <= r_max; ++dy) {
            for (int dx = -r_max; dx <= r_max; ++dx) {
                const int d2 = dx * dx + dy * dy;
                if (d2 < r_min * r_min || d2 > r_max * r_max) {
                    continue;
                }
                const size_t idx = (static_cast<size_t>(ky + dy) * img.w + static_cast<size_t>(kx + dx)) * 4;
                const double r = img.pixels()[idx + 0] / 255.0;
                const double g = img.pixels()[idx + 1] / 255.0;
                const double b = img.pixels()[idx + 2] / 255.0;
                max_diff = std::max(max_diff, std::abs(r - surf.r) + std::abs(g - surf.g) + std::abs(b - surf.b));
            }
        }
        return max_diff;
    };

    // 1. Hovering far right of the bar swells the bead at 50s while keeping a visible accent ring against the light card.
    scene.point(x_at(160.0), cy);
    for (int i = 0; i < 20; ++i) {
        scene.draw_dt(1180, 760, 0.02);
    }
    CHECK(count_guide_ticks() == 1);
    {
        const auto img = scene.g.renderer.render_offscreen(1180, 760, scene.painter.prims());
        REQUIRE(img.data);
        CHECK(ring_contrast(img, x_at(50.0), cy, 3, 6) > 0.5);
    }

    // 2. Dragging across the bar hides the vertical seek-preview guide tick so it never slices through the knob.
    scene.button(x_at(50.0), cy, true, 1180, 760, 0.016);
    for (int i = 0; i < 16; ++i) {
        scene.move(x_at(65.0), cy, true, 1180, 760, 0.02);
    }
    CHECK(count_guide_ticks() == 0);

    // 3. Releasing inside the chorus plucks the string; the unplayed chorus segment must be emitted as a plucked
    // wave sub-span carrying the exact same pluck as the base string, not a detached flat rect.
    scene.button(x_at(90.0), cy, false, 1180, 760, 0.016);
    scene.draw_dt(1180, 760, 0.05);
    const gfx::Prim *base_wave = nullptr;
    const gfx::Prim *chorus_wave = nullptr;
    for (const auto &pr : scene.painter.prims()) {
        if (pr.info[0] != std::to_underlying(gfx::Kind::wave)) {
            continue;
        }
        if (std::abs(pr.rect[0] - rail.x) < 1.f && std::abs(pr.rect[2] - rail.w) < 1.f) {
            if (pr.uv[2] > pr.uv[1]) {
                chorus_wave = &pr;
            } else {
                base_wave = &pr;
            }
        }
    }
    REQUIRE(base_wave != nullptr);
    REQUIRE(chorus_wave != nullptr);
    CHECK(std::abs(base_wave->radii[1]) > 2.f);
    CHECK(chorus_wave->radii[0] == doctest::Approx(base_wave->radii[0]));
    CHECK(chorus_wave->radii[1] == doctest::Approx(base_wave->radii[1]));
    CHECK(chorus_wave->radii[2] == doctest::Approx(base_wave->radii[2]));

    // 4. Snapping onto a played chorus pearl in light mode keeps contrast against the light card instead of fading to white.
    scene.point(x_at(75.0), cy);
    for (int i = 0; i < 20; ++i) {
        scene.draw_dt(1180, 760, 0.02);
    }
    const auto played_img = scene.g.renderer.render_offscreen(1180, 760, scene.painter.prims());
    REQUIRE(played_img.data);
    CHECK(ring_contrast(played_img, x_at(75.0), cy, 0, 2) > 0.5);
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

TEST_CASE("player bar seek preview fades out safely after clearing queue and stage art stays finite at tiny height") {
    gfx::select_driver(GpuChoice::integrated);
    // 1. Hover progress bar so seek-preview is active, then clear queue while the preview bubble fades out.
    Scene scene({.motion = 1.0, .queue = {test::Service::song(0)}, .current = 0});
    scene.draw_dt(1180, 760, 0.02);

    const ui::Rect strip{0, 760 - PlayerBar::height, 1180, PlayerBar::height};
    const auto bar_l = PlayerBar::layout(strip);
    const ui::Rect centre = ui::center(bar_l.centre, std::min(std::max(120.f, bar_l.centre.w - 16.f), 600.f), bar_l.centre.h);
    const auto clock_st = scene.ui.theme().style(ui::type::micro, scene.ui.theme().faint(), text::tabular_nums);
    const float clock_w = std::ceil(std::max(scene.painter.measure("3:20", clock_st), scene.painter.measure("0:00", clock_st))) + 2;
    const ui::Rect rail = ui::Rect{centre.x + clock_w, bar_l.card.y + 46, centre.w - 2 * clock_w, 20}.inset(10, 0);
    scene.point(rail.x + rail.w * 0.5f, rail.y + rail.h * 0.5f);
    std::span<const ui::Painter::Run> hovered;
    for (int i = 0; i < 8; ++i) {
        hovered = scene.draw_dt(1180, 760, 0.03);
    }
    REQUIRE(drew(hovered, "1:40"));

    scene.shell.playback.clear();
    REQUIRE(scene.shell.playback.current() == nullptr);
    for (int i = 0; i < 8; ++i) {
        scene.draw_dt(1180, 760, 0.03);
    }

    // 2. Stage art at heights where large.cover.w == 72 (and smaller) must never divide 0/0 into NaN.
    Scene stage_scene({.queue = {test::Service::song(0)}, .current = 0});
    stage_scene.shell.stage.show(true);
    for (float page_h : {272.f, 200.f}) {
        const float win_h = page_h + Scene::titlebar + PlayerBar::height;
        stage_scene.draw(1180, win_h);
        stage_scene.draw(1180, win_h);
        for (const auto &pr : stage_scene.painter.prims()) {
            for (float v : pr.rect) {
                CHECK(std::isfinite(v));
            }
            for (float v : pr.radii) {
                CHECK(std::isfinite(v));
            }
        }
        for (const auto &run : stage_scene.painter.runs()) {
            CHECK(std::isfinite(run.box.x));
            CHECK(std::isfinite(run.box.y));
            CHECK(std::isfinite(run.box.w));
            CHECK(std::isfinite(run.box.h));
        }
    }
}

TEST_CASE("radio Next in Dynamic Island and tray popup refreshes the track before drawing the heart button") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    scene.service.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "", .level = "lossless"};
    };
    scene.draw();
    const Track liked_song = test::Service::song(1);
    const Track next_song = test::Service::song(0);
    REQUIRE(scene.shell.library.liked(liked_song));
    REQUIRE_FALSE(scene.shell.library.liked(next_song));

    // Synchronously replace the radio queue on skip(1), invalidating pointers into the previous queue buffer.
    scene.shell.playback.on_radio_skip = [&](SourceKey src) {
        scene.shell.playback.play_radio(std::move(src), {next_song}, 0);
    };

    // 1. Dynamic Island.
    scene.shell.desktop.set_island(true);
    scene.shell.playback.play_radio(Source::netease, {liked_song}, 0);
    const ui::Rect pill = scene.draw_desktop(1280, 720);
    const ui::FrameInput hover{.x = pill.x + pill.w * 0.5f, .y = pill.y + pill.h * 0.5f, .inside = true};
    scene.draw_desktop(1280, 720, hover, 0.5);
    scene.draw_desktop(1280, 720, hover, 1.0);
    REQUIRE(scene.find("heart-fill", true) != nullptr);
    const auto *island_next = scene.find("skip-forward", true);
    REQUIRE(island_next != nullptr);
    {
        const float nx = island_next->box.x + island_next->box.w * 0.5f;
        const float ny = island_next->box.y + island_next->box.h * 0.5f;
        ui::FrameInput click{.x = nx, .y = ny, .inside = true};
        click.actions = {{.x = nx, .y = ny, .button = BTN_LEFT, .press = true}, {.x = nx, .y = ny, .button = BTN_LEFT, .press = false}};
        scene.draw_desktop(1280, 720, std::move(click), 0.05);
    }
    REQUIRE(scene.shell.playback.current() != nullptr);
    CHECK(scene.shell.playback.current()->id == next_song.id);
    CHECK(scene.find("heart", true) != nullptr);
    CHECK(scene.find("heart-fill", true) == nullptr);

    // 2. TrayMenu.
    scene.shell.playback.play_radio(Source::netease, {liked_song}, 0);
    TrayMenu menu(scene.shell);
    ui::Ui tray_ui;
    double now = 1.0;
    auto tray_frame = [&](ui::FrameInput in = {}) {
        now += 1.0;
        scene.painter.begin(1, 0, 0);
        tray_ui.begin(scene.painter, scene.theme(), 1920, 1080, now, in);
        const auto action = menu.draw(tray_ui, 1920, 1080);
        tray_ui.end();
        in.consumed();
        return action;
    };
    menu.open(1860, 1060, true, now);
    CHECK(tray_frame() == TrayMenu::Action::none);
    REQUIRE(scene.find("heart-fill", true) != nullptr);
    const auto *tray_next = scene.find("skip-forward-fill", true);
    REQUIRE(tray_next != nullptr);
    {
        const float nx = tray_next->box.x + tray_next->box.w * 0.5f;
        const float ny = tray_next->box.y + tray_next->box.h * 0.5f;
        ui::FrameInput click{.x = nx, .y = ny, .inside = true};
        click.actions = {{.x = nx, .y = ny, .button = BTN_LEFT, .press = true}, {.x = nx, .y = ny, .button = BTN_LEFT, .press = false}};
        CHECK(tray_frame(std::move(click)) == TrayMenu::Action::none);
    }
    REQUIRE(scene.shell.playback.current() != nullptr);
    CHECK(scene.shell.playback.current()->id == next_song.id);
    CHECK(scene.find("heart", true) != nullptr);
    CHECK(scene.find("heart-fill", true) == nullptr);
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

TEST_CASE("settings font picker modal stays valid after leaving settings releases font cache") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.dark = true});
    scene.shell.browser.open(Page::settings);
    scene.draw(1180, 760);
    for (int i = 0; i < 6; ++i) {
        scene.wheel(760, 420, 140.f, 1180, 760, 0.05);
    }
    scene.draw(1180, 760);

    const auto *numeric_lbl = scene.find("Numeric font");
    REQUIRE(numeric_lbl != nullptr);
    const auto pill = std::ranges::find_if(scene.painter.runs(), [&](const auto &run) {
        return !run.icon && run.text == "Follow UI font" && std::abs(run.box.y - numeric_lbl->box.y) < 30.f;
    });
    REQUIRE(pill != scene.painter.runs().end());
    scene.click(*pill, 1180, 760);
    REQUIRE(scene.ui.modal_open());

    // External navigation leaves Settings (calling settings.release_cache()) before Ui::end() draws the modal.
    scene.shell.browser.open(Page::recommend);
    scene.draw(1180, 760);
    CHECK(scene.ui.modal_open());
    // Filtering inside the still-open modal re-iterates its retained font snapshot without UAF.
    scene.type("a", 1180, 760);
    CHECK(scene.ui.modal_open());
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

TEST_CASE("playlist editor preserves unknown privacy on rename and retains in-flight privacy toggle") {
    gfx::select_driver(GpuChoice::integrated);
    struct PrivacyService : test::Service {
        std::vector<std::pair<std::string, PlaylistUpdate>> updates;
        Task<Result<void>> update_playlist(std::string id, PlaylistUpdate update) override {
            updates.emplace_back(std::move(id), std::move(update));
            co_return Result<void>{};
        }
    } server;
    server.capabilities.playlist_privacy_edit = true;

    Scene scene;
    const SourceKey sk{Source::subsonic, "priv"};
    scene.shell.env.providers.add({.source = Source::subsonic, .instance = "priv", .provider = &server});
    spawn(scene.shell.library.load(sk));
    scene.draw();

    // 1. Metadata fails (initial_hidden unknown): renaming must not silently send update.hidden = false.
    server.on_playlist = [](Card) -> Task<Result<PlaylistInfo>> {
        co_return std::unexpected("offline");
    };
    scene.shell.dialogs.edit_playlist(scene.ui, Card{.source = Source::subsonic, .instance = "priv", .id = "pl-1", .title = "Secret Mix", .owned = true});
    scene.draw();
    scene.type("New ");
    const auto *save = scene.find("Save changes");
    REQUIRE(save != nullptr);
    scene.click(*save);
    REQUIRE(server.updates.size() == 1);
    CHECK(server.updates[0].first == "pl-1");
    CHECK(server.updates[0].second.name == "New Secret Mix");
    CHECK_FALSE(server.updates[0].second.hidden.has_value());

    // 2. User toggles Private while load_playlist_meta is in flight: late response must not overwrite it.
    test::Gate meta_gate;
    server.on_playlist = [&](Card) -> Task<Result<PlaylistInfo>> {
        co_await meta_gate;
        co_return PlaylistInfo{.hidden = false};
    };
    scene.shell.dialogs.edit_playlist(scene.ui, Card{.source = Source::subsonic, .instance = "priv", .id = "pl-2", .title = "Mix", .owned = true});
    scene.draw();
    REQUIRE(meta_gate.waiting());
    const auto *priv_lbl = scene.find("Private playlist");
    const auto *priv_sub = scene.find("Only you can see it");
    REQUIRE(priv_lbl != nullptr);
    REQUIRE(priv_sub != nullptr);
    const float toggle_x = 1180.f * 0.5f + 420.f * 0.5f - 28.f - 20.f;
    const float toggle_y = (priv_lbl->box.y + priv_sub->box.bottom()) * 0.5f;
    scene.click(toggle_x, toggle_y);
    meta_gate.release();
    scene.draw();
    save = scene.find("Save changes");
    REQUIRE(save != nullptr);
    scene.click(*save);
    REQUIRE(server.updates.size() == 2);
    CHECK(server.updates[1].first == "pl-2");
    CHECK(server.updates[1].second.hidden == true);
}

TEST_CASE("atlas sheet rejects oversized glyph widths before allocating a new shelf") {
    gfx::select_driver(GpuChoice::integrated);
    Scene scene;
    const auto &under = scene.shaper.shape("_");
    REQUIRE(under.glyphs.size() == 1);
    REQUIRE(under.width > 0.f);
    const auto &g = under.glyphs[0];

    // Width exceeds initial 1024px sheet while height stays well under 1024px: must grow sheet to 2048px, never upload OOB.
    REQUIRE(scene.atlas.size() == 1024);
    const auto &grown = scene.atlas.glyph(g.face, g.gid, 1400.f / under.width, 0);
    CHECK(scene.atlas.size() == 2048);
    CHECK(grown.w > 1024);
    CHECK(grown.w <= 2048);
    CHECK(grown.h < 1024);
    scene.painter.begin(1, 0, 0);
    const auto img = scene.g.renderer.render_offscreen(64, 64, scene.painter.prims());
    REQUIRE(img.data);

    // Width exceeding the 2048px maximum returns an empty entry without wiping the sheet or issuing OOB uploads.
    scene.atlas.begin_frame();
    const auto &too_wide = scene.atlas.glyph(g.face, g.gid, 3200.f / under.width, 0);
    CHECK(too_wide.w == 0);
    CHECK_FALSE(scene.atlas.reset());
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

TEST_CASE("stage inline quality switcher, audio info modal, and song menu show only supported tiers and persist per-track quality") {
    gfx::select_driver(GpuChoice::integrated);
    test::Service kugou_srv;
    const Track ncm_song = test::Service::song(0);
    const Track kg_song{.id = "kg1", .title = "Kugou Song", .artist = "Artist", .duration = 180, .source = Source::kugou};
    Scene scene({.queue = {ncm_song, kg_song}, .current = 0});
    scene.shell.env.providers.add(Source::kugou, kugou_srv);
    scene.config().playback.lyric_fallback = false;
    std::vector<Quality> ncm_reqs;
    scene.service.on_stream = [&](Track, Quality q) -> Task<Result<Stream>> {
        ncm_reqs.push_back(q);
        const std::string lvl(quality_info(q == Quality::master ? Quality::hires : q).key);
        co_return Stream{.url = "",
                         .level = lvl,
                         .format = lvl == "lossless" || lvl == "hires" ? "flac" : "mp3",
                         .sample_rate = 44100,
                         .bit_depth = lvl == "hires"      ? 24
                                      : lvl == "lossless" ? 16
                                                          : 0,
                         .available_qualities = static_cast<uint8_t>(quality_bit(Quality::standard) | quality_bit(Quality::higher) | quality_bit(Quality::exhigh) |
                                                                     quality_bit(Quality::lossless) | quality_bit(Quality::hires))};
    };
    kugou_srv.on_stream = [](Track, Quality) -> Task<Result<Stream>> {
        co_return Stream{.url = "", .level = "exhigh", .format = "mp3", .bitrate = 320};
    };
    scene.shell.playback.jump(0);

    // 1. Stage inline quality trigger shows only supported tiers (omitting Master) and persists per-track quality.
    scene.shell.stage.show(true);
    scene.draw(1180, 760);
    const auto stage_runs = scene.draw(1180, 760);
    REQUIRE(drew(stage_runs, "Hi-Res"));
    const auto *q_inline = scene.find("Hi-Res");
    REQUIRE(q_inline != nullptr);
    const auto qmenu = scene.click(*q_inline, 1180, 760);
    CHECK(drew(qmenu, "Standard (128 kbps)"));
    CHECK(drew(qmenu, "Hi-Res (FLAC 24-bit)"));
    CHECK_FALSE(drew(qmenu, "Master (24-bit / 192 kHz)"));
    const auto *std_item = scene.find("Standard (128 kbps)");
    REQUIRE(std_item != nullptr);
    scene.click(*std_item, 1180, 760);
    CHECK(ncm_reqs.back() == Quality::standard);
    CHECK(scene.shell.playback.track_quality(ncm_song) == Quality::standard);

    // 2. Clicking the audio spec opens Audio info modal, whose quality picker switches the active track too.
    const auto stage_runs2 = scene.draw(1180, 760);
    const auto spec = std::ranges::find_if(stage_runs2, [](const ui::Painter::Run &run) {
        return !run.icon && run.text.find("MP3") != std::string::npos;
    });
    REQUIRE(spec != stage_runs2.end());
    const auto info_runs = scene.click(*spec, 1180, 760);
    REQUIRE(scene.ui.modal_open());
    const auto *qkey = scene.find("Audio quality");
    REQUIRE(qkey != nullptr);
    const ui::Painter::Run *modal_qbtn = nullptr;
    for (const auto &run : info_runs) {
        if (!run.icon && run.text == "Standard" && run.box.x > qkey->box.right() && std::abs(run.box.y - qkey->box.y) < 20.f) {
            modal_qbtn = &run;
            break;
        }
    }
    REQUIRE(modal_qbtn != nullptr);
    const auto modal_menu = scene.click(*modal_qbtn, 1180, 760);
    CHECK(drew(modal_menu, "Hi-Res (FLAC 24-bit)"));
    CHECK_FALSE(drew(modal_menu, "Master (24-bit / 192 kHz)"));
    const auto *hires_item = scene.find("Hi-Res (FLAC 24-bit)");
    REQUIRE(hires_item != nullptr);
    scene.click(*hires_item, 1180, 760);
    CHECK(ncm_reqs.back() == Quality::hires);
    CHECK(scene.shell.playback.track_quality(ncm_song) == Quality::hires);
    scene.ui.close_modal();
    scene.draw(1180, 760);

    // 3. Stage "..." menu exposes Audio quality cascading submenu beside the parent menu.
    scene.shell.playback.jump(1);
    scene.draw(1180, 760);
    const auto kg_runs = scene.draw(1180, 760);
    const auto more_it = std::ranges::find_if(kg_runs, [](const ui::Painter::Run &run) {
        return run.icon && run.text == "ellipsis";
    });
    REQUIRE(more_it != kg_runs.end());
    const ui::Painter::Run more = *more_it;
    const auto song_menu = scene.click(more, 1180, 760);
    const auto q_entry = std::ranges::find_if(song_menu, [](const ui::Painter::Run &run) {
        return !run.icon && run.text.find("Audio quality") != std::string::npos;
    });
    REQUIRE(q_entry != song_menu.end());
    const auto kg_qmenu = scene.click(*q_entry, 1180, 760);
    CHECK(drew(kg_qmenu, "Song info"));
    CHECK(drew(kg_qmenu, "Standard (128 kbps)"));
    CHECK(drew(kg_qmenu, "Very high (320 kbps)"));
    CHECK_FALSE(drew(kg_qmenu, "High (192 kbps)"));
    CHECK_FALSE(drew(kg_qmenu, "Lossless (FLAC 16-bit)"));
    scene.key(XKB_KEY_Escape, 0, 1180, 760);

    // 3b. Playback speed cascading submenu on active track keeps parent visible, persists per-track in lyren.db
    //     without cluttering Stage, and resets to 1x on other songs.
    const auto song_menu_spd = scene.click(more, 1180, 760);
    const auto spd_entry = std::ranges::find_if(song_menu_spd, [](const ui::Painter::Run &run) {
        return !run.icon && run.text.find("Playback speed") != std::string::npos;
    });
    REQUIRE(spd_entry != song_menu_spd.end());
    const auto spd_menu = scene.click(*spd_entry, 1180, 760);
    CHECK(drew(spd_menu, "Song info"));
    REQUIRE(scene.ui.menu_open());
    const auto *spd15 = scene.find("1.5x");
    REQUIRE(spd15 != nullptr);
    const auto after_spd = scene.click(*spd15, 1180, 760);
    CHECK(scene.shell.playback.speed() == doctest::Approx(1.5f));
    CHECK(scene.shell.playback.track_speed(kg_song) == doctest::Approx(1.5f));
    CHECK(scene.shell.playback.track_speed(ncm_song) == doctest::Approx(1.0f));
    CHECK_FALSE(drew(after_spd, "1.5x"));
    scene.shell.playback.jump(0);
    CHECK(scene.shell.playback.speed() == doctest::Approx(1.0f));

    // 4. Crossfade dropdown setting persists selected duration.
    scene.shell.stage.show(false);
    scene.shell.browser.open(Page::settings);
    scene.draw(1180, 760);
    const auto *pb_tab = scene.find("Playback");
    REQUIRE(pb_tab != nullptr);
    scene.click(*pb_tab, 1180, 760);
    const auto *cf_lbl = scene.find("Crossfade");
    REQUIRE(cf_lbl != nullptr);
    const auto cf_pill = std::ranges::find_if(scene.painter.runs(), [&](const auto &run) {
        return !run.icon && run.text == "Off" && std::abs(run.box.y - cf_lbl->box.y) < 30.f;
    });
    REQUIRE(cf_pill != scene.painter.runs().end());
    scene.click(*cf_pill, 1180, 760);
    REQUIRE(scene.ui.menu_open());
    const auto *cf3 = scene.find("3s");
    REQUIRE(cf3 != nullptr);
    scene.click(*cf3, 1180, 760);
    CHECK(scene.setting_changes.back() == std::tuple<std::string, std::string, std::string>{"playback", "crossfade", "3"});
}
