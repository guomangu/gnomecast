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

pixels = decode("-an", "-vf", "fps=10,scale=1:1", "-pix_fmt", "rgb24", "-f", "rawvideo")
colors = [r - b for r, _, b in zip(pixels[::3], pixels[1::3], pixels[2::3])]
assert all(c < -80 for c in colors[6:15]), colors
video = next(i for i, c in enumerate(colors) if c > 80)
assert 18 <= video <= 45, colors
reverse = sys.argv[2:] == ["reverse"]
transitions = [video]
if reverse:
    for sign in (-1, 1):
        transitions.append(next(i for i, c in enumerate(colors)
                                if i > transitions[-1] + 6 and sign * c > 80))

video_packets = [p for p in packets if p["codec_type"] == "video" and "dts_time" in p]
first_dts = float(video_packets[0]["dts_time"])
keys = [float(p["dts_time"]) - first_dts for p in video_packets if "K" in p["flags"]]
for index, start in enumerate(transitions):
    end = transitions[index + 1] if index + 1 < len(transitions) else len(colors)
    assert end - start > 7
    sign = 1 if index % 2 == 0 else -1
    assert all(sign * c > 80 for c in colors[start + 2:end - 2]), colors
    assert any(abs(t - start / 10) <= .2 for t in keys), (start, keys)

pcm = array("h", decode("-vn", "-ac", "1", "-ar", "48000", "-f", "s16le"))
tones = []
for start in range(0, len(pcm) - 4799, 4800):
    block = pcm[start:start + 4800]
    tones.append(sum(a < 0 <= b for a, b in zip(block, block[1:])))
assert all(40 <= n <= 48 for n in tones[6:15]), tones
for index, start in enumerate(transitions):
    end = transitions[index + 1] if index + 1 < len(transitions) else len(tones)
    target = 88 if index % 2 == 0 else 44
    audio = next(i for i, n in enumerate(tones) if i >= start - 4 and abs(n - target) <= 4)
    assert abs(start - audio) <= 3 and end - audio >= 6, tones
    assert all(abs(n - target) <= 4 for n in tones[audio + 2:end - 3]), tones
    print(f"PASS jump in received video at {start / 10}s, audio at {audio / 10}s, continuous DTS")
