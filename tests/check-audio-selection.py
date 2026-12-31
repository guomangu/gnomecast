# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify the soundtrack reaching two loopback receivers, including after remux."""
import argparse
from array import array
import http.client
import json
import os
from pathlib import Path
import runpy
import select
import subprocess as sp
import tempfile
from urllib.parse import urlsplit

HERE = Path(__file__).resolve().parent
DLNA = runpy.run_path(str(HERE / "test-dlna.py"))["DLNA"]
legacy = runpy.run_path(str(HERE / "airplay-loop.py"))


def assert_frequency(data, expected, path):
    path.write_bytes(data)
    probe = sp.check_output(["ffprobe", "-v", "error", "-show_entries",
                             "stream=codec_type", "-of", "json", path], timeout=10)
    tracks = [s["codec_type"] for s in json.loads(probe)["streams"]]
    assert tracks.count("audio") == 1 and "video" in tracks, tracks
    pcm = sp.check_output(["ffmpeg", "-v", "error", "-xerror", "-nostdin", "-i", path,
                           "-ss", "1", "-t", "1", "-ac", "1", "-ar", "48000",
                           "-f", "s16le", "-"], timeout=12)
    samples = array("h", pcm)
    assert len(samples) == 48000 and max(samples) > 100
    crossings = sum(a < 0 <= b for a, b in zip(samples, samples[1:]))
    assert abs(crossings - expected) <= 3, (expected, crossings)


def check_subtitle_timing(path, offset):
    # The synthetic source is entirely black. Check both cue transitions on
    # the decoded timeline without relying on a particular font rasterizer.
    pixels = sp.check_output(["ffmpeg", "-v", "error", "-xerror", "-nostdin",
        "-i", path, "-an", "-vf", "fps=20,scale=320:180", "-pix_fmt", "gray",
        "-f", "rawvideo", "-"], timeout=20)
    size = 320 * 180
    assert len(pixels) >= size * 78 and len(pixels) % size == 0
    visible = [max(pixels[i:i+size]) > 50 for i in range(0, len(pixels), size)]
    changes = [i / 20 for i in range(1, len(visible)) if visible[i] != visible[i-1]]
    expected = [t + offset / 1000 for t in (.5, 2, 2.5, 3.75) if t + offset / 1000 < 3.94]
    assert not visible[0] and len(changes) >= len(expected), (changes, expected)
    assert all(abs(a - b) <= .11 for a, b in zip(changes, expected)), (changes, expected)
    assert not any(t < 3.94 for t in changes[len(expected):]), changes


def check_subtitles(helper, mkv, temp):
    ff = ["ffmpeg", "-v", "error", "-nostdin"]
    blank = temp / "fond uni.mkv"
    sp.run(ff + ["-f", "lavfi", "-i", "color=black:s=640x360:r=30:d=4", "-i", mkv,
        "-map", "0:v", "-map", "1:a", "-map", "1:s:0", "-c", "copy",
        "-c:v", "ffv1", blank], check=True, timeout=20)
    for ext, offset in (("embedded", 0), ("srt", 200), ("vtt", -200), ("ass", 0), ("ssa", 0)):
        option = dict(burn=True, offset_ms=offset)
        if ext == "embedded":
            option["track"] = 1
        else:
            external = temp / ("légende d'essai, 1." + ext)
            if ext == "ssa":
                external.write_text("""[Script Info]
ScriptType: v4.00
PlayResX: 640
PlayResY: 360
[V4 Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, TertiaryColour, BackColour, Bold, Italic, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, AlphaLevel, Encoding
Style: Default,Arial,24,16777215,16777215,0,0,0,0,1,1,0,2,10,10,10,0,1
[Events]
Format: Marked, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: Marked=0,0:00:00.50,0:00:02.00,Default,,0,0,0,,Écran de contrôle — été
Dialogue: Marked=0,0:00:02.50,0:00:03.75,Default,,0,0,0,,اختبار العرض
""", encoding="utf-8")
            else:
                sp.run(ff + ["-i", mkv.with_name("légendes.srt"), "-f",
                              "webvtt" if ext == "vtt" else ext, external],
                       check=True, timeout=10)
            option["path"] = str(external)
        exercise(helper, blank, temp, False, 2, option)


def exercise(helper, media, temp, air, track, subtitle=None):
    case = DLNA()
    device = legacy["receiver"](case) if air else case.renderer()
    start = json.loads((HERE.parent / "protocol/v1/start.jsonl").read_text())
    start["source"].update(path=str(media), audio_track=track)
    if subtitle:
        start["source"]["subtitle"] = subtitle
    addr = f"127.0.0.1:{device.server_port}"
    if air:
        start["route"].update(protocol="airplay", device="02:00:00:00:00:01",
                              location=addr, airplay1=True, airplay1_hls=True)
    else:
        start["route"]["location"] = f"http://{addr}/description.xml"
    proc = sp.Popen([helper, "--ipc"], stdin=sp.PIPE, stdout=sp.PIPE, bufsize=0,
                    env=dict(os.environ, TMPDIR=str(temp)))

    def receive():
        assert select.select([proc.stdout], [], [], 18)[0], "no IPC event"
        return json.loads(proc.stdout.readline(262145))

    def send(request):
        proc.stdin.write(json.dumps(request).encode() + b"\n")
        reply = receive()
        assert reply.get("ok") and reply["reply"] == request["id"], reply

    try:
        send(dict(op="hello", v=1, id="1", features=["files"]))
        send(start)
        assert receive()["state"] == "connecting"
        assert receive()["state"] == "preparing"
        event = receive()
        if event.get("state") == "connecting":
            event = receive()
        if track == 3:
            assert event.get("code") == "AUDIO_TRACK_UNAVAILABLE", event
            assert receive()["event"] == "ended" and device.actions.empty()
        else:
            assert event.get("state") == "playing", event
            method, uri = device.actions.get(timeout=5)
            if air:
                assert method == "Play"
            else:
                assert method == "SetAVTransportURI" and device.actions.get(timeout=5)[0] == "Play"
            source = urlsplit(uri)
            assert source.scheme == "http" and source.hostname == "127.0.0.1"
            conn = http.client.HTTPConnection(source.hostname, source.port, timeout=8)
            try:
                conn.request("GET", source.path + ("?" + source.query if source.query else ""))
                response = conn.getresponse()
                assert response.status == 200
                data = response.read(16 * 1024 * 1024)
            finally:
                conn.close()
            send(dict(op="stop", id="8", v=1, generation=1, session="s1"))
            assert receive()["event"] == "ended"
            assert device.actions.get(timeout=5)[0] == "Stop"
            assert_frequency(data, 440 if track == 1 else 660, temp / "received.mp4")
            if subtitle:
                check_subtitle_timing(temp / "received.mp4", subtitle["offset_ms"])
        proc.stdin.close()
        assert proc.wait(timeout=5) == 0
        print("PASS", start["route"]["protocol"], media.suffix, track, Path(subtitle.get("path", "")).suffix or "embedded" if subtitle else "")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        proc.stdin.close()
        proc.stdout.close()
        case.doCleanups()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("helper", type=Path)
    parser.add_argument("fixtures", type=Path)
    parser.add_argument("--subtitles", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        temp = Path(work)
        mkv = args.fixtures.resolve() / "deux pistes.mkv"
        if args.subtitles:
            check_subtitles(args.helper.resolve(), mkv, temp)
            raise SystemExit(0)
        mp4 = temp / "deux pistes.mp4"
        sp.run(["ffmpeg", "-nostdin", "-v", "error", "-i", mkv, "-map", "0:v:0",
                "-map", "0:a", "-c", "copy", mp4], check=True, timeout=15)
        for air in (False, True):
            for media in (mkv, mp4):
                for track in (1, 2, 3):
                    exercise(args.helper.resolve(), media, temp, air, track)
