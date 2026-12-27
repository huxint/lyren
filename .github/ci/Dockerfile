FROM archlinux:latest

RUN pacman -Syu --noconfirm --needed \
      base-devel \
      ccache \
      cmake \
      curl \
      dbus \
      doctest \
      flac \
      fontconfig \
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
      mold \
      mpg123 \
      ninja \
      openssl \
      opus \
      python \
      qrencode \
      shaderc \
      sqlite \
      systemd-libs \
      taglib \
      ttf-arphic-uming \
      ttf-dejavu \
      vulkan-headers \
      vulkan-icd-loader \
      wayland \
      wayland-protocols \
      wqy-zenhei \
      zlib && \
    pacman -Scc --noconfirm && \
    fc-cache -f && \
    useradd -m builder && \
    git config --system --add safe.directory '*'
