# Third-party headers are vendored under third_party/, so the build never
# fetches sources. Every other library comes from the host system.
set(THIRD_PARTY ${CMAKE_SOURCE_DIR}/third_party)

add_library(vulkan_headers INTERFACE)

add_library(glaze INTERFACE)
target_include_directories(glaze SYSTEM INTERFACE ${THIRD_PARTY}/glaze/include)

add_library(nanosvg INTERFACE)
target_include_directories(nanosvg SYSTEM INTERFACE ${THIRD_PARTY}/nanosvg/src)

if(BUILD_TESTING)
  add_library(doctest INTERFACE)
  target_include_directories(doctest SYSTEM INTERFACE ${THIRD_PARTY})
endif()

find_package(Threads REQUIRED)
add_library(nexus INTERFACE)
target_include_directories(nexus SYSTEM INTERFACE ${THIRD_PARTY}/nexus/include)
target_link_libraries(nexus INTERFACE Threads::Threads)

# Host system libraries, provided by the distribution and located through
# pkg-config or their own CMake config modules.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDBUS REQUIRED IMPORTED_TARGET libsystemd)
pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
pkg_check_modules(
  LINUX_UI
  REQUIRED
  IMPORTED_TARGET
  vulkan
  wayland-client
  xkbcommon
  fontconfig)

pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
pkg_check_modules(MPG123 REQUIRED IMPORTED_TARGET libmpg123)
pkg_check_modules(FLAC REQUIRED IMPORTED_TARGET flac)
pkg_check_modules(FDK_AAC REQUIRED IMPORTED_TARGET fdk-aac)
pkg_check_modules(OGG REQUIRED IMPORTED_TARGET ogg)
pkg_check_modules(OPUS REQUIRED IMPORTED_TARGET opus)
pkg_check_modules(VORBIS REQUIRED IMPORTED_TARGET vorbisfile)
pkg_check_modules(WEBP REQUIRED IMPORTED_TARGET libwebp)
pkg_check_modules(WEBPDEMUX REQUIRED IMPORTED_TARGET libwebpdemux)
pkg_check_modules(QRENCODE REQUIRED IMPORTED_TARGET libqrencode)

find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
find_package(Freetype REQUIRED)
find_package(harfbuzz REQUIRED)
find_package(PNG REQUIRED)
find_package(libjpeg-turbo REQUIRED)
find_package(GIF REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(taglib REQUIRED)

add_library(lyren_deps_media INTERFACE)
target_link_libraries(
  lyren_deps_media
  INTERFACE PkgConfig::CURL
            OpenSSL::Crypto
            ZLIB::ZLIB
            PkgConfig::MPG123
            PkgConfig::FLAC
            PkgConfig::FDK_AAC
            PkgConfig::OGG
            PkgConfig::OPUS
            PkgConfig::VORBIS)

add_library(lyren_deps_text INTERFACE)
target_link_libraries(lyren_deps_text INTERFACE Freetype::Freetype
                                                harfbuzz::harfbuzz PNG::PNG)

add_library(lyren_deps_image INTERFACE)
target_link_libraries(
  lyren_deps_image
  INTERFACE libjpeg-turbo::jpeg libjpeg-turbo::turbojpeg PkgConfig::WEBP PkgConfig::WEBPDEMUX GIF::GIF)

add_library(lyren_deps_qrencode INTERFACE)
target_link_libraries(lyren_deps_qrencode INTERFACE PkgConfig::QRENCODE)

add_library(lyren_deps_model INTERFACE)
target_link_libraries(
  lyren_deps_model INTERFACE lyren_deps_qrencode SQLite::SQLite3 TagLib::tag)
