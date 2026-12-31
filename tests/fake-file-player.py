#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Private synthetic receiver for the isolated GTK test. No transport sockets."""
import json
import sys
import time
from pathlib import Path


def emit(**fields):
    print(json.dumps(dict(v=1, **fields)), flush=True)


paired = False
starts = 0
control = 0
for line in sys.stdin:
    request = json.loads(line)
    op = request["op"]
    with open("/out/actions", "a", encoding="utf-8") as output:
        print(op, file=output)
    emit(reply=request["id"], ok=True)
    if op == "discover":
        emit(event="device_added", route=dict(device="synthetic", name="Salon",
             interface="test0", protocol="airplay", audio_only=False, location="192.0.2.1:7000"))
    elif op == "start":
        starts += 1
        expected = "b" if starts == 3 else "a"
        source = dict(kind="file", path=f"/tmp/queue/{expected}.mp4")
        if starts == 3:
            source["audio_track"] = 2
        assert request["source"] == source, request["source"]
        session = dict(session=request["session"], generation=request["generation"])
        emit(event="state", state="connecting", seq=1, **session)
        emit(event="ended", session="stale", generation=request["generation"], seq=999)
        if not paired:
            emit(event="pairing_required", seq=2, **session)
        else:
            emit(event="state", state="playing", seq=2, **session)
            emit(event="ended", seq=3, completed=True, **session)
    elif op == "pair_reply":
        assert request["pin"] == "1234"
        paired = True
        emit(event="state", state="playing", seq=3, **session)
    elif op in ("pause", "resume"):
        assert op == ("pause", "pause", "resume", "pause")[control]
        assert all(request[k] == v for k, v in session.items())
        Path(f"/tmp/accepted-{control}").touch()
        if control == 3:
            # Leave the last pause unconfirmed until the priority stop.
            continue
        deadline = time.monotonic() + 4
        while not Path(f"/tmp/observed-{control}").exists():
            if time.monotonic() >= deadline:
                sys.exit("Missing pending command feedback")
            time.sleep(0.02)
        if control == 0:
            emit(event="control_failed", seq=4, **session)
        else:
            emit(event="state", state="paused" if op == "pause" else "playing",
                 seq=4 + control, **session)
        control += 1
    elif op == "stop":
        assert control == 3 and all(request[k] == v for k, v in session.items())
        emit(event="state", state="paused", seq=7, **session)
        emit(event="ended", seq=8, completed=True, **session)
    elif op == "forget":
        paired = False
