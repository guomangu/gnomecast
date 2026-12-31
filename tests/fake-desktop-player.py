#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
import json
import os
import sys
import time
from pathlib import Path


def emit(**fields):
    print(json.dumps(dict(v=1, **fields)), flush=True)


def record(action):
    with open("/tmp/actions", "a") as out:
        print(action, file=out)


protocol = os.getenv("PROTOCOL", "airplay")
locations = {"cast": "192.0.2.1:8009", "airplay": "192.0.2.1:7000",
             "dlna": "http://192.0.2.1:8000/description.xml"}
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
             interface="test0", protocol=protocol, audio_only=False, location=locations[protocol]))
    elif req["op"] == "start":
        node = 73 if os.getenv("VIRTUAL") else 42
        audio = not os.getenv("MUTE_AUDIO")
        economy = bool(os.getenv("TEST_ECONOMY"))
        software = bool(os.getenv("TEST_SOFTWARE"))
        assert req["source"].get("software") is software
        assert req["source"].get("economy") is economy
        assert req["source"].get("audio") is audio
        assert desktop and req["source"] == dict(kind="desktop", node=node, audio=audio, economy=economy,
                                                software=software,
                                                window=os.getenv("WINDOW_MODE") in ("fit", "fill"),
                                                fill=os.getenv("WINDOW_MODE") == "fill")
        assert req["route"]["protocol"] == protocol
        assert req["route"]["device"] == "synthetic"
        session = dict(session=req["session"], generation=req["generation"])
        emit(event="state", state="connecting", seq=1, **session)
        for seq, phase in enumerate(("listening", "playing", "requested", "sending"), 2):
            record(phase)
            if phase == "playing":
                emit(event="state", state="playing", detail="live", seq=seq, **session)
            else:
                extra = {}
                if phase == "sending":
                    extra["encoder"] = os.environ["TEST_ENCODER"]
                    Path("/tmp/sending-issued").touch()
                emit(event="transport", port=45678, phase=phase, seq=seq,
                     url="http://192.0.2.1:45678/test-secret", token="test-secret", **extra, **session)
            # Advance only after the mapped GTK label actually showed this phase.
            until = time.monotonic() + 5
            while not Path("/tmp/seen-" + phase).exists():
                if time.monotonic() >= until:
                    sys.exit("GTK did not confirm " + phase)
                time.sleep(0.05)
        Path("/tmp/playing").touch()
if desktop:
    record("eof")
