#!/bin/bash
set -euo pipefail
v=${1:?Fedora release}
case "$v" in 44|45) ;; *) exit 2 ;; esac
dir=$(realpath "${2:?directory containing just one preview RPM}")
packages=("$dir"/*.rpm)
test "${#packages[@]}" -eq 1
test -f "${packages[0]}"
podman run --pull=never --rm -i --network none --security-opt label=disable -v "$dir:/pkg:ro" "localhost/gnomecast-runtime:$v" bash -es <<'TEST'
set -eu
before=$(rpm -q gnome-network-displays)
sha256sum /usr/bin/gnome-network-displays >/tmp/original
# This local preview has no OpenPGP signature. DNF keeps its default policy.
rpm -K --nosignature /pkg/*.rpm
dnf -y --disablerepo='*' install /pkg/*.rpm
rpm -V gnomecast
test "$before" = "$(rpm -q gnome-network-displays)"
test -x /usr/bin/gnomecast
test -x /usr/libexec/gnomecast/gnd-go2tv
test -f /usr/share/locale/fr/LC_MESSAGES/gnomecast.mo
test -f /usr/share/applications/org.gnomecast.Preview.desktop
printf '%s\n' '{"v":1,"op":"hello","id":"rpm"}' | /usr/libexec/gnomecast/gnd-go2tv --ipc | grep '"ok":true'
export XDG_RUNTIME_DIR=/tmp/runtime DISPLAY=:44 GDK_BACKEND=x11 GSK_RENDERER=cairo GTK_A11Y=none NETWORK_DISPLAYS_WFD_PATTERN=1 G_DEBUG=fatal-criticals
mkdir -m700 "$XDG_RUNTIME_DIR"
Xvfb :44 -screen 0 1024x768x24 -nolisten tcp &
timeout 10 bash -c 'until xdotool getdisplaygeometry >/dev/null 2>&1; do sleep .1; done'
dbus-run-session -- bash -ec '
  gnomecast &
  pid=$!
  window=$(timeout 15 xdotool search --sync --onlyvisible --all --pid "$pid" --name "^Gnomecast$" | head -1)
  test -n "$window"
  xdotool getwindowname "$window"
  width=$(xdotool getwindowgeometry --shell "$window" | sed -n "s/^WIDTH=//p")
  sleep 1
  xdotool mousemove --window "$window" "$((width-28))" 27 click 1
  timeout 8 tail --pid="$pid" -f /dev/null
  wait "$pid"
'
dnf -y --disablerepo='*' --setopt=clean_requirements_on_remove=False remove gnomecast
test ! -e /usr/bin/gnomecast
test ! -e /usr/libexec/gnomecast/gnd-go2tv
test "$before" = "$(rpm -q gnome-network-displays)"
sha256sum -c /tmp/original
echo "PASS: $before"
TEST
