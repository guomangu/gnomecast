#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Thirty DLNA sessions in one persistent helper, using Linux procfs."""
import argparse
import http.client
import json
from pathlib import Path
import runpy
import select
import socket
import subprocess
import tempfile
import unittest
from urllib.parse import urlsplit

HERE = Path(__file__).resolve().parent
EXAMPLES = HERE.parent / "protocol/v1"
renderer_factory = runpy.run_path(str(HERE / "test-dlna.py"))["DLNA"].renderer


def snapshot(pid):
    root = Path("/proc") / str(pid)
    descriptors = []
    for path in (root / "fd").iterdir():
        try:
            descriptors.append(str(path.readlink()))
        except FileNotFoundError:
            continue
    children = []
    threads = list((root / "task").iterdir())
    for thread in threads:
        try:
            children.extend((thread / "children").read_text().split())
        except FileNotFoundError:
            continue
    return len(descriptors), len(threads), len(children), sum(
        item.startswith("socket:") for item in descriptors)


class Reuse(unittest.TestCase):
    def test_reuse(self):
        device = renderer_factory(self)
        with tempfile.TemporaryDirectory() as tmp:
            media = Path(tmp) / "confidentiel test.mp4"
            media.write_bytes(b"\x00\x00\x00\x18ftypisom" + bytes(range(256)) * 32)
            with tempfile.TemporaryFile() as log, subprocess.Popen(
                [binary, "--ipc"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                stderr=log, bufsize=0
            ) as proc:
                try:
                    self.exercise(proc, device, media)
                    proc.stdin.close()
                    self.assertEqual(proc.wait(timeout=5), 0)
                    log.seek(0)
                    diagnostics = log.read()
                    self.assertFalse(str(media).encode() in diagnostics)
                    self.assertFalse(any(t.encode() in diagnostics for t in self.tokens))
                finally:
                    if proc.poll() is None:
                        proc.kill()

    def exercise(self, proc, device, media):
        def receive():
            self.assertTrue(select.select([proc.stdout], [], [], 8)[0], "IPC timeout")
            return json.loads(proc.stdout.readline(262145))

        def send(**request):
            proc.stdin.write(json.dumps({"v": 1, **request}).encode() + b"\n")
            reply = receive()
            self.assertEqual(reply["reply"], request["id"])
            self.assertTrue(reply["ok"])

        send(id="hello", op="hello")
        start = json.loads((EXAMPLES / "start.jsonl").read_text())
        start["route"]["location"] = f"http://127.0.0.1:{device.server_port}/description.xml"
        start["source"]["path"] = str(media)
        self.tokens = set()
        samples = []
        for generation in range(1, 31):
            send(**dict(start, id=f"start-{generation}", generation=generation))
            method, uri = device.actions.get(timeout=8)
            self.assertEqual(method, "SetAVTransportURI")
            self.assertEqual(device.actions.get(timeout=5)[0], "Play")
            source = urlsplit(uri)
            self.assertEqual(source.hostname, "127.0.0.1")
            self.assertTrue(source.path not in self.tokens, "reused path")
            self.tokens.add(source.path)
            client = http.client.HTTPConnection("127.0.0.1", source.port, timeout=3)
            try:
                client.request("GET", source.path, headers={"Range": "bytes=0-31"})
                response = client.getresponse()
                self.assertEqual(response.status, 206)
                self.assertEqual(response.read(), media.read_bytes()[:32])
            finally:
                client.close()
            for expected in ("connecting", "playing"):
                event = receive()
                self.assertEqual((event["state"], event["generation"]), (expected, generation))
            send(id=f"end-{generation}", op="stop" if generation % 2 else "cancel",
                 session="s1", generation=generation)
            ended = receive()
            self.assertEqual((ended["event"], ended["generation"]), ("ended", generation))
            self.assertEqual(device.actions.get(timeout=5)[0], "Stop")
            with self.assertRaises(ConnectionRefusedError):
                with socket.create_connection(("127.0.0.1", source.port), timeout=1):
                    self.fail("media port still open")
            samples.append(snapshot(proc.pid))
            self.assertEqual(samples[-1][2:], (0, 0), "remaining child or socket")
        fds, threads, _, _ = zip(*samples)
        print(f"30 sessions, idle fds {min(fds)}–{max(fds)}, threads {min(threads)}–{max(threads)}")
        self.assertLessEqual(max(fds[5:]), max(fds[:5]) + 1)
        self.assertLessEqual(max(threads[5:]), max(threads[:5]) + 8)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("binary")
    binary = parser.parse_args().binary
    unittest.main(argv=[__file__])
