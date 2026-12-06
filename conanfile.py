from conan import ConanFile
from conan.tools.cmake import CMakeDeps, CMakeToolchain


class LyrenConan(ConanFile):
    settings = "os", "compiler", "build_type", "arch"

    default_options = {
        "*:shared": False,
        "harfbuzz/*:with_glib": False,
        "harfbuzz/*:with_subset": False,
        "freetype/*:with_bzip2": False,
        "freetype/*:with_brotli": False,
        "mpg123/*:module": "dummy",
        "flac/*:with_cxxlibs": False,
        "giflib/*:utils": False,
        "sqlite3/*:build_executable": False,
        "taglib/*:bindings": False,
        "openssl/*:no_apps": True,
    }

    def requirements(self):
        self.requires("libcurl/8.23.0")
        self.requires("openssl/3.6.5")
        self.requires("zlib/1.4")
        self.requires("mpg123/1.33.0")
        self.requires("flac/1.5.0")
        self.requires("libfdk_aac/2.0.3")
        self.requires("ogg/1.3.5")
        self.requires("opus/1.6.1")
        self.requires("vorbis/1.3.7")
        self.requires("freetype/2.15.0")
        self.requires("harfbuzz/15.2.0")
        self.requires("libpng/1.6.59")
        self.requires("libjpeg-turbo/3.2.1")
        self.requires("libwebp/1.6.0")
        self.requires("giflib/6.1.3")
        self.requires("libqrencode/4.1.1")
        self.requires("sqlite3/3.54.1")
        self.requires("taglib/2.0")

    def configure(self):
        self.options["libcurl/*"].with_ssl = "schannel" if self.settings.os == "Windows" else "openssl"

    def layout(self):
        self.folders.generators = ".cache/conan"

    def generate(self):
        configs = ("Release", "RelWithDebInfo", "Debug") if self.settings.os != "Windows" else (str(self.settings.build_type),)
        for cfg in configs:
            deps = CMakeDeps(self)
            deps.configuration = cfg
            deps.generate()
        tc = CMakeToolchain(self, generator="Ninja")
        tc.blocks.remove("cppstd")
        tc.user_presets_path = False
        tc.generate()
