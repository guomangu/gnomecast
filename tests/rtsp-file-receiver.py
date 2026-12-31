#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Receive a finite synthetic WFD stream on the isolated test loopback."""
import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst

Gst.init(None)
pipeline = Gst.parse_launch(
    "rtspsrc name=receiver location=rtsp://127.0.0.1:7236/wfd1.0 "
    "protocols=udp latency=200 ! rtpmp2tdepay ! filesink location=/out/file.ts"
)
buffers = []


def manager_ready(source, manager):
    manager.connect("new-jitterbuffer", lambda _rtp, buf, *_: buffers.append(buf))


pipeline.get_by_name("receiver").connect("new-manager", manager_ready)
try:
    if pipeline.set_state(Gst.State.PLAYING) == Gst.StateChangeReturn.FAILURE:
        raise SystemExit("Could not start the RTSP receiver")
    event = pipeline.get_bus().timed_pop_filtered(
        17 * Gst.SECOND, Gst.MessageType.ERROR | Gst.MessageType.EOS
    )
    if not event:
        raise SystemExit("RTSP did not reach EOS")
    if event.type == Gst.MessageType.ERROR:
        raise SystemExit(str(event.parse_error()))
    print("RTSP receiver reached EOS")
    if not buffers:
        raise SystemExit("No RTP jitter buffer to inspect")
    for buf in buffers:
        stats = buf.get_property("stats")
        print(stats.to_string())
        if stats.get_value("num-lost") or stats.get_value("num-late"):
            raise SystemExit("Missing or late RTP packets")
finally:
    # Setting NULL traverses PAUSED. Do not send a new PAUSE to the
    # already closed sender after consuming the final bus message.
    pipeline.get_by_name("receiver").connect("before-send", lambda *_: False)
    pipeline.set_state(Gst.State.NULL)
