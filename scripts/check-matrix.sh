#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run in an isolated build environment with the locked Go toolchain on PATH.
set -euo pipefail
module=$(realpath "${1:?prepared vendor module}")
out=$(realpath -m "${2:?new output directory}")
if [[ -n ${GND_MEDIA_FIXTURES:-} ]]; then
  export GND_MEDIA_FIXTURES
  GND_MEDIA_FIXTURES=$(realpath "$GND_MEDIA_FIXTURES")
  test -s "$GND_MEDIA_FIXTURES/deux pistes.mkv"
  test -s "$GND_MEDIA_FIXTURES/légendes.srt"
fi
mkdir "$out"
export GOWORK=off GOENV=off GOTOOLCHAIN=local GOPROXY=off GOTELEMETRY=off
export CGO_CFLAGS_ALLOW='^-fno-strict-overflow$'
python3 scripts/bind-portal.py --check "$module"
(
  cd "$module"
  go test -race -mod=vendor ./cmd/gnd-go2tv go2tv.app/screencast/capture
)
for resolved in false true; do
  for daemon in false true; do
    for helper in off on; do
      opt=
      if [[ $helper == on ]]; then opt=$module; fi
      build="$out/resolved-$resolved-daemon-$daemon-go-$helper"
      meson setup "$build" --buildtype=debugoptimized \
        -Dsystemd_resolved="$resolved" -Dbuild_daemon="$daemon" -Dgo2tv_module="$opt"
      meson compile -C "$build" -j 3
      meson test -C "$build" --num-processes 2 --print-errorlogs
      if [[ $helper == on ]]; then
        python3 tests/test-dlna.py "$build/gnd-go2tv"
        python3 tests/check-reuse.py "$build/gnd-go2tv"
        # The private helper is identical across native flag combinations.
        if [[ -n ${GND_MEDIA_FIXTURES:-} && $resolved == false && $daemon == false ]]; then
          python3 tests/check-audio-selection.py "$build/gnd-go2tv" "$GND_MEDIA_FIXTURES"
          python3 tests/check-audio-selection.py "$build/gnd-go2tv" "$GND_MEDIA_FIXTURES" --subtitles
        fi
      fi
    done
  done
done
