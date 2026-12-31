#!/usr/bin/env bash
# Build an immutable snapshot even if another worktree is merged during tests.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
revision=$(git rev-parse --verify --end-of-options "${1:-HEAD}^{commit}")
snapshot=$(mktemp -d)
trap 'rm -rf -- "$snapshot"' EXIT
printf 'Testing %s\n' "$revision"
git archive "$revision" | tar -x -C "$snapshot"
podman run --rm --network none --security-opt label=disable \
  -v "$snapshot:/src:ro" -w /src "${GNOMECAST_TEST_IMAGE:-localhost/gnomecast:45}" bash scripts/check-native.sh
