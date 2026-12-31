#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Drive each simulated status change only after GTK observed the previous one."""
import json
from pathlib import Path
import sys
import time


def wait(stage):
    for _ in range(200):
        if Path("/tmp/" + stage).exists():
            return
        time.sleep(.05)
    raise TimeoutError(stage)


def probe(kind, state, code=""):
    print(json.dumps({"v": 1, "event": "discovery_status", "interface": "wlo1",
                      "probe": kind, "state": state, "code": code}), flush=True)


assert sys.argv[1:] == ["--ipc"]
for line in sys.stdin:
    request = json.loads(line)
    assert request["op"] in ("hello", "discover")
    print(json.dumps({"v": 1, "reply": request["id"], "ok": True,
                      "features": ["discover"]}), flush=True)
    if request["op"] == "discover":
        wait("sized")
        probe("mdns", "blocked", "EPERM")
        probe("ssdp", "blocked", "EACCES")
        wait("dismissed")
        probe("ssdp", "active")
        wait("partial")
        probe("mdns", "active")
