#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Measure independent H.264 encoders on the same synthetic BGRA frames."""
import argparse
import csv
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile

FF = ["ffmpeg", "-nostdin", "-v", "error"]
ENCODERS = ("h264_vaapi", "libx264", "libopenh264", "vah264enc", "x264enc", "openh264enc")


def command(encoder, width, height, device):
    if encoder in ENCODERS[:3]:
        va = encoder == "h264_vaapi"
        options = ["-vaapi_device", device] if va else []
        return FF + options + [
            "-f", "rawvideo", "-pix_fmt", "bgra", "-s", f"{width}x{height}",
            "-framerate", "30", "-i", "frames.raw", "-vf",
            "format=nv12,hwupload" if va else "format=yuv420p",
            "-c:v", encoder, "-b:v", "5M", "-g", "30", "-f", "h264", "out.h264"]
    bitrate = 5000000 if encoder == "openh264enc" else 5000
    return ["gst-launch-1.0", "-q", "filesrc", "location=frames.raw", "!",
            "rawvideoparse", "format=bgra", f"width={width}", f"height={height}",
            "framerate=30/1", "!", "videoconvert", "!", encoder, f"bitrate={bitrate}",
            "!", "h264parse", "!", "video/x-h264,stream-format=byte-stream",
            "!", "filesink", "location=out.h264"]


def measure(folder, command_line, width, height, count):
    output = folder / "out.h264"
    output.unlink(missing_ok=True)
    # timeout owns only the encoder, not the verifier or the temporary directory.
    sp.run(["/usr/bin/time", "-o", "usage", "-f", "%e %U %S %M",
            "timeout", "-k", "2", "60", *command_line], cwd=folder, check=True)
    elapsed, user, system, rss = map(float, (folder / "usage").read_text().split())
    stream = json.loads(sp.check_output([
        "ffprobe", "-v", "error", "-count_frames", "-show_entries",
        "stream=codec_name,width,height,nb_read_frames", "-of", "json", str(output)
    ], timeout=60))["streams"]
    if len(stream) != 1 or stream[0] != dict(codec_name="h264", width=width,
                                              height=height, nb_read_frames=str(count)):
        raise ValueError(f"unexpected decoded stream: {stream}")
    sp.run(FF + ["-xerror", "-i", str(output), "-f", "null", "-"], check=True, timeout=60)
    return [elapsed, round(user + system, 2), round(rss / 1024, 1), output.stat().st_size]


def main():
    os.environ["LC_ALL"] = "C"
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--uhd", action="store_true", help="3840x2160 instead of 1920x1080")
    parser.add_argument("--device", default="/dev/dri/renderD128")
    parser.add_argument("--require", choices=ENCODERS, action="append", default=[])
    args = parser.parse_args()
    w, h, n = (3840, 2160, 15) if args.uhd else (1920, 1080, 60)
    rows = csv.writer(sys.stdout, lineterminator="\n")
    rows.writerow(["encoder", "width", "height", "frames", "result", "elapsed_s",
                   "cpu_s", "max_rss_mib", "bytes"])
    passed = set()
    with tempfile.TemporaryDirectory(prefix="gnd-bgra-") as tmp:
        folder = Path(tmp)
        size = w * h * 4 * n
        if shutil.disk_usage(tmp).free < size + 128 * 1024**2:
            raise SystemExit("Not enough temporary space for the synthetic fixture")
        sp.run(FF + ["-f", "lavfi", "-i", f"testsrc2=size={w}x{h}:rate=30",
                     "-frames:v", str(n), "-pix_fmt", "bgra", "-f", "rawvideo",
                     "frames.raw"], cwd=tmp, check=True, timeout=60)
        if (folder / "frames.raw").stat().st_size != size:
            raise SystemExit("Incomplete synthetic fixture")
        for encoder in ENCODERS:
            try:
                stats = measure(folder, command(encoder, w, h, os.path.abspath(args.device)), w, h, n)
            except (sp.SubprocessError, OSError, ValueError, KeyError) as error:
                print(encoder, error, file=sys.stderr)
                rows.writerow([encoder, w, h, n, "failed", "", "", "", ""])
            else:
                passed.add(encoder)
                rows.writerow([encoder, w, h, n, "ok", *stats])
    return int(not passed or not passed.issuperset(args.require))


if __name__ == "__main__":
    sys.exit(main())
