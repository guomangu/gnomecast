#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
app=$(realpath "${1:?provide built GTK executable}")
test -x "$app"
podman run --rm -i --network none --security-opt label=disable \
  -v "$app:/tmp/gnome-network-displays:ro" \
  -v "$root/tests/fake-probes.py:/usr/local/libexec/gnd-go2tv:ro" \
  -v "$root/tests/probe-inspector.c:/tmp/inspect.c:ro" \
  "${GNOMECAST_TEST_IMAGE:-localhost/gnomecast-media:45}" bash -es <<'CONTAINER'
export XDG_RUNTIME_DIR=/tmp/gnd-run DISPLAY=:77 GDK_BACKEND=x11 GSK_RENDERER=cairo
export GTK_A11Y=none G_DEBUG=fatal-criticals LC_ALL=C.UTF-8
gcc -Wall -Werror -shared -fPIC /tmp/inspect.c -o /tmp/inspect.so $(pkg-config --cflags --libs libadwaita-1)
mkdir -m 700 "$XDG_RUNTIME_DIR"
Xvfb :77 -screen 0 1024x768x24 -nolisten tcp &
timeout 8 bash -c 'until xdotool getdisplaygeometry >/dev/null 2>&1; do sleep .1; done'
dbus-run-session -- bash -es <<'ACTIONS'
set -euo pipefail
LD_PRELOAD=/tmp/inspect.so /tmp/gnome-network-displays &
app=$!
trap 'kill "$app" 2>/dev/null || true' EXIT
window=$(timeout 12 xdotool search --sync --onlyvisible --pid "$app" --name "Network Displays" |head -1)
xdotool windowsize --sync "$window" 480 680 windowfocus "$window"
xdotool getwindowgeometry "$window" | grep '480x680'
touch /tmp/sized
wait_stage() {
  echo "Waiting for $1"
  timeout 9 bash -c 'until test -s "$1"; do sleep .05; done' _ "/tmp/$1"
}
wait_stage coords
read -r x y < /tmp/coords
xdotool mousemove 2 2 sleep .1 mousemove --window "$window" "$x" "$y" sleep .2 click 1
wait_stage details
cat /tmp/details; echo
xdotool sleep .3 key Escape
wait_stage partial
cat /tmp/partial; echo
wait_stage recovered
cat /tmp/recovered; echo
kill -0 "$app"
ACTIONS
CONTAINER
