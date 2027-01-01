#!/usr/bin/env bash
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
version=${1:?Fedora release}
case "$version" in 44|45) ;; *) exit 2 ;; esac
module=$(realpath "${2:?prepared Go module with vendor}")
out=$(realpath -m "${3:?output directory}")
mkdir -p "$out"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir "$tmp/gnomecast"
revision=$(git rev-parse HEAD)
git archive "$revision" | tar -x -C "$tmp/gnomecast"
printf "%s\n" "$revision" >"$tmp/gnomecast/REVISION"
cd "$tmp/gnomecast"
export GOTOOLCHAIN=local GOPROXY=off GOWORK=off
export CGO_CFLAGS_ALLOW='^-fno-strict-overflow$'
python3 scripts/build-go2tv.py "$(command -v go)" "$module" gnd-go2tv
python3 packaging/collect-go-licenses.py "$module" go-licenses
python3 packaging/source-bundle.py "$module" "$out"
tar -cf "$tmp/gnomecast.tar" -C "$tmp" gnomecast
podman run --pull=never --rm --network none --security-opt label=disable \
  -v "$tmp:/inputs:ro" -v "$out:/rpm" "${GNOMECAST_BUILD_IMAGE:-localhost/gnomecast:$version}" \
  rpmbuild -bb --define '_sourcedir /inputs' --define '_rpmdir /rpm' \
  --define '_smp_build_ncpus 3' /inputs/gnomecast/packaging/gnomecast.spec
