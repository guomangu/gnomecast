#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
import json
import os
import sys
from pathlib import Path


def emit(**fields):
    print(json.dumps(dict(v=1, **fields)), flush=True)


def record(action):
    with open("/tmp/actions", "a") as out:
        print(action, file=out)


desktop = sys.argv[1] == "--ipc-desktop"
if desktop:
    assert os.read(3, 4) == b"test"
    record("fd3")
for line in sys.stdin:
    req = json.loads(line)
    emit(reply=req["id"], ok=True, features=["desktop"] if desktop else ["discover"])
    if req["op"] == "discover":
        assert not desktop
        record("discover")
        emit(event="device_added", route=dict(device="synthetic", name="Salon",
             interface="test0", protocol="airplay", audio_only=False, location="192.0.2.1:7000"))
    elif req["op"] == "start":
        assert desktop and req["source"] == dict(kind="desktop", node=42)
        assert req["route"]["device"] == "synthetic"
        emit(event="state", state="playing", detail="live", seq=1,
             session=req["session"], generation=req["generation"])
        record("playing")
        Path("/tmp/playing").touch()
if desktop:
    record("eof")
