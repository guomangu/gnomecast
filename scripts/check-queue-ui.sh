#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
podman run --rm -i --network none --security-opt label=disable \
  -v "$root:/project:ro" -w /project "${GNOMECAST_TEST_IMAGE:-localhost/gnomecast-media:45}" bash -es <<'CONTAINER'
export XDG_RUNTIME_DIR=/tmp/run DISPLAY=:78 GDK_BACKEND=x11 GSK_RENDERER=cairo
export GTK_A11Y=none G_DEBUG=fatal-warnings LC_ALL=C.UTF-8
gcc -Wall -Werror -Isrc tests/queue-ui.c src/app/nd-queue-dialog.c src/nd-media-queue.c src/nd-file-info.c \
  -o /tmp/test-queue-ui $(pkg-config --cflags --libs libadwaita-1 gstreamer-pbutils-1.0)
mkdir -m 700 "$XDG_RUNTIME_DIR" /tmp/media
touch /tmp/media/{c,a}.mp4
printf '1\n00:00:00,100 --> 00:00:00,700\nÉté — اختبار\n' > /tmp/cue.srt
ffmpeg -nostdin -loglevel error -f lavfi -i sine=frequency=440 -f lavfi -i sine=frequency=660 \
  -f lavfi -i color=black:s=320x180 -i /tmp/cue.srt -t 0.8 -map 2:v -map 0:a -map 1:a -map 3:s -metadata:s:a:0 language=fra -metadata:s:a:1 language=ara \
  -c:a aac -c:v libvpx -c:s srt /tmp/media/b.mkv
Xvfb :78 -screen 0 1024x768x24 -nolisten tcp &
timeout 8 bash -c 'until xdotool getdisplaygeometry >/dev/null 2>&1; do sleep .1; done'
timeout 15 dbus-run-session -- /tmp/test-queue-ui
CONTAINER
