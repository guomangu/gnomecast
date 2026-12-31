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


def exercise(helper, media, temp, air, track):
    case = DLNA()
    device = legacy["receiver"](case) if air else case.renderer()
    start = json.loads((HERE.parent / "protocol/v1/start.jsonl").read_text())
    start["source"].update(path=str(media), audio_track=track)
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
        proc.stdin.close()
        assert proc.wait(timeout=5) == 0
        print("PASS", start["route"]["protocol"], media.suffix, track)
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
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        temp = Path(work)
        mkv = args.fixtures.resolve() / "deux pistes.mkv"
        mp4 = temp / "deux pistes.mp4"
        sp.run(["ffmpeg", "-nostdin", "-v", "error", "-i", mkv, "-map", "0:v:0",
                "-map", "0:a", "-c", "copy", mp4], check=True, timeout=15)
        for air in (False, True):
            for media in (mkv, mp4):
                for track in (1, 2, 3):
                    exercise(args.helper.resolve(), media, temp, air, track)
