#!/usr/bin/env python3
"""Verify pinned Git archives locally without extracting them."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]


def verify(name, repo, entry):
    commit = entry["commit"]
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError(f"{name}: invalid commit")
    digest = hashlib.sha256()
    with subprocess.Popen(
        ["git", "-C", repo, "archive", "--format=tar", commit],
        env=dict(os.environ, GIT_NO_LAZY_FETCH="1", GIT_NO_REPLACE_OBJECTS="1",
                 GIT_ALLOW_PROTOCOL=""),
        stdout=subprocess.PIPE,
    ) as proc:
        for chunk in iter(lambda: proc.stdout.read(1024 * 1024), b""):
            digest.update(chunk)
        if proc.wait():
            raise ValueError(f"{name}: cannot archive {commit}")
    if digest.hexdigest() != entry["sha256"]:
        raise ValueError(f"{name}: SHA256 mismatch, got {digest.hexdigest()}")
    print(f"{name}: OK {digest.hexdigest()}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("go2tv", type=Path, help="local Go2TV repository")
    args = parser.parse_args()
    lock = json.loads((ROOT / "upstream.lock").read_text(encoding="utf-8"))
    if lock["schema_version"] != 1 or lock["archive_format"] != "tar":
        raise ValueError("unsupported upstream.lock format")
    verify("gnd", ROOT, lock["gnd"])
    verify("go2tv", args.go2tv, lock["go2tv"])


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as error:
        sys.exit(f"verify-upstream: {error}")
