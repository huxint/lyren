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
#include "scene.hpp"
#include "sys/paths.hpp"
#include "temp_dir.hpp"

using namespace lyren;
using test::drew;
using test::overlaps;
using test::Scene;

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

TEST_CASE("settings plan B: wheel-stepping pills, EQ preset popover preview/revert, fader reset, and 10-band sweep") {
    using Change = std::tuple<std::string, std::string, std::string>;
    gfx::select_driver(GpuChoice::integrated);
    Scene scene({.dark = true, .motion = 0.0});
    scene.config().playback.eq.enabled = true;
    scene.shell.browser.open(Page::settings);
    scene.draw(1180, 1080);

    auto find_beside = [&](std::string_view label, std::string_view value) -> const ui::Painter::Run & {
        const auto *lbl = scene.find(label);
        REQUIRE(lbl != nullptr);
        const auto it = std::ranges::find_if(scene.painter.runs(), [&](const auto &r) {
            return !r.icon && r.text == value && std::abs(r.box.y - lbl->box.y) < 30.f;
        });
        REQUIRE(it != scene.painter.runs().end());
        return *it;
    };
    auto find_bands_change = [&]() -> std::string {
        const auto it = std::ranges::find_if(scene.setting_changes, [](const Change &c) {
            return std::get<0>(c) == "playback.eq" && std::get<1>(c) == "bands";
        });
        REQUIRE(it != scene.setting_changes.end());
        return std::get<2>(*it);
    };

    // 1. Collapsed select pill accumulates smooth touchpad deltas, steps once past threshold, clamps at ends, and consumes scroll_y.
    const auto &size_pill = find_beside("Text size", "Default");
    const float sx = size_pill.box.x + size_pill.box.w * 0.5f, sy = size_pill.box.y + size_pill.box.h * 0.5f;
    const ui::Id app_scroll = ui::sub_id(scene.ui.id("settings-pane"), 0);
    scene.setting_changes.clear();
    scene.step(1180, 1080, {.x = sx, .y = sy, .inside = true, .scroll_y = 14.f, .wheel = false}, 0.016);
    scene.step(1180, 1080, {.x = sx, .y = sy, .inside = true, .scroll_y = 14.f, .wheel = false}, 0.016);
    CHECK(scene.setting_changes.empty());
    CHECK(scene.ui.scroll_offset(app_scroll) == doctest::Approx(0.f));
    scene.step(1180, 1080, {.x = sx, .y = sy, .inside = true, .scroll_y = 14.f, .wheel = false}, 0.016);
    REQUIRE_FALSE(scene.setting_changes.empty());
    CHECK(scene.setting_changes.back() == Change{"theme", "font_size", "15"});
    CHECK(scene.ui.scroll_offset(app_scroll) == doctest::Approx(0.f));

    scene.config().theme.font_size = 16;
    scene.draw(1180, 1080);
    scene.setting_changes.clear();
    scene.wheel(sx, sy, 48.f, 1180, 1080, 0.05);
    CHECK(scene.setting_changes.empty());
    CHECK(scene.ui.scroll_offset(app_scroll) == doctest::Approx(0.f));

    // 2. Playback tab: EQ preset wheel step, 2-col popover hover preview/revert/Escape/commit.
    const auto *pb_tab = scene.find("Playback");
    REQUIRE(pb_tab != nullptr);
    scene.click(*pb_tab, 1180, 1080);
    scene.draw(1180, 1080);

    const auto &preset_pill = find_beside("Preset", "Flat");
    const float px = preset_pill.box.x + preset_pill.box.w * 0.5f, py = preset_pill.box.y + preset_pill.box.h * 0.5f;
    scene.setting_changes.clear();
    scene.wheel(px, py, 48.f, 1180, 1080, 0.05);
    REQUIRE(scene.setting_changes.size() >= 2);
    CHECK(scene.setting_changes[0] == Change{"playback.eq", "preset", "\"bass\""});

    scene.setting_changes.clear();
    const auto pop_runs = scene.click(px, py, 1180, 1080);
    CHECK(drew(pop_runs, "Rock"));
    CHECK(drew(pop_runs, "Late night"));

    // Hovering "Rock" previews its bands live without persisting; moving away reverts to Flat.
    const auto *rock = scene.find("Rock");
    REQUIRE(rock != nullptr);
    scene.point(rock->box.x + 12.f, rock->box.y + rock->box.h * 0.5f);
    scene.draw(1180, 1080);
    const auto prev_runs = scene.draw(1180, 1080);
    CHECK(drew(prev_runs, "+3.5"));
    CHECK(drew(prev_runs, "-1.5"));
    CHECK(scene.setting_changes.empty());
    scene.point(20.f, 20.f);
    scene.draw(1180, 1080);
    CHECK_FALSE(drew(scene.draw(1180, 1080), "+3.5"));

    // Hovering "Vocal" and pressing Escape closes and reverts without persisting; clicking commits.
    const auto *vocal = scene.find("Vocal");
    REQUIRE(vocal != nullptr);
    scene.point(vocal->box.x + 12.f, vocal->box.y + vocal->box.h * 0.5f);
    scene.draw(1180, 1080);
    CHECK(drew(scene.draw(1180, 1080), "+3.5"));
    const auto after_esc = scene.key(XKB_KEY_Escape, 0, 1180, 1080);
    CHECK_FALSE(drew(after_esc, "Late night"));
    CHECK_FALSE(drew(after_esc, "+3.5"));
    CHECK(scene.setting_changes.empty());

    scene.click(px, py, 1180, 1080);
    const auto *vocal_pick = scene.find("Vocal");
    REQUIRE(vocal_pick != nullptr);
    CHECK_FALSE(drew(scene.click(*vocal_pick, 1180, 1080), "Late night"));
    REQUIRE(scene.setting_changes.size() >= 2);
    CHECK(scene.setting_changes[0] == Change{"playback.eq", "preset", "\"vocal\""});

    // 3. Preamp tactile fader: wheel adjusts +0.5 dB, clicking value readout resets to 0.0 dB.
    const auto *preamp_val = scene.find("+0.0 dB");
    REQUIRE(preamp_val != nullptr);
    scene.setting_changes.clear();
    scene.wheel(preamp_val->box.x + preamp_val->box.w * 0.5f, preamp_val->box.y + preamp_val->box.h * 0.5f, -48.f, 1180, 1080, 0.05);
    REQUIRE_FALSE(scene.setting_changes.empty());
    CHECK(scene.setting_changes.back() == Change{"playback.eq", "preamp", "0.5"});

    scene.config().playback.eq.preamp = 3.5;
    scene.draw(1180, 1080);
    const auto *preamp_pos = scene.find("+3.5 dB");
    REQUIRE(preamp_pos != nullptr);
    scene.setting_changes.clear();
    scene.click(*preamp_pos, 1180, 1080);
    REQUIRE_FALSE(scene.setting_changes.empty());
    CHECK(scene.setting_changes.back() == Change{"playback.eq", "preamp", "0.0"});

    // 4. 10-band EQ: horizontal sweep across bands 0..2 commits all swept bands, and wheel nudges a single band.
    const auto *b0 = scene.find("31"), *b2 = scene.find("125");
    REQUIRE(b0 != nullptr);
    REQUIRE(b2 != nullptr);
    const float y_hi = b0->box.y - 100.f;
    scene.setting_changes.clear();
    scene.button(b0->box.x + b0->box.w * 0.5f, y_hi, true, 1180, 1080, 0.016);
    scene.move(b2->box.x + b2->box.w * 0.5f, y_hi, true, 1180, 1080, 0.016);
    scene.button(b2->box.x + b2->box.w * 0.5f, y_hi, false, 1180, 1080, 0.016);
    const std::string swept = find_bands_change();
    CHECK_FALSE(swept.contains("[0.0,"));
    CHECK(swept.ends_with(", 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]"));

    scene.config().playback.eq.bands = {};
    scene.draw(1180, 1080);
    scene.setting_changes.clear();
    scene.wheel(b0->box.x + b0->box.w * 0.5f, b0->box.y - 60.f, -48.f, 1180, 1080, 0.05);
    CHECK(find_bands_change() == "[0.5, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]");

    // Disabling EQ flattens the visual bank (hiding non-zero dB readouts) without erasing stored band config.
    scene.config().playback.eq.bands[5] = 3.5f;
    CHECK(drew(scene.draw(1180, 1080), "+3.5"));
    scene.config().playback.eq.enabled = false;
    CHECK_FALSE(drew(scene.draw(1180, 1080), "+3.5"));
    CHECK(scene.config().playback.eq.bands[5] == doctest::Approx(3.5f));
}
