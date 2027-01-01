#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
cd "$(dirname "$0")/.."
state=$(realpath ../../state)
sdk=$state/with-go-sdk
export GND_MEDIA_FIXTURES="$state/fixtures" GNOMECAST_BUILD_IMAGE=localhost/gnomecast-pack9:44
export GOENV=off GOTELEMETRY=off GOFLAGS='' GOPROXY=off GOWORK=off
export GIT_ALLOW_PROTOCOL='' GIT_NO_LAZY_FETCH=1
[[ $# == 0 || ( $# == 1 && $1 == --check ) ]] || exit 2
for tool in git python3 msgfmt ffmpeg ffprobe rpm podman; do command -v "$tool" >/dev/null; done
test -x "$sdk"
test -d "$GND_MEDIA_FIXTURES"
test -d "$state/go-lot8aa/vendor/go2tv.app/screencast"
"$sdk" go version
msgfmt --check -o /dev/null po/fr.po
# Report independent permission errors in one run. No interface changes.
failed=0
python3 - <<'PY' || failed=1
import socket as s
import sys
def loopback(kind):
    with s.socket(s.AF_INET, kind) as sock:
        sock.bind(('127.0.0.1', 0))
        if kind == s.SOCK_STREAM:
            sock.listen(1)
def portal():
    a, b = s.socketpair()
    with a, b:
        a.getpeername()
def routes():
    with s.socket(s.AF_NETLINK, s.SOCK_RAW, s.NETLINK_ROUTE):
        s.if_nametoindex('lo')
errors = []
for name, probe in [('TCP', lambda: loopback(s.SOCK_STREAM)),
                    ('UDP', lambda: loopback(s.SOCK_DGRAM)),
                    ('Netlink', routes), ('Portail Unix', portal)]:
    try:
        probe()
    except OSError as error:
        errors.append(f'{name} — {error}')
if errors:
    sys.exit('\n'.join(errors))
PY
for image in "$GNOMECAST_BUILD_IMAGE" localhost/gnomecast-runtime:44; do
    if ! podman run --pull=never --rm --network none --security-opt label=disable "$image" \
        bash -ec 'test "$(rpm -E %fedora)" = 44 && test "$(uname -m)" = x86_64'; then
        echo "Image locale inutilisable — $image" >&2
        failed=1
    fi
done
(( failed == 0 )) || exit 1
[[ ${1:-} != --check ]] || exit 0
revision=$(git rev-parse HEAD)
verify_tree() {
    [[ $(git rev-parse HEAD) == "$revision" && -z $(git status --porcelain --untracked-files=normal) ]] ||
        { echo "Révision modifiée ou dépôt non propre" >&2; exit 1; }
}
verify_tree
grep -Eq '^Release: .*\.preview42%' packaging/gnomecast.spec
out=dist/preview42-fc44
mkdir -p dist
[[ ! -e $out || ( -d $out && ! -L $out && -z $(ls -A "$out") ) ]] ||
    { echo "Sortie déjà présente — $out" >&2; exit 1; }
tmp=$(mktemp -d "$PWD/dist/.preview42.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
m=$tmp/module
stage=$tmp/output
mkdir "$stage"
python3 scripts/prepare-go2tv.py "$state/go2tv" "$m"
cp -a --reflink=auto "$state/go-lot8aa/vendor" "$m/"
find "$m/vendor/go2tv.app/screencast" -name 'gnomecast_*.go' -type f -delete
python3 scripts/bind-portal.py "$m"
"$sdk" python3 scripts/check-hap.py "$m"
(
    cd "$m"
    "$sdk" go vet -mod=vendor -buildvcs=false ./cmd/gnd-go2tv
    "$sdk" go test -count=1 -v -race -mod=vendor ./cmd/gnd-go2tv
    "$sdk" go test -count=1 -v -race -mod=vendor \
        go2tv.app/screencast/capture go2tv.app/screencast/internal/pipeline
) | tee "$stage/tests.log"
awk '/^--- PASS: Test[^ /]+ / {n++} /--- SKIP:/ {skip++} /^ok[[:space:]]/ && /cmd\/gnd-go2tv[[:space:]]/ {engine=n}
     END {exit (engine < 106 || skip > 0)}' "$stage/tests.log" ||
    { echo "Suite incomplète ou tests ignorés" >&2; exit 1; }
verify_tree
"$sdk" packaging/build-preview.sh 44 "$m" "$stage"
test -s "$stage/gnomecast-$revision-sources.tar.xz"
rpms=("$stage"/x86_64/*.rpm)
[[ ${#rpms[@]} == 1 && $(rpm -qp --qf '%{NAME}-%{RELEASE}.%{ARCH}' "${rpms[0]}") == gnomecast-*.preview42.fc44.x86_64 ]]
packaging/test-installed.sh 44 "$stage/x86_64"
verify_tree
(cd "$stage" && sha256sum x86_64/*.rpm *.tar.xz > SHA256SUMS && sha256sum -c SHA256SUMS)
mv -T "$stage" "$out"
echo "Préversion validée dans $out"
