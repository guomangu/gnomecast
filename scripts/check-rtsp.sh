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
mounts=()
if [[ -n ${2:-} ]]; then
  app=$(realpath "$2")
  test -x "$app"
  mounts=(-v "$app:/test-app:ro")
  echo "Using supplied binary $app (revision not checked)"
fi
podman run --rm -i --network none --security-opt label=disable \
  -e GND_WFD_PROFILE="${GND_WFD_PROFILE:-}" -e GND_RTSP_RESUME="${GND_RTSP_RESUME:-0}" "${mounts[@]}" -v "$tmp/src:/src:ro" -v "$tmp/out:/out" -w /src \
  "${GNOMECAST_TEST_IMAGE:-localhost/gnomecast-media:45}" bash -es <<'INNER'
set -o pipefail
if [[ -x /test-app ]]; then
  export APP=/test-app
else
  meson setup /tmp/ui -Dbuild_daemon=false
  meson compile -C /tmp/ui -j2
  export APP=/tmp/ui/src/gnome-network-displays
fi
export XDG_RUNTIME_DIR=/tmp/gnd-run DISPLAY=:77 GDK_BACKEND=x11 GSK_RENDERER=cairo
export GTK_A11Y=none NETWORK_DISPLAYS_WFD_PATTERN=1 G_DEBUG=fatal-criticals
mkdir -m 700 "$XDG_RUNTIME_DIR"
Xvfb :77 -screen 0 1024x768x24 -nolisten tcp &
timeout 8 bash -c 'until xdotool getdisplaygeometry >/dev/null 2>&1; do sleep .1; done'
dbus-run-session -- bash -ec '
  "$APP" &
  app=$!
  trap "kill $app 2>/dev/null || true" EXIT
  window=$(timeout 12 xdotool search --sync --onlyvisible --all --pid "$app" --name "." |head -1)
  test -n "$window"
  xdotool windowsize "$window" 360 480
  sleep 1
  xdotool mousemove --window "$window" 160 146 click 1
  for i in {1..100}; do
    if ss -H -ltn "sport = :7236" | grep -q .; then break; fi
    sleep .1
  done
  ss -H -ltn "sport = :7236" | grep -q . || { echo "No RTSP listener" >&2; exit 1; }
  if [[ -n "$GND_WFD_PROFILE" ]]; then
    timeout -k 2 25 python3 tests/wfd-receiver.py
  else
    timeout -k 2 25 python3 tests/rtsp-start.py
  fi
  kill -0 "$app"
  sleep 1
  width=$(xdotool getwindowgeometry --shell "$window" | sed -n "s/^WIDTH=//p")
  xdotool mousemove --window "$window" "$((width-28))" 27 click 1
  timeout 8 tail --pid="$app" -f /dev/null
  wait "$app"
'
INNER
if [[ ${GND_WFD_PROFILE:-} == reject ]]; then exit 0; fi
# The timer can cut the final UDP packet mid-frame. Require at least six
# seconds of both streams, and strictly decode the first five seconds.
ffprobe -v error -count_packets -show_entries stream=codec_type,codec_name,profile,width,height,duration,nb_read_packets -of json "$tmp/out/pattern.ts" |
python3 -c '
import json,sys,os
streams={s["codec_type"]:s for s in json.load(sys.stdin)["streams"]}
if wanted := os.getenv("GND_WFD_PROFILE"):
    video=streams["video"]
    assert (video["width"],video["height"]) == (1280,720), video
    assert video["profile"].lower().endswith(wanted), video
for kind, codec in [("audio","aac"),("video","h264")]:
    stream=streams[kind]
    print(stream)
    if stream["codec_name"] != codec or not float(stream["duration"]) >= 6 or int(stream["nb_read_packets"]) < 90:
        raise SystemExit("short or incorrect RTSP stream")
'
ffmpeg -v error -xerror -t 5 -i "$tmp/out/pattern.ts" -map 0:v:0 -map 0:a:0 -f null -
