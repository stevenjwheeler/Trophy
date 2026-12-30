FROM archlinux:base-devel@sha256:b24d40a3edadc14246e3a45f250e92e4f3b64a2ba56d0ba9af91e22e3f5f9dd8 AS build
ENV LANG=C.UTF-8
ARG DEPENDENCY_REFRESH=manual
RUN pacman -Syu --noconfirm && pacman -S --noconfirm \
    cmake ninja libgcc libstdc++ \
    qt6-base qt6-declarative qt6-multimedia qt6-svg qt6-wayland \
    ffmpeg libpipewire pipewire pipewire-audio libva libdrm libglvnd mesa \
    libyaml sqlite zlib hicolor-icon-theme xdg-desktop-portal && \
    useradd -m -u 1000 builder && \
    pacman -Scc --noconfirm

FROM build AS checks
RUN pacman -S --noconfirm gtest git dbus python wireplumber appstream desktop-file-utils ttf-dejavu && \
    pacman -Scc --noconfirm

FROM checks AS aur-release
RUN pacman -S --noconfirm github-cli && pacman -Scc --noconfirm
