FROM archlinux:latest

RUN pacman -Syu --noconfirm --needed \
      base-devel \
      ccache \
      clang \
      cmake \
      curl \
      dbus \
      doctest \
      flac \
      fontconfig \
      ffmpeg \
      freetype2 \
      giflib \
      git \
      github-cli \
      harfbuzz \
      libfdk-aac \
      libjpeg-turbo \
      libogg \
      libpipewire \
      libpng \
      libvorbis \
      libwebp \
      libxkbcommon \
      mpg123 \
      ninja \
      noto-fonts \
      noto-fonts-cjk \
      openssh \
      openssl \
      opus \
      python \
      qrencode \
      shaderc \
      sqlite \
      systemd-libs \
      taglib \
      vulkan-headers \
      vulkan-icd-loader \
      wayland \
      wayland-protocols \
      zlib && \
    pacman -Scc --noconfirm && \
    fc-cache -f && \
    useradd -m builder && \
    git config --system --add safe.directory '*'
