#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Test build only: meson setup build-timeout -Dc_args=-DND_TEST_CONNECT_MS=1200
set -euo pipefail
app=$(realpath "${1:?path to GTK executable compiled for the timeout test}")
test -x "$app"
podman run --rm -i --network none --security-opt label=disable \
  -v "$app:/tmp/app:ro" "${GNOMECAST_TEST_IMAGE:-localhost/gnomecast-media:45}" bash -es <<'CONTAINER'
export XDG_RUNTIME_DIR=/tmp/runtime DISPLAY=:77 GDK_BACKEND=x11 GSK_RENDERER=cairo
export GTK_A11Y=none NETWORK_DISPLAYS_WFD_PATTERN=1 G_DEBUG=fatal-criticals
mkdir -m 700 "$XDG_RUNTIME_DIR"
Xvfb :77 -screen 0 1024x768x24 -nolisten tcp &
timeout 8 bash -c 'until xdotool getdisplaygeometry >/dev/null 2>&1; do sleep .1; done'
dbus-run-session -- bash -es <<'ACTIONS'
set -eu
/tmp/app &
app=$!
trap 'kill "$app" 2>/dev/null || true' EXIT
window=$(timeout 12 xdotool search --sync --onlyvisible --pid "$app" --name "." |head -1)
xdotool windowsize "$window" 360 480 windowfocus "$window"
sleep 1
for attempt in 1 2; do
  xdotool mousemove 2 2 sleep .1 mousemove --window "$window" 160 146 sleep .2 click 1
  # Observe the passive listener without creating a streaming client.
  timeout 6 bash -c 'until grep -q "0100007F:1C44 .* 0A " /proc/net/tcp; do sleep .05; done'
  timeout 5 bash -c 'while grep -q "0100007F:1C44 .* 0A " /proc/net/tcp; do sleep .05; done'
  for i in {1..25}; do
    if grep -q "0100007F:1C44 .* 0A " /proc/net/tcp; then exit 1; fi
    sleep .08
  done
  kill -0 "$app"
  xdotool key Escape sleep .6
  echo "PASS timeout $attempt, no automatic restart"
done
ACTIONS
CONTAINER
