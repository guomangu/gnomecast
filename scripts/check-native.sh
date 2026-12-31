#!/bin/bash
set -eu
for resolved in false true; do
  for daemon in true false; do
    out=/tmp/build-$resolved-$daemon
    meson setup "$out" --buildtype=debugoptimized -Dsystemd_resolved="$resolved" -Dbuild_daemon="$daemon"
    meson configure "$out"
    meson compile -C "$out" -j4
    meson test -C "$out" --print-errorlogs
  done
done
