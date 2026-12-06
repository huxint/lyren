FROM archlinux:latest

RUN pacman -Syu --noconfirm --needed \
      base-devel \
      ccache \
      clang \
      cmake \
      dbus \
      fontconfig \
      git \
      github-cli \
      libpipewire \
      libxkbcommon \
      ninja \
      noto-fonts \
      noto-fonts-cjk \
      openssh \
      python \
      python-pip \
      shaderc \
      systemd-libs \
      vulkan-icd-loader \
      wayland && \
    python -m venv /opt/conan && \
    /opt/conan/bin/pip install --no-cache-dir conan && \
    ln -s /opt/conan/bin/conan /usr/local/bin/conan && \
    pacman -Scc --noconfirm && \
    fc-cache -f && \
    useradd -m builder && \
    git config --system --add safe.directory '*'
