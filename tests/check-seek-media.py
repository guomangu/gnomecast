# SPDX-License-Identifier: GPL-3.0-or-later
"""Confirm a 2.5s -> 8s jump in the received A/V, independently of GTK."""
from array import array
import json
import subprocess
import sys

source = sys.argv[1]


def decode(*args):
    return subprocess.check_output(["ffmpeg", "-v", "error", "-nostdin", "-xerror",
                                   "-i", source, *args, "-"], timeout=30)


packets = json.loads(subprocess.check_output([
    "ffprobe", "-v", "error", "-show_packets",
    "-show_entries", "packet=codec_type,dts_time,flags", "-of", "json", source
], timeout=20))["packets"]
for kind in ("audio", "video"):
    times = [float(p["dts_time"]) for p in packets if p["codec_type"] == kind and "dts_time" in p]
    assert len(times) >= 90, kind
    gaps = [b - a for a, b in zip(times, times[1:])]
    assert min(gaps) >= 0 and max(gaps) < .5, (kind, min(gaps), max(gaps))

frames = json.loads(subprocess.check_output([
    "ffprobe", "-v", "error", "-show_frames",
    "-show_entries", "frame=media_type,pts_time,key_frame,nb_samples", "-of", "json", source
], timeout=30))["frames"]
images = [f for f in frames if f["media_type"] == "video"]
sound = [f for f in frames if f["media_type"] == "audio"]
pixels = decode("-an", "-vf", "scale=1:1", "-fps_mode", "passthrough", "-pix_fmt", "rgb24", "-f", "rawvideo")
colors = [r - b for r, _, b in zip(pixels[::3], pixels[1::3], pixels[2::3])]
assert len(colors) == len(images)
assert all(c < -80 for c in colors[18:45]), colors
video = next(i for i, c in enumerate(colors) if c > 80)
assert 54 <= video <= 135, colors
reverse = sys.argv[2:] == ["reverse"]
transitions = [video]
if reverse:
    for sign in (-1, 1):
        transitions.append(next(i for i, c in enumerate(colors)
                                if i > transitions[-1] + 18 and sign * c > 80))

pcm = array("h", decode("-vn", "-ac", "1", "-ar", "48000", "-f", "s16le"))
tones = []
offset = 0
for frame in sound:
    size = int(frame["nb_samples"])
    block = pcm[offset:offset + size]
    offset += size
    hz = sum(a < 0 <= b for a, b in zip(block, block[1:])) * 48000 / size
    tones.append((float(frame["pts_time"]), hz))
assert offset == len(pcm)
assert all(abs(hz - 440) < 60 for _, hz in tones[25:65]), tones[:65]
for index, start in enumerate(transitions):
    end = transitions[index + 1] if index + 1 < len(transitions) else len(colors)
    assert end - start > 21
    sign = 1 if index % 2 == 0 else -1
    assert all(sign * c > 80 for c in colors[start + 2:end - 2]), colors
    assert any(f["key_frame"] for f in images[start - 2:start + 3]), start
    target = 880 if index % 2 == 0 else 440
    stamp = float(images[start]["pts_time"])
    until = float(images[end - 1]["pts_time"])
    audio = next(t for t, hz in tones if t > stamp - .4 and abs(hz - target) < 60)
    print(f"Jump {index + 1}: video {stamp:.3f}s, audio {audio:.3f}s, delta {(stamp-audio)*1000:.0f} ms")
    assert abs(stamp - audio) < .25
    stable = [hz for t, hz in tones if stamp + .25 <= t < until - .25]
    assert stable and all(abs(hz - target) < 60 for hz in stable), stable
print("PASS decoded jumps with keyframes and continuous DTS")
