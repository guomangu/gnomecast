#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# No P2P device or real bus. Both switches are compile-time only.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
mounts=()
if [[ -n ${1:-} ]]; then
  test -x "$1"
  mounts=(-v "$(realpath "$1"):/test-app:ro")
fi
podman run --rm -i --memory=1500m --memory-swap=1800m --network none --security-opt label=disable \
  "${mounts[@]}" -v "$root:/src:ro" -w /src \
  "${GNOMECAST_TEST_IMAGE:-localhost/gnomecast-media:45}" bash -es <<'INNER'
app=/test-app
if [[ ! -x $app ]]; then
  meson setup /tmp/b -Dbuild_daemon=false -Dsystemd_resolved=false \
    -Dc_args="-DND_TEST_CONNECT_MS=1200 -DND_TEST_P2P_TIMEOUT"
  meson compile -C /tmp/b -j2 gnome-network-displays
  app=/tmp/b/src/gnome-network-displays
fi
gcc -Wall -Werror -shared -fPIC tests/fake-p2p-ui.c -o /tmp/p2p.so $(pkg-config --cflags --libs gtk4 libadwaita-1)
export XDG_RUNTIME_DIR=/tmp/p2p-run DISPLAY=:77 GDK_BACKEND=x11 GSK_RENDERER=cairo
export GTK_A11Y=none NETWORK_DISPLAYS_WFD_PATTERN=1 G_DEBUG=fatal-criticals LC_ALL=C.UTF-8
mkdir -m 700 "$XDG_RUNTIME_DIR"
Xvfb :77 -screen 0 1024x768x24 -nolisten tcp &
timeout 8 bash -c 'until xdotool getdisplaygeometry >/dev/null 2>&1; do sleep .1; done'
for mode in timeout disconnect error cancel supplicant-timeout ip rtsp ipv4 ipv4-auto group group-stream; do
  echo "GTK P2P $mode"
  timeout -k 2 15 dbus-run-session -- env GND_TEST_P2P="$mode" LD_PRELOAD=/tmp/p2p.so "$app"
done
INNER
