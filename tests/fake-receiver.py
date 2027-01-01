#!/usr/bin/env python3
"""Minimal fake --ipc-receiver helper for C unit tests."""
import json
import sys

def emit(obj):
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()

for raw in sys.stdin:
    line = raw.strip()
    if not line:
        continue
    req = json.loads(line)
    op = req.get("op")
    rid = req.get("id", "")
    if op == "hello":
        emit({"v": 1, "reply": rid, "ok": True, "features": ["receiver", "relay"]})
    elif op == "start_receiver":
        port = req.get("port") or 7000
        emit({
            "v": 1, "reply": rid, "ok": True,
            "name": req.get("name", "Gnomecast"),
            "interface": req.get("interface", "lo"),
            "ip": "127.0.0.1", "port": port,
            "cast_port": 8009, "miracast_port": 7236, "mice_port": 7250,
            "web_url": f"http://127.0.0.1:{port}/",
            "protocols": ["airplay", "dlna", "cast", "miracast", "web"],
        })
        emit({
            "v": 1, "event": "receiver_ready",
            "name": req.get("name", "Gnomecast"),
            "interface": req.get("interface", "lo"),
            "ip": "127.0.0.1", "port": port,
            "cast_port": 8009, "miracast_port": 7236, "mice_port": 7250,
            "web_url": f"http://127.0.0.1:{port}/",
            "protocols": ["airplay", "dlna", "cast", "miracast", "web"],
        })
        emit({
            "v": 1, "event": "receiver_log",
            "protocol": "airplay",
            "message": "Lecture AirPlay depuis 192.168.1.99",
        })
        emit({
            "v": 1, "event": "incoming_stream",
            "stream_id": "s-air-1",
            "protocol": "airplay",
            "kind": "url",
            "title": "iPhone Video.mp4",
            "sender": "192.168.1.99",
            "media_url": f"http://127.0.0.1:{port}/relay/stream/s-air-1",
            "content_type": "video/mp4",
            "live": False,
        })
    elif op == "relay_start":
        relay_id = req.get("relay_id", "rel-1")
        stream_id = req.get("stream_id", "s-air-1")
        emit({"v": 1, "reply": rid, "ok": True, "relay_id": relay_id})
        route = req.get("route", {})
        emit({
            "v": 1, "event": "relay_state",
            "relay_id": relay_id,
            "stream_id": stream_id,
            "state": "relaying",
            "target_name": route.get("name", "Android TV"),
            "protocol": route.get("protocol", "cast"),
            "detail": "iPhone Video.mp4",
        })
    elif op == "relay_stop":
        emit({"v": 1, "reply": rid, "ok": True})
        emit({"v": 1, "event": "relay_state", "relay_id": req.get("relay_id", ""), "stream_id": "", "state": "idle", "target_name": "", "protocol": "", "detail": ""})
    elif op == "stop_receiver":
        emit({"v": 1, "reply": rid, "ok": True})
    else:
        emit({"v": 1, "reply": rid, "ok": False, "error": "UNKNOWN_OP"})
