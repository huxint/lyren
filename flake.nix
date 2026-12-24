{
  description = "Lyren Wayland music player";

  nixConfig = {
    extra-substituters = [ "https://lyren.cachix.org" ];
    extra-trusted-public-keys = [ "lyren.cachix.org-1:FSb2VMfURkoI4usOlwD/nMNjQgfcZfrWMt3a+YwdqOs=" ];
  };

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAllSystems = nixpkgs.lib.genAttrs systems;
      versionLine = nixpkgs.lib.findFirst
        (line: nixpkgs.lib.hasPrefix "project(lyren VERSION " line)
        ""
        (nixpkgs.lib.splitString "\n" (builtins.readFile ./CMakeLists.txt));
      version = builtins.elemAt
        (builtins.match "project\\(lyren VERSION ([0-9.]+) LANGUAGES C CXX\\).*" versionLine)
        0;
    in
    {
      packages = forAllSystems (system:
        let
          pkgs = import nixpkgs { inherit system; };
          glaze = pkgs.fetchFromGitHub {
            owner = "stephenberry";
            repo = "glaze";
            rev = "v9.0.0";
            hash = "sha256-dzvKhaSfaDuJ+yHep+OgC6kTRMW59kOtSDw2KD1drVI=";
          };
          nanosvg = pkgs.fetchFromGitHub {
            owner = "memononen";
            repo = "nanosvg";
            rev = "239e102ec2c691f2902e20ace2ed36ee4a35cfe6";
            hash = "sha256-Vc0cehgA39WSXFEekVva+0gEARz7QTFc1nK85IQf1KI=";
          };
          nexus = pkgs.fetchFromGitHub {
            owner = "huxint";
            repo = "nexus";
            rev = "97ce2588df71cb4f7274d820c7db6da213e0fa1b";
            hash = "sha256-0Z0FVxhPtIrngezRwjsE4Fpq26WaASxXgE2m7N9fpFE=";
          };
        in
        {
          default = pkgs.gcc16Stdenv.mkDerivation {
            pname = "lyren";
            inherit version;
            src = pkgs.lib.cleanSourceWith {
              src = self;
              filter = path: type:
                let name = builtins.baseNameOf path;
                in !(type == "directory" && (name == ".cache" || name == ".scratch" || pkgs.lib.hasPrefix "build" name));
            };

            nativeBuildInputs = with pkgs; [
              cmake
              ninja
              pkg-config
              shaderc
              wayland-protocols
              wayland-scanner
              doctest
              dbus
            ];

            buildInputs = with pkgs; [
              curl
              flac
              fontconfig
              freetype
              giflib
              harfbuzz
              fdk_aac
              ffmpeg
              libffi
              libjpeg
              libogg
              libpng
              libvorbis
              libwebp
              libxkbcommon
              mpg123
              openssl
              opus
              pipewire
              qrencode
              sqlite
              systemd
              taglib
              vulkan-headers
              vulkan-loader
              wayland
              zlib
            ];

            cmakeBuildType = "Release";
            cmakeFlags = [
              "-DFETCHCONTENT_FULLY_DISCONNECTED=ON"
              "-DFETCHCONTENT_SOURCE_DIR_GLAZE=${glaze}"
              "-DFETCHCONTENT_SOURCE_DIR_NANOSVG=${nanosvg}"
              "-DFETCHCONTENT_SOURCE_DIR_NEXUS=${nexus}"
              "-DLYREN_LTO=OFF"
              "-DLYREN_NATIVE=OFF"
            ];

            doCheck = true;
            postPatch = ''
              substituteInPlace CMakeLists.txt \
                --replace-fail 'COMMAND ''${LYREN_DBUS_RUN_SESSION} --' \
                  'COMMAND ''${LYREN_DBUS_RUN_SESSION} --config-file=${pkgs.dbus}/share/dbus-1/session.conf --'
            '';
          };
        });

      apps = forAllSystems (system: {
        default = {
          type = "app";
          meta.description = "Run the Lyren music player";
          program = "${self.packages.${system}.default}/bin/lyren";
        };
      });
    };
}
