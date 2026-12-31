#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# No host runtime directory, capture devices, system bus, network or home.
set -euo pipefail
root=$(realpath "$(dirname "$0")/..")
helper=$(realpath "${1:?path to the private helper}")
test -x "$helper"
mode=${2:-stop}
case $mode in
  dlna-openh264|cast-openh264|airplay1-openh264) ;;
  dlna-software|cast-software|airplay1-software|dlna-fallback|cast-fallback|airplay1-fallback) ;;
  dlna-hd|cast-hd|airplay1-hd|dlna-eco|cast-eco|airplay1-eco|cast-flash|airplay1-flash|flash-long|flash|flash-screen|portrait|wide|portrait-fill|wide-fill|cast-suspend|airplay1-suspend|dlna-silent|cast-silent|airplay1-silent|stop|no-get|eof|kill|cast|cast-fill|airplay1-fill|fill|suspend|airplay1) ;; *) exit 2 ;; esac
exec timeout -k 3 80 bwrap --die-with-parent --unshare-all --clearenv \
  --ro-bind /usr /usr --symlink usr/lib64 /lib64 --symlink usr/lib /lib --symlink usr/bin /bin \
  --ro-bind /etc/ld.so.cache /etc/ld.so.cache --ro-bind /etc/passwd /etc/passwd \
  --ro-bind /etc/group /etc/group --ro-bind /etc/dbus-1 /etc/dbus-1 --ro-bind /etc/machine-id /etc/machine-id \
  --dev /dev --proc /proc --tmpfs /tmp --dir /run --dir /tmp/home --dir /tmp/runtime \
  --setenv PATH /usr/bin --setenv HOME /tmp/home --setenv XDG_RUNTIME_DIR /tmp/runtime \
  --setenv GND_TEST_END "$mode" --setenv PIPEWIRE_RUNTIME_DIR /tmp/runtime --ro-bind "$helper" /helper \
  --ro-bind "$root/tests/test-dlna.py" /renderer.py \
  --ro-bind "$root/tests/airplay-loop.py" /airplay-loop.py \
  --ro-bind "$root/tests/cast-loop.py" /cast-loop.py \
  --ro-bind "$root/tests/pipewire-live.py" /test.py --chdir /tmp \
  /usr/bin/bash -ec 'chmod 700 /tmp/runtime; exec dbus-run-session -- python3 /test.py'
