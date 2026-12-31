#!/usr/bin/env bash
# Run the pinned upstream checkout with caches prepared outside the container.
set -euo pipefail
source_dir=$(realpath "${1:?Go2TV checkout required}")
cache=$(realpath -m "${2:?dedicated build cache required}")
mkdir -p "$cache"
modules=$(go env GOMODCACHE)
toolchain=/modules/golang.org/toolchain@v0.0.1-go1.27.5.linux-amd64
podman run --rm --network none --security-opt label=disable \
  -v "$source_dir:/source:ro" -v "$modules:/modules:ro" \
  -v "$cache:/cache" \
  -e PATH="$toolchain/bin:/usr/bin:/bin" -e CGO_CFLAGS_ALLOW="^-fno-strict-overflow$" -e GOCACHE=/cache -e GOMODCACHE=/modules \
  -e GOPROXY=off -e GOTOOLCHAIN=local -e GOMAXPROCS=2 \
  -w /source localhost/gnomecast-ui:45 go test -buildvcs=false ./...
