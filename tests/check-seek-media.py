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
assert 18 <= video <= 45 and all(c > 80 for c in colors[video + 2:-2]), colors

video_packets = [p for p in packets if p["codec_type"] == "video" and "dts_time" in p]
first_dts = float(video_packets[0]["dts_time"])
keys = [float(p["dts_time"]) - first_dts for p in video_packets if "K" in p["flags"]]
assert any(abs(t - video / 10) <= .2 for t in keys), (video, keys)

pcm = array("h", decode("-vn", "-ac", "1", "-ar", "48000", "-f", "s16le"))
tones = []
for start in range(0, len(pcm) - 4799, 4800):
    block = pcm[start:start + 4800]
    tones.append(sum(a < 0 <= b for a, b in zip(block, block[1:])))
assert all(40 <= n <= 48 for n in tones[6:15]), tones
audio = next(i for i, n in enumerate(tones) if i > 12 and 84 <= n <= 92)
assert abs(video - audio) <= 3 and all(84 <= n <= 92 for n in tones[audio + 2:-3]), tones
print(f"PASS jump in received video at {video / 10}s, audio at {audio / 10}s, continuous DTS")
