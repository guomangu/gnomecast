#!/usr/bin/env python3
"""Prepare a private Go2TV module from a verified local Git archive."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
COMMAND = Path("cmd/gnd-go2tv")


def prepare(repo, out):
    lock = json.loads((ROOT / "upstream.lock").read_text(encoding="utf-8"))
    if lock["schema_version"] != 1 or lock["archive_format"] != "tar":
        raise ValueError("unsupported upstream.lock format")
    entry = lock["go2tv"]
    if not re.fullmatch(r"[0-9a-f]{40}", entry["commit"]):
        raise ValueError("invalid commit")
    files = sorted((ROOT / "engine" / COMMAND).glob("*.go"))
    if not files or any(f.is_symlink() or not f.is_file() for f in files):
        raise ValueError("missing or invalid engine sources")

    with tempfile.TemporaryFile(dir=out.parent) as archive:
        subprocess.run(
            ["git", "-C", repo, "archive", "--format=tar", entry["commit"]],
            env=dict(os.environ, GIT_NO_LAZY_FETCH="1", GIT_NO_REPLACE_OBJECTS="1",
                     GIT_ALLOW_PROTOCOL=""),
            stdout=archive, check=True,
        )
        archive.seek(0)
        if hashlib.file_digest(archive, "sha256").hexdigest() != entry["sha256"]:
            raise ValueError("Go2TV archive SHA256 mismatch")
        archive.seek(0)
        out.mkdir(mode=0o700)
        try:
            with tarfile.open(fileobj=archive, mode="r:") as source:
                for member in source:
                    if not (member.isfile() or member.isdir()):
                        raise ValueError(f"unsupported entry: {member.name}")
                    source.extract(member, out, filter="data")
            (out / COMMAND).mkdir()
            for path in files:
                shutil.copyfile(path, out / COMMAND / path.name)
        except BaseException:
            shutil.rmtree(out)
            raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("GO2TV_CHECKOUT", type=Path)
    parser.add_argument("OUT", type=Path)
    args = parser.parse_args()
    try:
        prepare(args.GO2TV_CHECKOUT, args.OUT)
    except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError,
            tarfile.TarError) as error:
        parser.error(str(error))
