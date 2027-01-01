#!/usr/bin/env python3
"""Collect notices for the offline gnd-go2tv build graph, not all of vendor."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

LICENSES = ("license", "licence", "copying")
NOTICES = LICENSES + ("copyright", "notice", "authors", "patents", "legal", "unlicense")


def collect(module, out):
    env = dict(os.environ, GOENV="off", GOWORK="off", GOPROXY="off",
               GOTOOLCHAIN="local", GOFLAGS="", GOTELEMETRY="off")

    def go(*args):
        return subprocess.check_output(["go", *args], cwd=module, env=env,
                                       text=True).strip()

    info = json.loads(go("env", "-json", "GOROOT", "GOVERSION", "GOOS", "GOARCH"))
    roots = {"toolchain": Path(info.pop("GOROOT")).resolve()}
    components = {"toolchain": {"version": info["GOVERSION"], "packages": []}}
    template = ('{{.ImportPath}} {{if .Module}}{{.Module.Path}} '
                '{{if .Module.Main}}main{{else}}{{.Module.Version}}{{end}}'
                '{{else}}toolchain std{{end}}')
    target = "./cmd/gnd-go2tv"
    graph = go("list", "-buildvcs=false", "-mod=vendor", "-deps", "-f", template, target)
    for line in sorted(graph.splitlines()):
        package, name, version = line.split()
        if name != "toolchain":
            root = module if version == "main" else module / "vendor" / name
            if not root.resolve().is_relative_to(module) or ".." in Path(name).parts or Path(name).is_absolute():
                raise ValueError(f"unsafe module path: {name}")
            roots[name] = root
            components.setdefault(name, {"version": version, "packages": []})
        components[name]["packages"].append(package)

    out.mkdir(parents=True, exist_ok=False)
    missing = []
    for name, component in sorted(components.items()):
        root = roots[name]
        files = component["files"] = {}
        for path in sorted(root.iterdir()):
            if not path.name.lower().startswith(NOTICES) or not path.is_file():
                continue
            if path.is_symlink():
                raise ValueError(f"unexpected symlink: {path}")
            content = path.read_bytes()
            if not content.strip():
                continue
            relative = Path(name) / path.name
            dest = out / relative
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(content)
            files[str(relative)] = hashlib.sha256(content).hexdigest()
        if not any(Path(f).name.lower().startswith(LICENSES) for f in files):
            missing.append(name)

    manifest = dict(target=target, build=info, components=components, missing=missing)
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2, sort_keys=True)
                                       + "\n", encoding="utf-8")
    if missing:
        raise ValueError("missing license texts: " + ", ".join(missing))
    print(f"{len(components)} components including Go and main module")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("MODULE", type=Path)
    parser.add_argument("OUT", type=Path)
    args = parser.parse_args()
    try:
        collect(args.MODULE.resolve(), args.OUT)
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
