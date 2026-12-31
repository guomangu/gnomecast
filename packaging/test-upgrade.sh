#!/usr/bin/env bash
# Test only local builds in a disposable network-isolated Fedora runtime.
set -euo pipefail
release=${1:?Fedora version}
case "$release" in 44|45) ;; *) exit 2 ;; esac
old=$(realpath "${2:?previous RPM}")
new=$(realpath "${3:?new RPM}")
test -f "$old" && test -f "$new"
podman run --rm -i --network none --security-opt label=disable \
    -v "$old:/old.rpm:ro" -v "$new:/new.rpm:ro" \
    "localhost/gnomecast-runtime:$release" bash -es <<'TEST'
set -euo pipefail
sha256sum /usr/bin/gnome-network-displays >/tmp/native.sha
check_version() {
    test "$(rpm -q gnomecast)" = "$(rpm -qp "$1")"
    rpm -V gnomecast
    printf '%s\n' '{"v":1,"op":"hello","id":"check"}' |
        /usr/libexec/gnomecast/gnd-go2tv --ipc | grep '"ok":true'
    sha256sum -c /tmp/native.sha
}
for operation in install upgrade downgrade; do
    package=/old.rpm
    if [[ "$operation" == upgrade ]]; then package=/new.rpm; fi
    dnf -y --disablerepo='*' "$operation" "$package"
    check_version "$package"
done
TEST
