#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Measure an isolated WFD pattern stream from receiver startup to decoded A/V."""
import json
import os
import time
import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst

Gst.init(None)
pipeline = Gst.parse_launch(
    "rtspsrc name=receiver location=rtsp://127.0.0.1:7236/wfd1.0 "
    "protocols=udp latency=150 ! rtpmp2tdepay ! tee name=raw "
    "raw. ! queue ! filesink location=/out/pattern.ts sync=false async=false "
    "raw. ! queue ! tsdemux name=demux "
)
clocks = {}
jitter = []
decoded = {"audio": 0, "video": 0}
branches = {}
resume = os.environ.get("GND_RTSP_RESUME") == "1"


def sample(sink, buffer, pad, kind, stream):
    if branches.get(kind) != stream:
        return
    if buffer.get_size() and not buffer.has_flags(Gst.BufferFlags.CORRUPTED):
        clocks.setdefault(kind, time.monotonic_ns())
        decoded[kind] += 1


def add_stream(demux, pad):
    # A new PMT can replace an earlier audio PID. Attach an independent
    # decoder to each new pad instead of relying on one-shot delayed links.
    stream = pad.get_name()
    kind = stream.split("_", 1)[0]
    if kind not in decoded:
        return
    branches[kind] = stream
    print("RTSP_PAD", stream, flush=True)
    parser = ("h264parse name=parser ! video/x-h264,alignment=au"
              if kind == "video" else "aacparse")
    branch = Gst.parse_bin_from_description(
        f"queue ! {parser} ! decodebin ! {kind}/x-raw ! "
        "fakesink name=output signal-handoffs=true sync=false async=false", True)
    branch.get_by_name("output").connect("handoff", sample, kind, stream)
    if kind == "video":
        branch.get_by_name("parser").get_static_pad("src").add_probe(
            Gst.PadProbeType.BUFFER, access_unit)
    pipeline.add(branch)
    if pad.link(branch.get_static_pad("sink")) != Gst.PadLinkReturn.OK:
        raise RuntimeError("Failed to link stream")
    branch.sync_state_with_parent()


def access_unit(pad, info):
    buffer = info.get_buffer()
    if buffer and buffer.get_size():
        now = time.monotonic_ns()
        clocks.setdefault("h264", now)
        if not buffer.has_flags(Gst.BufferFlags.DELTA_UNIT):
            clocks.setdefault("keyframe", now)
            return Gst.PadProbeReturn.OK
    return Gst.PadProbeReturn.OK


def manager_ready(source, manager):
    manager.connect("new-jitterbuffer", lambda _rtp, buf, *_: jitter.append(buf))


def arrival(pad, info):
    clocks.setdefault("transport", time.monotonic_ns())
    return Gst.PadProbeReturn.OK


pipeline.get_by_name("demux").connect("pad-added", add_stream)
pipeline.get_by_name("raw").get_static_pad("sink").add_probe(Gst.PadProbeType.BUFFER, arrival)
pipeline.get_by_name("receiver").connect("new-manager", manager_ready)
def play(seconds, label):
    decoded.update(audio=0, video=0)
    clocks.clear()
    start = time.monotonic_ns()
    if pipeline.set_state(Gst.State.PLAYING) == Gst.StateChangeReturn.FAILURE:
        raise SystemExit("RTSP start failed")
    event = pipeline.get_bus().timed_pop_filtered(
        seconds * Gst.SECOND, Gst.MessageType.ERROR | Gst.MessageType.EOS)
    if event:
        raise SystemExit(str(event.parse_error()) if event.type == Gst.MessageType.ERROR
                         else "Unexpected end of live stream")
    if not jitter or set(clocks) != {"audio", "video", "transport", "h264", "keyframe"}:
        raise SystemExit(f"Incomplete live stream: {list(clocks)}")
    result = {name + "_ms": round((t - start) / 1e6) for name, t in clocks.items()}
    for key in ("num-pushed", "num-lost", "num-late"):
        result[key] = sum(b.get_property("stats").get_value(key) for b in jitter)
    result.update(decoded)
    print(label, json.dumps(result, sort_keys=True), flush=True)
    if min(decoded.values()) < 30:
        raise SystemExit("Insufficient new decoded frames")
    if result["num-lost"] or result["num-late"] or not result["num-pushed"]:
        raise SystemExit("Incomplete RTP delivery")


try:
    play(9, "RTSP_START")
    if resume:
        pipeline.set_state(Gst.State.PAUSED)
        if pipeline.get_state(2 * Gst.SECOND)[1] != Gst.State.PAUSED:
            raise SystemExit("RTSP pause failed")
        time.sleep(.8)
        play(5, "RTSP_RESUME")
finally:
    pipeline.set_state(Gst.State.NULL)
