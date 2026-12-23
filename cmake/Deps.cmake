# Pinned header-only dependencies are fetched here. Runtime libraries, Wayland
# protocols, and standard system headers come from host packages.
include(FetchContent)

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
  nexus
  URL https://github.com/huxint/nexus/archive/97ce2588df71cb4f7274d820c7db6da213e0fa1b.tar.gz
  URL_HASH
    SHA256=0919892f04425507f0d53caa929a9421584c2eedbc8b4e1d9b8170305c034b6a
  SOURCE_SUBDIR none)
FetchContent_MakeAvailable(glaze nanosvg nexus)

add_library(glaze INTERFACE)
target_include_directories(glaze SYSTEM INTERFACE ${glaze_SOURCE_DIR}/include)
add_library(nanosvg INTERFACE)
target_include_directories(nanosvg SYSTEM INTERFACE ${nanosvg_SOURCE_DIR}/src)

find_package(Threads REQUIRED)
add_library(nexus INTERFACE)
target_include_directories(nexus SYSTEM INTERFACE ${nexus_SOURCE_DIR}/include)
target_link_libraries(nexus INTERFACE Threads::Threads)

find_package(VulkanHeaders REQUIRED)
if(BUILD_TESTING)
  find_package(doctest REQUIRED)
endif()

# Host system libraries via pkg-config (giflib does not ship a .pc file).
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDBUS REQUIRED IMPORTED_TARGET libsystemd)
pkg_check_modules(
  MEDIA
  REQUIRED
  IMPORTED_TARGET
  libcurl
  libcrypto
  zlib
  libmpg123
  flac
  fdk-aac
  ogg
  opus
  vorbisfile)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil)
pkg_check_modules(PIPEWIRE REQUIRED libpipewire-0.3)
pkg_check_modules(
  UI
  REQUIRED
  IMPORTED_TARGET
  vulkan
  wayland-client
  xkbcommon
  freetype2
  harfbuzz
  fontconfig
  libpng)
pkg_check_modules(
  IMAGE
  REQUIRED
  IMPORTED_TARGET
  libjpeg
  libturbojpeg
  libwebp
  libwebpdemux)
find_package(GIF REQUIRED)
pkg_check_modules(QRENCODE REQUIRED IMPORTED_TARGET libqrencode)
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)
pkg_check_modules(TAGLIB REQUIRED IMPORTED_TARGET taglib)
