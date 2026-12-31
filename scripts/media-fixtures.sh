#!/usr/bin/env bash
# Generate disposable, synthetic media. Refuse any existing directory.
set -euo pipefail
umask 077
mkdir -- "${1:?provide a new directory}"
cd -- "$1"
export LC_ALL=C
ff() {
  ffmpeg -nostdin -v error -n "$@"
}
cat >'légendes.srt' <<'SRT'
1
00:00:00,500 --> 00:00:02,000
Écran de contrôle — été

2
00:00:02,500 --> 00:00:03,750
اختبار العرض
SRT
video='testsrc2=size=640x360:rate=30:duration=4'
tone='sine=frequency=440:sample_rate=48000:duration=4'
ff -f lavfi -i "$video" -f lavfi -i "$tone" -filter:a volume=0.15 \
  -c:v libx264 -threads 2 -preset veryfast -c:a aac -movflags +faststart 'mire été.mp4'
ff -i 'mire été.mp4' -f lavfi -i "${tone/440/660}" -i 'légendes.srt' \
  -map 0:v -map 0:a -map 1:a -map 2:s -c copy -c:a:1 aac -filter:a:1 volume=0.15 \
  -metadata:s:a:0 language=fra -metadata:s:a:1 language=ara 'deux pistes.mkv'
ff -i 'mire été.mp4' -c:v libvpx -deadline realtime -threads 2 -c:a libopus test.webm
ff -i 'mire été.mp4' -vn -c:a flac test.flac
ff -i 'mire été.mp4' -an -c:v copy muet.mp4
for ext in jpg png; do
  ff -i muet.mp4 -frames:v 1 -update 1 "mire.$ext"
done
for file in *.mp4 *.mkv *.webm *.flac *.jpg *.png; do
  ffprobe -v error -show_entries stream=codec_name -of csv=p=0 "$file"
  ff -i "$file" -map '0:v?' -map '0:a?' -f null -
done
head -c 128 test.webm > tronqué.webm
truncate -s 4294967312 sparse.bin
printf 'range-end' | dd of=sparse.bin conv=notrunc bs=1 seek=4294967303 status=none
