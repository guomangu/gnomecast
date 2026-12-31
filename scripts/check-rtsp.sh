#!/usr/bin/env bash
# Synthetic source, GTK and a normal RTSP receiver on private loopback.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
sha=$(git rev-parse --verify --end-of-options "${1:-HEAD}^{commit}")
echo "Testing $sha"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir "$tmp/src" "$tmp/out"
git archive "$sha" | tar -x -C "$tmp/src"
podman run --rm -i --network none --security-opt label=disable \
  -v "$tmp/src:/src:ro" -v "$tmp/out:/out" -w /src \
  localhost/gnomecast-media:45 bash -es <<'INNER'
meson setup /tmp/ui -Dbuild_daemon=false
meson compile -C /tmp/ui -j2
export XDG_RUNTIME_DIR=/tmp/gnd-run DISPLAY=:77 GDK_BACKEND=x11 GSK_RENDERER=cairo
export GTK_A11Y=none NETWORK_DISPLAYS_WFD_PATTERN=1 G_DEBUG=fatal-criticals
mkdir -m 700 "$XDG_RUNTIME_DIR"
Xvfb :77 -screen 0 1024x768x24 -nolisten tcp &
timeout 8 bash -c 'until xdotool getdisplaygeometry >/dev/null 2>&1; do sleep .1; done'
dbus-run-session -- bash -ec '
  /tmp/ui/src/gnome-network-displays &
  app=$!
  trap "kill $app 2>/dev/null || true" EXIT
  window=$(timeout 12 xdotool search --sync --onlyvisible --pid "$app" --name "." |head -1)
  test -n "$window"
  xdotool windowsize "$window" 360 480
  sleep 1
  xdotool mousemove --window "$window" 160 146 click 1
  sleep 2
  # Stop on complete access units even when the UDP capture ends mid-PES.
  timeout -s INT 9 gst-launch-1.0 -e -q rtspsrc location=rtsp://127.0.0.1:7236/wfd1.0 \
    protocols=udp latency=150 ! rtpmp2tdepay ! tsdemux name=demux \
    demux. ! queue ! h264parse ! mux. demux. ! queue ! aacparse ! mux. \
    mpegtsmux name=mux ! filesink location=/out/pattern.ts || test $? = 124
  kill -0 "$app"
  sleep 1
  width=$(xdotool getwindowgeometry --shell "$window" | sed -n "s/^WIDTH=//p")
  xdotool mousemove --window "$window" "$((width-28))" 27 click 1
  timeout 8 tail --pid="$app" -f /dev/null
  wait "$app"
'
INNER
ffprobe -v error -count_packets -show_entries stream=codec_name,width,height,duration,nb_read_packets -of csv=p=0 "$tmp/out/pattern.ts"
ffmpeg -v error -xerror -i "$tmp/out/pattern.ts" -map 0:v:0 -map 0:a:0 -f null -
