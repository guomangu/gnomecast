#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Keep the simulated helper, GUI input and recording inside the test container.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
app=$(realpath "${1:?provide built GTK executable}")
test -x "$app"
out=$(mktemp -d)
trap 'rm -rf -- "$out"' EXIT
podman run --rm -i --network none --security-opt label=disable \
  -v "$app:/tmp/gnome-network-displays:ro" \
  -v "$root/tests/fake-file-player.py:/usr/local/libexec/gnd-go2tv:ro" \
  -v "$out:/out:rw" localhost/gnomecast-media:45 bash -es <<'CONTAINER'
export XDG_RUNTIME_DIR=/tmp/gnd-run DISPLAY=:77 GDK_BACKEND=x11 GSK_RENDERER=cairo GTK_A11Y=none G_DEBUG=fatal-criticals
mkdir -m 700 "$XDG_RUNTIME_DIR"
Xvfb :77 -screen 0 1024x768x24 -nolisten tcp &
timeout 8 bash -c 'until xdotool getdisplaygeometry >/dev/null 2>&1; do sleep .1; done'
: > /out/actions
: > /tmp/fixture.mp4
dbus-run-session -- bash -es <<'ACTIONS'
set -eu
/tmp/gnome-network-displays &
app=$!
trap 'kill "$app" 2>/dev/null || true' EXIT
window=$(timeout 12 xdotool search --sync --onlyvisible --pid "$app" --name "Network Displays" |head -1)
xdotool windowsize "$window" 480 680 windowfocus "$window"
capture() { sleep 0.9; kill -0 "$app"; }
click() { xdotool mousemove --window "$window" "$1" "$2" click 1; }
capture start
click 340 132
sleep 1
xdotool key ctrl+l
sleep 0.3
xdotool type --delay 25 /tmp/fixture.mp4
sleep 0.4
xdotool key Return
sleep 0.6
capture file
kill -0 "$app"
click 140 465
capture pair
xdotool type --delay 50 1234
capture typed
click 310 423
capture playing
click 84 155
capture stopped
click 135 465
capture restarted
click 130 291
capture forgotten
printf '%s\n' hello discover hello start pair_reply stop start forget | diff - /out/actions
xdotool mousemove --window "$window" 451 26 click 1
timeout 8 tail --pid="$app" -f /dev/null
wait "$app"
ACTIONS
CONTAINER
