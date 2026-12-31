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
  -v "$root/tests/fake-file-ui.c:/tmp/file-ui.c:ro" \
  -v "$out:/out:rw" "${GNOMECAST_TEST_IMAGE:-localhost/gnomecast-media:45}" bash -es <<'CONTAINER'
export XDG_RUNTIME_DIR=/tmp/gnd-run DISPLAY=:77 GDK_BACKEND=x11 GSK_RENDERER=cairo GTK_A11Y=none G_DEBUG=fatal-criticals
gcc -Wall -Werror -shared -fPIC /tmp/file-ui.c -o /tmp/file-ui.so $(pkg-config --cflags --libs gtk4)
mkdir -m 700 "$XDG_RUNTIME_DIR"
Xvfb :77 -screen 0 1024x768x24 -nolisten tcp &
timeout 8 bash -c 'until xdotool getdisplaygeometry >/dev/null 2>&1; do sleep .1; done'
: > /out/actions
mkdir /tmp/queue
touch /tmp/queue/a.mp4
ffmpeg -nostdin -loglevel error -f lavfi -i sine=frequency=440 -f lavfi -i sine=frequency=660 \
  -t 0.8 -map 0:a -map 1:a -metadata:s:a:0 language=fra -metadata:s:a:1 language=ara \
  -c:a aac /tmp/queue/b.mp4
export HOME=/tmp/queue XDG_CONFIG_HOME=/tmp/conf XDG_CACHE_HOME=/tmp/cache XDG_DATA_HOME=/tmp/data
mkdir -p /tmp/conf/gtk-4.0
printf "[Settings]\ngtk-enable-animations=false\n" >/tmp/conf/gtk-4.0/settings.ini
dbus-run-session -- bash -es <<'ACTIONS'
set -eu
LD_PRELOAD=/tmp/file-ui.so /tmp/gnome-network-displays &
app=$!
trap 'kill "$app" 2>/dev/null || true' EXIT
window=$(timeout 12 xdotool search --sync --onlyvisible --all --pid "$app" --name "Network Displays" |head -1)
xdotool windowsize "$window" 480 680 windowfocus "$window"
capture() { sleep 0.9; kill -0 "$app"; }
click() { xdotool mousemove --window "$window" "$1" "$2" click 1; }
# Playback and pair requests are asynchronous. Synchronise with the private
# helper before sending the next input, even when a build saturates the CPU.
await_command() {
  local expected=$1 count=$2
  for attempt in {1..100}; do
    kill -0 "$app"
    if [[ $(grep -cx "$expected" /out/actions || :) == "$count" ]]; then
      return
    fi
    sleep 0.1
  done
  echo "Missing command $expected ($count)" >&2
  cat /out/actions >&2
  exit 1
}
await_command discover 1
capture start
click 340 132
capture queue
click 245 224
chooser=$(timeout 12 xdotool search --sync --onlyvisible --all --pid "$app" --name "^Select a Folder$" | head -1)
timeout 5 xdotool windowfocus --sync "$chooser"
sleep 0.6
xdotool key alt+Home
sleep 1
xdotool key Return
timeout 10 bash -c 'while xdotool search --onlyvisible --all --pid "$1" --name "^Select a Folder$" >/dev/null; do sleep .1; done' bash "$app"
sleep 1
capture selected
xdotool windowfocus "$window"
click 130 322
sleep 2
click 230 495
sleep 0.4
xdotool key End Return
capture track
click 422 132
capture file
kill -0 "$app"
click 140 465
await_command start 1
capture pair
xdotool type --delay 50 1234
capture typed
click 310 423
await_command pair_reply 1
# The GTK probe checks the pending label, refusals, pause, seeking, resume and
# priority stop. The second queue run remains entirely automatic.
await_command stop 1
capture stopped
printf '%s\n' hello discover hello start pair_reply pause pause seek seek resume volume volume mute seek stop | diff - /out/actions
click 135 465
await_command start 3
capture restarted
sleep 0.6
click 130 291
await_command forget 1
capture forgotten
printf '%s\n' hello discover hello start pair_reply pause pause seek seek resume volume volume mute seek stop start start forget | diff - /out/actions
xdotool mousemove --window "$window" 451 26 click 1
timeout 8 tail --pid="$app" -f /dev/null
wait "$app"
ACTIONS
CONTAINER
