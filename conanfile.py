from conan import ConanFile
from conan.tools.cmake import CMakeToolchain


class LyrenConan(ConanFile):
    settings = "os", "compiler", "build_type", "arch"

    def layout(self):
        self.folders.generators = ".cache/conan"

    def generate(self):
        tc = CMakeToolchain(self, generator="Ninja")
        tc.blocks.remove("cppstd")
        tc.user_presets_path = False
        tc.generate()
