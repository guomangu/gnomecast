#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""GTK fixture. Install only inside an isolated test container."""
import json
import sys

for line in sys.stdin:
    request = json.loads(line)
    if request["op"] not in ("hello", "discover"):
        sys.exit(1)
    print(json.dumps(dict(v=1, reply=request["id"], ok=True)), flush=True)
    if request["op"] == "discover":
        for n, kind in enumerate(["dlna", "airplay", "cast"]):
            route = dict(device=str(n), name="Salon" if n < 2 else "Bureau",
                         interface="test0", protocol=kind, audio_only=n == 1,
                         location="192.0.2.1:8009" if n else "http://192.0.2.1/device.xml")
            print(json.dumps(dict(v=1, event="device_added", route=route)), flush=True)
