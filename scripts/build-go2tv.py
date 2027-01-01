#!/usr/bin/env python3
"""Build the private helper offline from a prepared module."""

import os
from pathlib import Path
import subprocess
import sys

COMMAND = Path("cmd/gnd-go2tv")


def sources(directory):
    entries = {}
    for path in directory.iterdir():
        if path.is_symlink() or not path.is_file():
            raise SystemExit(f"Unexpected overlay entry: {path}")
        entries[path.name] = path.read_bytes()
    return entries


def build(go, module, output):
    if not module.is_absolute() or not (module / "vendor/modules.txt").is_file():
        raise SystemExit("Expected absolute module path with vendor/modules.txt")
    overlay = Path(__file__).resolve().parents[1] / "engine" / COMMAND
    expected = {k: v for k, v in sources(overlay).items() if k.endswith(".go")}
    target = module / COMMAND
    if not expected or target.is_symlink() or sources(target) != expected:
        raise SystemExit("Stale or modified overlay. Prepare the Go2TV module again.")

    subprocess.run([sys.executable, str(Path(__file__).with_name("bind-portal.py")),
                    "--check", str(module)], check=True)
    env = dict(os.environ, GOTOOLCHAIN="local", GOPROXY="off", GOWORK="off",
               CGO_CFLAGS_ALLOW="^-fno-strict-overflow$", GOFLAGS="", GOENV="off", GOTELEMETRY="off")
    package = "./" + str(COMMAND)
    deps = subprocess.check_output(
        [go, "list", "-buildvcs=false", "-mod=vendor", "-deps", package],
        cwd=module, env=env, text=True,
    )
    for dep in deps.splitlines():
        if dep.startswith(("fyne.io/", "github.com/fyne-io/", "github.com/alexballas/refyne")):
            raise SystemExit(f"Forbidden GUI dependency: {dep}")
    subprocess.run(
        [go, "build", "-mod=vendor", "-trimpath", "-buildvcs=false",
         "-o", output.absolute(), package],
        cwd=module, env=env, check=True,
    )


if __name__ == "__main__":
    build(sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3]))
