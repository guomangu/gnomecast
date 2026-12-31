#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
app=$(realpath "${1:?provide built GTK executable}")
test -x "$app"
case ${2:-local} in
  local) helper=/usr/local/libexec/gnd-go2tv; title="Network Displays" ;;
  rpm) helper=/usr/libexec/gnomecast/gnd-go2tv; title="^Gnomecast$" ;;
  *) exit 2 ;;
esac
podman run --rm -i --network none --security-opt label=disable \
  -e TEST_TITLE="$title" -v "$app:/tmp/gnome-network-displays:ro" \
  -v "$root/tests/fake-desktop-player.py:$helper:ro" \
  -v "$root/tests/fake-desktop-portal.c:/tmp/portal.c:ro" \
  "${GNOMECAST_TEST_IMAGE:-localhost/gnomecast-media:45}" bash -es <<'CONTAINER'
export XDG_RUNTIME_DIR=/tmp/gnd-run DISPLAY=:77 GDK_BACKEND=x11 GSK_RENDERER=cairo GTK_A11Y=none G_DEBUG=fatal-criticals
gcc -Wall -Werror -shared -fPIC /tmp/portal.c -o /tmp/portal.so $(pkg-config --cflags --libs libportal gtk4 libadwaita-1)
mkdir -m 700 "$XDG_RUNTIME_DIR"
Xvfb :77 -screen 0 1024x768x24 -nolisten tcp &
timeout 25 bash -c 'until xdotool getdisplaygeometry >/dev/null 2>&1; do sleep .1; done'
for mode in deny accept muted cancel fit fill virtual-airplay virtual-cast virtual-dlna native; do
  echo "GTK portal test $mode"
  unset VIRTUAL PROTOCOL MUTE_AUDIO TEST_ECONOMY TEST_SOFTWARE
  case $mode in muted|fill|virtual-airplay|virtual-cast) export TEST_SOFTWARE=1 ;; esac
  case $mode in
    fit|virtual-airplay|virtual-dlna) export TEST_ENCODER=libopenh264 ;;
    *) export TEST_ENCODER=libx264 ;;
  esac
  case $mode in muted|fit|virtual-cast) export TEST_ECONOMY=1 ;; esac
  case $mode in muted|fill|native) export MUTE_AUDIO=1 ;; esac
  case $mode in virtual-*) export VIRTUAL=1 PROTOCOL="${mode#virtual-}" ;; esac
  rm -f /tmp/seen-* /tmp/playing /tmp/sending-issued
  unset WINDOW_MODE
  case $mode in cancel|fit|fill) export WINDOW_MODE="$mode" ;; esac
  if [ "$mode" = native ]; then
    export NETWORK_DISPLAYS_DUMMY=1 NATIVE_RETRY=1 XDG_SESSION_TYPE=x11
  fi
  : > /tmp/actions; : > /tmp/coords
  if [ "$mode" = deny ]; then export DENY=1; else unset DENY; fi
  dbus-run-session -- bash -es <<'ACTIONS'
set -eu
LD_PRELOAD=/tmp/portal.so /tmp/gnome-network-displays &
app=$!
trap 'cat /tmp/actions; kill "$app" 2>/dev/null || true; wait "$app" 2>/dev/null || true' EXIT
window=$(timeout 25 xdotool search --sync --onlyvisible --all --pid "$app" --name "$TEST_TITLE" |head -1)
xdotool windowsize "$window" 480 680 windowfocus "$window"
sleep 1
timeout 15 bash -c 'until [ -s /tmp/coords ]; do sleep .1; done'
read -r x y < /tmp/coords
echo "$x $y"; xdotool mousemove 2 2 sleep .1 mousemove --window "$window" "$x" "$y" sleep .2 click 1
if [ -n "${NATIVE_RETRY:-}" ]; then
  for attempt in 1 2 3 4 5; do
    timeout 8 bash -c 'until [ "$(grep -c ^alert$ /tmp/actions)" = "$1" ]; do sleep .1; done' bash "$attempt"
    if [ "$attempt" = 4 ]; then
      timeout 8 bash -c 'until grep -qx fd-closed /tmp/actions; do sleep .1; done'
    fi
    xdotool key Escape sleep .6
    if [ "$attempt" != 5 ]; then
      read -r x y < /tmp/coords
      xdotool mousemove --window "$window" "$x" "$y" sleep .2 click 1
    fi
  done
  # The peer close and the alert are independent effects of revocation.
  # Both must occur exactly once before the fifth attempt.
  python3 - <<'CHECK'
from pathlib import Path
actions = Path("/tmp/actions").read_text().splitlines()
prefix = "discover create deny alert create accept alert create accept invalid-fd alert create accept revoked".split()
assert actions[:len(prefix)] == prefix, actions
assert sorted(actions[len(prefix):len(prefix)+2]) == ["alert", "fd-closed"], actions
assert actions[len(prefix)+2:] == ["create", "unavailable", "alert"], actions
CHECK
elif [ "${WINDOW_MODE:-}" = cancel ]; then
  timeout 6 bash -c 'until grep -qx cancel /tmp/actions; do sleep .1; done'
  sleep .8
  printf '%s\n' discover create accept cancel | diff - /tmp/actions
elif [ -n "${DENY:-}" ]; then
  sleep 2
  printf '%s\n' discover create deny | diff - /tmp/actions
else
  timeout 15 bash -c 'until grep -qx eof /tmp/actions; do sleep .1; done'
  for phase in listening playing requested sending; do test -f "/tmp/seen-$phase"; done
  printf '%s\n' discover create accept ${WINDOW_MODE:-} open fd3 listening playing requested sending portal-closed eof | diff - /tmp/actions
fi
kill -0 "$app"
ACTIONS
done
CONTAINER
