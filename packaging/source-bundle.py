#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Rebuild an offline Linux source subset and compare it with the staged helper."""
import argparse
import filecmp
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile

SOURCES = ("GoFiles", "CgoFiles", "CFiles", "CXXFiles", "MFiles", "HFiles",
           "FFiles", "SFiles", "SwigFiles", "SwigCXXFiles", "SysoFiles", "EmbedFiles")
NOTICES = ("license", "licence", "copying", "copyright", "notice", "authors",
           "patents", "legal", "unlicense")


def subset(module, dest):
    files = {"go.mod", "go.sum", "vendor/modules.txt", "LICENSE"}
    fields = ','.join(('Standard', 'Dir', 'ImportPath', *SOURCES))
    stream = "".join(
        sp.check_output(["go", "list", "-buildvcs=false", "-mod=vendor", "-test", "-deps", *flags,
                         "-json=" + fields, "./cmd/gnd-go2tv",
                         "go2tv.app/screencast/capture", "go2tv.app/screencast/internal/pipeline"], cwd=module, text=True)
        for flags in ([], ["-race"])
    )
    decoder = json.JSONDecoder()
    offset = 0
    while offset < len(stream):
        if stream[offset].isspace():
            offset += 1
            continue
        package, offset = decoder.raw_decode(stream, offset)
        if package.get("Standard") or not package.get("Dir"):
            continue
        directory = Path(package["Dir"])
        if not directory.is_relative_to(module):
            # Go may generate the test main in its private cache.
            if package["ImportPath"] == "go2tv.app/go2tv/v3/cmd/gnd-go2tv.test":
                continue
            raise ValueError("unexpected dependency outside the module")
        for field in SOURCES:
            for name in package.get(field, []):
                path = directory / name
                if path.is_absolute() and not path.is_relative_to(module):
                    if package["ImportPath"].endswith(".test") and Path(name).is_absolute():
                        continue
                    raise ValueError("file outside the module")
                files.add(str(path.relative_to(module)))
        while directory != module:
            for path in directory.iterdir():
                if path.name.lower().startswith(NOTICES) and path.is_file():
                    files.add(str(path.relative_to(module)))
            directory = directory.parent
    for directory, pattern in (("cmd/gnd-go2tv", "*.go"),
                               ("vendor/go2tv.app/screencast/capture", "gnomecast*.go")):
        files.update(str(p.relative_to(module)) for p in (module / directory).glob(pattern))
    for name in sorted(files):
        path = module / name
        if not path.is_relative_to(module) or path.resolve() != path or not path.is_file():
            raise ValueError(f"unexpected input: {name}")
        target = dest / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)
        target.chmod(0o644)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("module", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    revision = (root / "REVISION").read_text().strip()
    if not (root / "go-licenses/manifest.json").is_file():
        raise SystemExit("Run in the staged build after collecting licenses")
    os.environ.update(GOFLAGS="", GOENV="off", GOWORK="off", GOTOOLCHAIN="local",
                      GOPROXY="off", GOTELEMETRY="off", CGO_CFLAGS_ALLOW="^-fno-strict-overflow$")
    with tempfile.TemporaryDirectory() as tmp:
        stage = Path(tmp) / "gnomecast"
        shutil.copytree(root, stage, symlinks=True)
        (stage / "gnd-go2tv").unlink()
        dest = stage / "go-module"
        subset(args.module.resolve(), dest)
        rebuilt = Path(tmp) / "rebuilt"
        sp.run([sys.executable, stage / "scripts/build-go2tv.py", "go", dest, rebuilt],
               check=True)
        if not filecmp.cmp(root / "gnd-go2tv", rebuilt, shallow=False):
            raise SystemExit("Rebuilt helper differs from staged executable")
        sp.run(["go", "test", "-mod=vendor", "-race", "./cmd/gnd-go2tv",
                "go2tv.app/screencast/capture", "go2tv.app/screencast/internal/pipeline"], cwd=dest, check=True)
        name = f"gnomecast-{revision}-sources.tar.xz"
        sp.run(["tar", "--sort=name", "--owner=0", "--group=0", "--numeric-owner",
                "--mtime=@0", "--mode=u+rwX,go+rX,go-w", "-cJf", Path(tmp) / name,
                "-C", tmp, "gnomecast"], check=True)
        with (args.output / name).open("xb") as out, (Path(tmp) / name).open("rb") as src:
            shutil.copyfileobj(src, out)


if __name__ == "__main__":
    main()
