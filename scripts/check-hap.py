#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run Go2TV sender against the receiver, without changing the locked module."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("module", type=Path)
module = parser.parse_args().module.resolve(strict=True)
tests = Path(__file__).resolve().parents[1] / "tests"
overlay = {
    str(module / "airplay/receiver_interop.go"): str(tests / "hap-client.go"),
    str(module / "cmd/gnd-go2tv/interop_test.go"): str(tests / "hap-interop_test.go"),
}
with tempfile.TemporaryDirectory() as tmp:
    config = Path(tmp) / "overlay.json"
    config.write_text(json.dumps({"Replace": overlay}))
    subprocess.run(["go", "test", "-race", "-mod=vendor", "-overlay=" + str(config),
                    "-count=3", "-run", "^TestAirPlaySenderInterop$", "./cmd/gnd-go2tv"],
                   cwd=module, check=True)
