FROM archlinux:latest

RUN pacman -Syu --noconfirm --needed \
      base-devel \
      cmake \
      curl \
      dbus \
      flac \
      fontconfig \
      freetype2 \
      giflib \
      git \
      github-cli \
      harfbuzz \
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
