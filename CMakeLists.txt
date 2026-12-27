cmake_minimum_required(VERSION 4.0)
project(lyren VERSION 0.1.14 LANGUAGES C CXX) # x-release-please-version

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(LYREN_LTO "Optimize across translation units in Release builds" ON)
option(LYREN_NATIVE "Tune optimized builds for this machine's CPU" OFF)
option(LYREN_WERROR "Treat project compiler warnings as errors" OFF)
if(LYREN_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(LANGUAGES C CXX)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

include(CTest)
option(LYREN_TEST_GRAPHICS "Include tests requiring Wayland and Vulkan in CTest" OFF)

include(cmake/Deps.cmake)
include(cmake/WaylandProtocols.cmake)
include(cmake/Shaders.cmake)

# Icons: every SVG under assets/icons is embedded and looked up by file name.
file(GLOB ICON_FILES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/assets/icons/*.svg)
set(icon_arrays "")
set(icon_entries "")
foreach(f ${ICON_FILES})
    get_filename_component(name ${f} NAME_WE)
    string(MAKE_C_IDENTIFIER ${name} id)
    string(APPEND icon_arrays "static const unsigned char svg_${id}[] = {\n#embed \"icons/${name}.svg\" suffix(, 0)\n};\n")
    string(APPEND icon_entries "    {\"${name}\", reinterpret_cast<const char*>(svg_${id})},\n")
endforeach()
file(
    CONFIGURE
    OUTPUT
    ${CMAKE_BINARY_DIR}/generated/icon_data.cpp
    CONTENT
    "// Generated from assets/icons by CMakeLists.txt.
#include \"text/icons.hpp\"

namespace lyren::text {
${icon_arrays}
const IconSource icon_sources[] = {
${icon_entries}};
const std::size_t icon_source_count = std::size(icon_sources);
}
"
    @ONLY)

# GNOME Shell extension: embed files under contrib/gnome-shell so Lyren can install/update it from Settings.
file(
    GLOB GNOME_EXT_FILES CONFIGURE_DEPENDS
    ${CMAKE_SOURCE_DIR}/contrib/gnome-shell/lyren-lyrics@huxint.github.io/*.js
    ${CMAKE_SOURCE_DIR}/contrib/gnome-shell/lyren-lyrics@huxint.github.io/*.json
    ${CMAKE_SOURCE_DIR}/contrib/gnome-shell/lyren-lyrics@huxint.github.io/*.css)
list(SORT GNOME_EXT_FILES)
set(gnome_ext_arrays "")
set(gnome_ext_entries "")
foreach(f ${GNOME_EXT_FILES})
    get_filename_component(name ${f} NAME)
    string(MAKE_C_IDENTIFIER ${name} id)
    string(APPEND gnome_ext_arrays "static const unsigned char ext_${id}[] = {\n#embed \"lyren-lyrics@huxint.github.io/${name}\"\n};\n")
    string(APPEND gnome_ext_entries "    {\"${name}\", {reinterpret_cast<const char *>(ext_${id}), sizeof(ext_${id})}},\n")
endforeach()
file(
    CONFIGURE
    OUTPUT
    ${CMAKE_BINARY_DIR}/generated/gnome_extension_data.cpp
    CONTENT
    "// Generated from contrib/gnome-shell by CMakeLists.txt.
#include \"sys/gnome_extension.hpp\"

namespace lyren {
namespace {
${gnome_ext_arrays}
const EmbeddedExtensionFile embedded_files[] = {
${gnome_ext_entries}};
} // namespace

std::span<const EmbeddedExtensionFile> gnome_extension_files() {
    return embedded_files;
}
} // namespace lyren
"
    @ONLY)

# Core utilities, config and credential storage (no HTTP, audio, providers or graphics).
add_library(
    lyren_core STATIC
    src/core/log.cpp
    src/core/i18n.cpp
    src/core/loop.cpp
    src/core/utf8.cpp
    src/core/encoding.cpp
    src/core/crypto.cpp
    src/sys/paths.cpp
    src/sys/config.cpp
    src/sys/creds.cpp)
target_include_directories(lyren_core PUBLIC src)
target_link_libraries(lyren_core PRIVATE PkgConfig::CORE PkgConfig::SDBUS glaze Threads::Threads)
set_source_files_properties(src/core/i18n.cpp src/sys/config.cpp PROPERTIES COMPILE_OPTIONS "--embed-dir=${CMAKE_SOURCE_DIR}/assets")
target_compile_options(
    lyren_core
    PUBLIC -Wall
           -Wextra
           -Wno-missing-field-initializers
           $<$<BOOL:${LYREN_WERROR}>:-Werror>
           $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
           $<$<COMPILE_LANGUAGE:CXX>:-fcontracts>
           $<$<COMPILE_LANGUAGE:CXX>:$<IF:$<CONFIG:Debug>,-fcontract-evaluation-semantic=enforce,-fcontract-evaluation-semantic=ignore>>
           $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:-fno-trapping-math;-fno-math-errno;-fno-signed-zeros;-ffunction-sections;-fdata-sections>)
target_link_options(lyren_core PUBLIC -fcontracts $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:-Wl,--gc-sections>)
if(LYREN_NATIVE)
    target_compile_options(lyren_core PUBLIC $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:-march=native>)
endif()

# HTTP, media contracts, lyrics and audio playback engine.
add_library(
    lyren_media STATIC
    src/net/http.cpp
    src/net/fetch.cpp
    src/audio/spool.cpp
    src/audio/decoder.cpp
    src/audio/dec_mp3.cpp
    src/audio/dec_flac.cpp
    src/audio/dec_vorbis.cpp
    src/audio/dec_opus.cpp
    src/audio/dec_wav.cpp
    src/audio/dec_mp4.cpp
    src/audio/eq.cpp
    src/audio/tempo.cpp
    src/audio/output.cpp
    src/audio/player.cpp
    src/media/types.cpp
    src/media/provider.cpp
    src/media/lyrics.cpp)
target_include_directories(lyren_media SYSTEM PUBLIC ${PIPEWIRE_INCLUDE_DIRS})
target_link_libraries(lyren_media PUBLIC lyren_core PkgConfig::MEDIA ${PIPEWIRE_LINK_LIBRARIES} PRIVATE glaze)
# PipeWire's pkg-config emits -fno-strict-aliasing -fno-strict-overflow for spa/pod macros; scope them to output.cpp only.
set_source_files_properties(src/audio/output.cpp PROPERTIES COMPILE_OPTIONS "${PIPEWIRE_CFLAGS_OTHER}")

# Streaming platform adapters.
add_library(
    lyren_providers STATIC
    src/ncm/crypto.cpp
    src/ncm/xeapi.cpp
    src/ncm/client.cpp
    src/ncm/netease.cpp
    src/ncm/netease_social.cpp
    src/qq/crypto.cpp
    src/qq/auth.cpp
    src/qq/client.cpp
    src/qq/qq.cpp
    src/qq/qq_catalog.cpp
    src/qq/qq_account.cpp
    src/qishui/client.cpp
    src/qishui/qishui.cpp
    src/qishui/media.cpp
    src/kugou/client.cpp
    src/kugou/kugou.cpp
    src/kugou/kugou_catalog.cpp
    src/kugou/kugou_library.cpp
    src/kugou/lyrics.cpp
    src/bodian/client.cpp
    src/bodian/bodian.cpp
    src/subsonic/subsonic.cpp)
target_link_libraries(lyren_providers PUBLIC lyren_media glaze)

# Reusable window, rendering and UI code; tests do not need the application shell or audio/provider stack.
add_library(
    lyren_ui STATIC
    ${CMAKE_BINARY_DIR}/generated/icon_data.cpp
    src/wl/display.cpp
    src/wl/input.cpp
    src/wl/clipboard.cpp
    src/wl/surface.cpp
    src/wl/window.cpp
    src/wl/layer.cpp
    src/gfx/context.cpp
    src/gfx/renderer.cpp
    src/gfx/image.cpp
    src/text/fonts.cpp
    src/text/shaper.cpp
    src/text/atlas.cpp
    src/text/icons.cpp
    src/ui/theme.cpp
    src/ui/painter.cpp
    src/ui/motion.cpp
    src/ui/text_edit.cpp
    src/ui/ui.cpp
    src/ui/widgets.cpp
    src/ui/text_box.cpp
    src/ui/frames.cpp
    src/ui/shortcuts.cpp)
set_source_files_properties(src/text/icons.cpp ${CMAKE_BINARY_DIR}/generated/icon_data.cpp PROPERTIES COMPILE_OPTIONS "--embed-dir=${CMAKE_SOURCE_DIR}/assets")
target_link_libraries(lyren_ui PUBLIC lyren_core PkgConfig::UI Vulkan::Headers PRIVATE glaze PkgConfig::IMAGE GIF::GIF nanosvg)

# Headless application models (no Wayland, Vulkan, image, UI or concrete provider dependencies).
add_library(
    lyren_model STATIC
    ${CMAKE_BINARY_DIR}/generated/gnome_extension_data.cpp
    src/sys/bus.cpp
    src/sys/mpris.cpp
    src/sys/lyrics_bus.cpp
    src/sys/gnome_extension.cpp
    src/sys/tray.cpp
    src/sys/portal_shortcuts.cpp
    src/local/local.cpp
    src/app/state.cpp
    src/app/store.cpp
    src/app/model/playback.cpp
    src/app/model/matcher.cpp
    src/app/model/local_playlists.cpp
    src/app/model/pins.cpp
    src/app/model/library.cpp
    src/app/model/catalog.cpp
    src/app/model/social.cpp
    src/app/model/comments.cpp
    src/app/model/browser.cpp
    src/app/model/accounts.cpp
    src/app/model/updates.cpp)
set_source_files_properties(${CMAKE_BINARY_DIR}/generated/gnome_extension_data.cpp PROPERTIES COMPILE_OPTIONS "--embed-dir=${CMAKE_SOURCE_DIR}/contrib/gnome-shell")
set_source_files_properties(src/app/model/updates.cpp PROPERTIES COMPILE_DEFINITIONS "LYREN_VERSION=\"${PROJECT_VERSION}\"")
target_link_libraries(lyren_model PUBLIC lyren_media PkgConfig::SDBUS PRIVATE glaze PkgConfig::QRENCODE PkgConfig::SQLITE3 PkgConfig::TAGLIB)

add_library(
    lyren_lib STATIC
    src/app/images.cpp
    src/app/app.cpp
    src/app/script.cpp
    src/app/view/draw.cpp
    src/app/view/part.cpp
    src/app/view/shell.cpp
    src/app/view/chrome.cpp
    src/app/view/pages.cpp
    src/app/view/page_recommend.cpp
    src/app/view/page_discover.cpp
    src/app/view/page_collection.cpp
    src/app/view/page_stats.cpp
    src/app/view/tracks.cpp
    src/app/view/dialogs.cpp
    src/app/view/account_dialog.cpp
    src/app/view/settings.cpp
    src/app/view/profile.cpp
    src/app/view/feed.cpp
    src/app/view/side_panel.cpp
    src/app/view/comments_view.cpp
    src/app/view/player_bar.cpp
    src/app/view/lyric_card.cpp
    src/app/view/stage.cpp
    src/app/view/desktop.cpp
    src/app/view/tray_menu.cpp)
target_link_libraries(lyren_lib PUBLIC lyren_model lyren_ui lyren_providers PRIVATE nexus)
# nexus uses std::atomic_thread_fence internally; GCC emits -Wtsan even through -isystem headers.
set_source_files_properties(src/app/images.cpp PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Wno-tsan>")
add_wayland_protocols(
    lyren_ui
    ${WP_DIR}/stable/xdg-shell/xdg-shell.xml
    ${WP_DIR}/stable/viewporter/viewporter.xml
    ${WP_DIR}/stable/tablet/tablet-v2.xml
    ${WP_DIR}/staging/cursor-shape/cursor-shape-v1.xml
    ${WP_DIR}/staging/fractional-scale/fractional-scale-v1.xml
    ${WP_DIR}/staging/xdg-activation/xdg-activation-v1.xml
    ${WP_DIR}/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml
    ${WP_DIR}/unstable/text-input/text-input-unstable-v3.xml
    ${CMAKE_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml)
add_shaders(lyren_ui src/gfx/renderer.cpp shaders/ui.vert shaders/ui.frag)

add_executable(lyren src/main.cpp)
target_link_libraries(lyren PRIVATE lyren_lib)

include(GNUInstallDirs)
install(TARGETS lyren RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
set(lyren_icon_dir "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps")
install(FILES assets/lyren.svg DESTINATION "${lyren_icon_dir}")
# Application menus can load the SVG directly before refreshing the icon theme cache.
install(CODE "
    set(lyren_icon_path \"${lyren_icon_dir}/lyren.svg\")
    set(lyren_desktop_path \"${CMAKE_INSTALL_DATADIR}/applications/lyren.desktop\")
    cmake_path(ABSOLUTE_PATH lyren_icon_path BASE_DIRECTORY \"\${CMAKE_INSTALL_PREFIX}\")
    cmake_path(ABSOLUTE_PATH lyren_desktop_path BASE_DIRECTORY \"\${CMAKE_INSTALL_PREFIX}\")
    configure_file(\"${CMAKE_CURRENT_SOURCE_DIR}/assets/lyren.desktop.in\" \"\$ENV{DESTDIR}\${lyren_desktop_path}\" @ONLY)
    list(APPEND CMAKE_INSTALL_MANIFEST_FILES \"\${lyren_desktop_path}\")
")
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/lyren)

add_executable(lyren-probe tools/lyren-probe.cpp)
target_link_libraries(lyren-probe PRIVATE lyren_providers PkgConfig::QRENCODE)

if(BUILD_TESTING)
    add_library(lyren_test_main OBJECT tests/main.cpp)
    target_link_libraries(lyren_test_main PUBLIC doctest::doctest PRIVATE lyren_core)

    add_executable(
        lyren_tests
        tests/test_loop.cpp
        tests/test_result.cpp
        tests/test_config.cpp
        tests/test_i18n.cpp
        tests/test_text.cpp
        tests/test_utf8.cpp
        tests/test_encoding.cpp
        tests/test_ui.cpp
        tests/test_audio.cpp
        tests/test_http.cpp
        tests/test_ncm.cpp
        tests/test_xeapi.cpp
        tests/test_qq.cpp
        tests/test_kugou.cpp
        tests/test_bodian.cpp
        tests/test_qishui.cpp
        tests/test_subsonic.cpp
        tests/test_provider.cpp
        tests/test_timeline.cpp
        tests/test_lyrics.cpp
        tests/test_image.cpp
        tests/test_model.cpp
        tests/test_playback.cpp
        tests/test_local.cpp
        tests/test_properties.cpp)
    target_link_libraries(lyren_tests PRIVATE lyren_model lyren_ui lyren_providers PkgConfig::IMAGE PkgConfig::TAGLIB lyren_test_main)
    set_source_files_properties(
        tests/test_audio.cpp tests/test_local.cpp tests/test_model.cpp tests/test_playback.cpp tests/test_properties.cpp tests/test_qishui.cpp
        PROPERTIES COMPILE_DEFINITIONS LYREN_TEST_DATA="${CMAKE_SOURCE_DIR}/tests/data")
    add_test(NAME unit COMMAND lyren_tests)
    set_tests_properties(unit PROPERTIES ENVIRONMENT "XDG_CACHE_HOME=${CMAKE_BINARY_DIR}/test-cache;NO_PROXY=127.0.0.1;no_proxy=127.0.0.1")
    add_test(NAME no_alsa COMMAND ${CMAKE_COMMAND} "-DEXECUTABLES=$<TARGET_FILE:lyren>;$<TARGET_FILE:lyren-probe>" -P ${CMAKE_SOURCE_DIR}/tests/no_alsa.cmake)

    find_program(LYREN_DBUS_RUN_SESSION dbus-run-session)
    if(LYREN_DBUS_RUN_SESSION)
        add_executable(lyren_dbus_tests tests/test_dbus.cpp)
        target_link_libraries(lyren_dbus_tests PRIVATE lyren_model lyren_test_main)
        add_test(NAME dbus COMMAND ${LYREN_DBUS_RUN_SESSION} -- $<TARGET_FILE:lyren_dbus_tests>)
        set_tests_properties(dbus PROPERTIES TIMEOUT 15)
    endif()

    if(LYREN_TEST_GRAPHICS)
        add_executable(lyren_gfx_tests tests/test_gfx.cpp tests/test_view.cpp tests/test_view_stage.cpp tests/test_view_controls.cpp)
        target_link_libraries(lyren_gfx_tests PRIVATE lyren_lib lyren_test_main)
        find_program(LYREN_KWIN_WAYLAND kwin_wayland REQUIRED)
        add_test(NAME graphics COMMAND sh ${CMAKE_SOURCE_DIR}/tests/test_gfx.sh $<TARGET_FILE:lyren_gfx_tests> ${LYREN_KWIN_WAYLAND})
        set_tests_properties(graphics PROPERTIES TIMEOUT 120)
    endif()
endif()
