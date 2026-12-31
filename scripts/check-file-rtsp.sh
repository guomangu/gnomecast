#!/usr/bin/env bash
# Synthetic WebM file, GTK and a normal RTSP receiver on private loopback.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
sha=$(git rev-parse --verify --end-of-options "${1:-HEAD}^{commit}")
echo "Testing $sha"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir "$tmp/src" "$tmp/out"
git archive "$sha" | tar -x -C "$tmp/src"
seek=${GND_TEST_FILE_SEEK:-0}
if [[ $seek == 1 || $seek == reverse ]]; then
  ffmpeg -nostdin -v error -f lavfi -i "color=blue:s=640x360:r=30:d=6[b];color=red:s=640x360:r=30:d=7[r];[b][r]concat=n=2:v=1:a=0" \
    -f lavfi -i "sine=440:r=48000:d=6[a];sine=880:r=48000:d=7[b];[a][b]concat=n=2:v=0:a=1" \
    -c:v libvpx -g 30 -deadline realtime -cpu-used 6 -c:a libvorbis "$tmp/out/test.webm"
else
ffmpeg -nostdin -v error -f lavfi -i testsrc2=size=640x360:rate=30 \
  -f lavfi -i sine=frequency=523:sample_rate=48000 -t 9 -af volume=0.2 \
  -c:v libvpx -deadline realtime -cpu-used 6 -b:v 1M -c:a libvorbis "$tmp/out/test.webm"
fi
mounts=()
if [[ -n ${2:-} ]]; then
  app=$(realpath "$2")
  test -x "$app"
  mounts=(-v "$app:/test-app:ro")
  echo "Using supplied binary $app (revision not checked)"
fi
podman run --rm -i -e GND_TEST_FILE_SEEK="$seek" --network none --security-opt label=disable \
  "${mounts[@]}" -v "$tmp/src:/src:ro" -v "$tmp/out:/out" -w /src \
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
export GTK_A11Y=none NETWORK_DISPLAYS_WFD_FILE=/out/test.webm G_DEBUG=fatal-criticals
mkdir -m 700 "$XDG_RUNTIME_DIR"
Xvfb :77 -screen 0 1024x768x24 -nolisten tcp &
timeout 8 bash -c 'until xdotool getdisplaygeometry >/dev/null 2>&1; do sleep .1; done'
if [[ $GND_TEST_FILE_SEEK == 1 || $GND_TEST_FILE_SEEK == reverse ]]; then
  gcc -Wall -Werror -fPIC -shared tests/seek-file-ui.c -o /tmp/seek.so $(pkg-config --cflags --libs gtk4)
  export MONITOR=/tmp/seek.so
fi
dbus-run-session -- bash -ec '
  LD_PRELOAD="${MONITOR:-}" "$APP" &
  app=$!
  trap "kill $app 2>/dev/null || true" EXIT
  window=$(timeout 12 xdotool search --sync --onlyvisible --pid "$app" --name "." |head -1)
  test -n "$window"
  xdotool windowsize "$window" 360 480
  sleep 1
  xdotool mousemove --window "$window" 160 146 click 1
  listening() { ss -H -ltn "sport = :7236" | grep -q .; }
  for i in {1..80}; do
    if listening; then break; fi
    sleep .1
  done
  listening || { echo "No RTSP listener" >&2; exit 1; }
  # The sender must end the session before the receiver watchdog fires.
  timeout -k 2 18 python3 tests/rtsp-file-receiver.py &
  reader=$!
  for i in {1..150}; do
    if ! listening; then break; fi
    sleep .1
  done
  if listening; then echo "RTSP listener still open after expected EOS" >&2; exit 1; fi
  wait "$reader"
  kill -0 "$app"
  sleep 1
  width=$(xdotool getwindowgeometry --shell "$window" | sed -n "s/^WIDTH=//p")
  xdotool mousemove --window "$window" "$((width-28))" 27 click 1
  timeout 8 tail --pid="$app" -f /dev/null
  wait "$app"
'
INNER
# Allow startup and encoder drain time, but reject a short or endless stream.
ffprobe -v error -count_packets -show_entries stream=codec_type,codec_name,width,height,duration,nb_read_packets -of json "$tmp/out/file.ts" |
python3 -c '
import json,sys
streams={s["codec_type"]:s for s in json.load(sys.stdin)["streams"]}
for kind, codec in [("audio","aac"),("video","h264")]:
    stream=streams[kind]
    print(stream)
    if stream["codec_name"] != codec or not 7 <= float(stream["duration"]) <= 11 or int(stream["nb_read_packets"]) < 90:
        raise SystemExit("short or incorrect RTSP stream")
'
ffmpeg -v error -xerror -i "$tmp/out/file.ts" -map 0:v:0 -map 0:a:0 -f null -
if [[ $seek == 1 || $seek == reverse ]]; then
  test -f "$tmp/out/seek-confirmed"
  python3 "$tmp/src/tests/check-seek-media.py" "$tmp/out/file.ts" "$seek"
fi
