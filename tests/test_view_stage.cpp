#include <doctest/doctest.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <cmath>
#include <filesystem>
#include <fstream>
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

    // 4. Local library stays resident in My music alongside Offline songs without switching the active platform,
    // and switching playback from an online song to a local song closes following stage comments cleanly.
    local::LocalLibrary local_lib(scene.shell.env.loop);
    scene.shell.env.local = &local_lib;
    scene.shell.stage.show(true);
    scene.shell.open_comments(Source::netease, Subject::song, test::Service::song(0).id, "Song", "", true);
    scene.draw();
    CHECK(scene.shell.panel.kind() == SidePanel::Kind::comments);
    scene.shell.playback.play({Track{.id = "/tmp/local-tone.flac", .title = "Local Tone", .artist = "Local", .duration = 1, .source = Source::local}}, 0);
    scene.draw();
    CHECK(scene.shell.panel.kind() == SidePanel::Kind::none);
    scene.shell.stage.show(false);
    scene.shell.browser.open(Page::local);
    CHECK(scene.shell.browser.route().page == Page::local);
    CHECK(scene.shell.browser.active() == Source::netease);
    const auto local_runs = scene.draw();
    CHECK(drew(local_runs, "Local library"));
    CHECK(drew(local_runs, "Offline songs"));
    scene.shell.env.local = nullptr;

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
    scene.shell.playback.on_radio_skip = [&](SourceKey src, int) {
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

    // 4. Default audio quality and Crossfade dropdown settings persist their selected values.
    scene.shell.stage.show(false);
    scene.shell.browser.open(Page::settings);
    scene.draw(1180, 760);
    const auto *pb_tab = scene.find("Playback");
    REQUIRE(pb_tab != nullptr);
    scene.click(*pb_tab, 1180, 760);
    const auto *dq_lbl = scene.find("Default audio quality");
    REQUIRE(dq_lbl != nullptr);
    const auto dq_pill = std::ranges::find_if(scene.painter.runs(), [&](const auto &run) {
        return !run.icon && run.text == "Master" && std::abs(run.box.y - dq_lbl->box.y) < 30.f;
    });
    REQUIRE(dq_pill != scene.painter.runs().end());
    scene.click(*dq_pill, 1180, 760);
    REQUIRE(scene.ui.menu_open());
    const auto *dq_lossless = scene.find("Lossless");
    const auto *dq_spec = scene.find("FLAC 16-bit");
    REQUIRE(dq_lossless != nullptr);
    REQUIRE(dq_spec != nullptr);
    CHECK(dq_spec->box.x > dq_lossless->box.right());
    scene.click(*dq_lossless, 1180, 760);
    CHECK(scene.setting_changes.back() == std::tuple<std::string, std::string, std::string>{"playback", "quality", "\"lossless\""});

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
