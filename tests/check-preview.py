#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the Meson preview identity and its desktop launcher."""
import argparse
from configparser import ConfigParser
from pathlib import Path
import re

APP_ID = "org.gnomecast.Preview"
NAME = "Gnomecast"
COMMAND = "gnomecast"
DESKTOP = Path(__file__).resolve().parents[1] / "packaging" / f"{APP_ID}.desktop"


def check(build, desktop=DESKTOP):
    header = build / "gnome-network-displays-config.h"
    text = header.read_text(encoding="utf-8")
    for key, expected in {
        "ND_GNOMECAST_PREVIEW": "1",
        "ND_APPLICATION_ID": f'"{APP_ID}"',
        "ND_APPLICATION_NAME": f'"{NAME}"',
        "GETTEXT_PACKAGE": f'"{COMMAND}"',
    }.items():
        values = re.findall(rf"^#define[ \t]+{key}[ \t]+(.+)$", text, re.MULTILINE)
        if values != [expected]:
            raise SystemExit(f"{header}: expected {key} {expected}, got {values}")

    parser = ConfigParser(interpolation=None)
    parser.optionxform = str
    parser.read_string(desktop.read_text(encoding="utf-8"), source=str(desktop))
    entry = parser["Desktop Entry"]
    for key, expected in {"Name": NAME, "Exec": COMMAND, "Icon": APP_ID}.items():
        if entry.get(key) != expected:
            raise SystemExit(f"{desktop}: expected {key}={expected}, got {entry.get(key)!r}")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("build", type=Path, help="Meson build directory")
    check(cli.parse_args().build)
    print(f"{APP_ID} identity OK")
