FROM localhost/gnomecast:45
RUN dnf -y --setopt=install_weak_deps=False --setopt=max_parallel_downloads=10 install pipewire-devel libXcursor-devel libXrandr-devel libXinerama-devel libXi-devel libXxf86vm-devel libXext-devel libGL-devel wayland-devel libxkbcommon-devel gcc-c++ && dnf repoquery --latest-limit=1 gnome-network-displays && dnf clean all
