# Build-time-only dependencies (headers, protocol XML) are fetched and pinned
# here. All third-party and Linux desktop libraries come from the host
# (pkg-config / CMake config), so no Conan packages are built.
include(FetchContent)

FetchContent_Declare(
  vulkan_headers
  URL https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-1.4.363.0.tar.gz
  URL_HASH
    SHA256=4a078be12bef21cfebc09d878b77a63cff9d68f899254a0b00d0e37ef73e7f7e
  SOURCE_SUBDIR none)
FetchContent_Declare(
  wayland_protocols
  URL https://gitlab.freedesktop.org/wayland/wayland-protocols/-/releases/1.49/downloads/wayland-protocols-1.49.tar.xz
  URL_HASH
    SHA256=ec4c8f74942d6dff7ace8b4ce4764f0ef9ff618a935d974ea77edee2ad240b14
  SOURCE_SUBDIR none)
FetchContent_Declare(
  glaze
  URL https://github.com/stephenberry/glaze/archive/refs/tags/v9.0.0.tar.gz
  URL_HASH
    SHA256=dd7b033c5bf6e4308615bb7834c541291d5b20f64121d9a68222a39414635517
  SOURCE_SUBDIR none)
FetchContent_Declare(
  nanosvg
  URL https://github.com/memononen/nanosvg/archive/239e102ec2c691f2902e20ace2ed36ee4a35cfe6.tar.gz
  URL_HASH
    SHA256=2bc68bdb518d7800252042e5cad50a0ab321596f0cbf49ef2a752926329063d2
  SOURCE_SUBDIR none)
FetchContent_Declare(
  doctest
  URL https://github.com/doctest/doctest/archive/refs/tags/v2.5.3.tar.gz
  URL_HASH
    SHA256=174ebc4e769928959614789c5b4e9c3d0a0f81a62bb608756b127bfebfb21331
  SOURCE_SUBDIR none)
FetchContent_Declare(
  nexus
  URL https://github.com/huxint/nexus/archive/97ce2588df71cb4f7274d820c7db6da213e0fa1b.tar.gz
  URL_HASH
    SHA256=0919892f04425507f0d53caa929a9421584c2eedbc8b4e1d9b8170305c034b6a
  SOURCE_SUBDIR none)
FetchContent_MakeAvailable(vulkan_headers wayland_protocols glaze nanosvg nexus)

add_library(vulkan_headers INTERFACE)
target_include_directories(vulkan_headers SYSTEM
                           INTERFACE ${vulkan_headers_SOURCE_DIR}/include)
add_library(glaze INTERFACE)
target_include_directories(glaze SYSTEM INTERFACE ${glaze_SOURCE_DIR}/include)
add_library(nanosvg INTERFACE)
target_include_directories(nanosvg SYSTEM INTERFACE ${nanosvg_SOURCE_DIR}/src)
if(BUILD_TESTING)
  FetchContent_MakeAvailable(doctest)
  add_library(doctest INTERFACE)
  target_include_directories(doctest SYSTEM INTERFACE ${doctest_SOURCE_DIR})
endif()

find_package(Threads REQUIRED)
add_library(nexus INTERFACE)
target_include_directories(nexus SYSTEM INTERFACE ${nexus_SOURCE_DIR}/include)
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
  INTERFACE libjpeg-turbo::jpeg PkgConfig::WEBP PkgConfig::WEBPDEMUX GIF::GIF)

add_library(lyren_deps_qrencode INTERFACE)
target_link_libraries(lyren_deps_qrencode INTERFACE PkgConfig::QRENCODE)

add_library(lyren_deps_model INTERFACE)
target_link_libraries(
  lyren_deps_model INTERFACE lyren_deps_qrencode SQLite::SQLite3 TagLib::tag)
