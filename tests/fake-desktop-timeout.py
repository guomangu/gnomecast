#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Simulate a desktop receiver without opening any network connection."""
import json
import os
import sys


def emit(**fields):
    print(json.dumps(dict(v=1, **fields)), flush=True)


def command(op):
    req = json.loads(sys.stdin.readline())
    assert req["op"] == op and req["v"] == 1
    emit(reply=req["id"], ok=True, features=["desktop"])
    return req


assert sys.argv[1:] == ["--ipc-desktop"]
assert os.read(3, 1) == b"X"
command("hello")
start = command("start")
mode = start["route"]["device"]
success = mode.startswith("success")
assert start["source"]["software"] is success
assert start["source"]["economy"] is (mode == "no-get")
assert start["source"] == {"kind": "desktop", "node": 42, "fill": mode == "legacy-auth",
                           "audio": not success, "software": success, "economy": mode == "no-get",
                           "window": mode == "legacy-auth" or success}
identity = dict(session=start["session"], generation=start["generation"])
emit(**identity, seq=1, event="transport", phase="listening", port=45678, encoder="h264_qsv",
     url="http://127.0.0.1:45678/private-test-token")
if mode == "legacy-auth":
    assert start["route"]["airplay1"] is True and start["route"]["airplay1_hls"] is True
    emit(**identity, seq=2, event="error", code="AIRPLAY_AUTH_REQUIRED")
elif mode.startswith(("PLAY_", "HTTP_")):
    code, _, variant = mode.partition("-")
    if code == "PLAY_TIMEOUT":
        route = start["route"]
        assert route["protocol"] == (variant if variant in ("cast", "dlna") else "airplay")
        assert route.get("airplay1", False) is (variant == "airplay1")
        assert route.get("airplay1_hls", False) is (variant == "airplay1")
    emit(**identity, seq=2, event="error", code=code,
         detail="http://127.0.0.1:45678/private-test-token")
elif mode == "no-get":
    emit(**identity, seq=2, event="state", state="playing", detail="live")
else:
    emit(**identity, seq=2, event="pairing_required")
    pair = command("pair_reply")
    assert pair["pin"] == "1234" and all(pair[k] == v for k, v in identity.items())
    if success:
        emit(**identity, seq=3, event="transport", phase="requested", port=45678)
        emit(**identity, seq=4, event="transport", phase="sending", port=45678,
             encoder="libx264" if mode == "success" else "libx264/private-test-token")
        emit(**identity, seq=5, event="state", state="playing", detail="live")
sys.stdin.read()
