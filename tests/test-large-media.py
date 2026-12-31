"""Exercise 64-bit byte ranges and verify teardown of repeated helper processes."""
import argparse
import http.client
import http.server
from pathlib import Path
import queue
import runpy
import subprocess
import tempfile
import threading
import unittest
from urllib.parse import urlsplit

fixture = runpy.run_path(str(Path(__file__).with_name("test-dlna.py")))
Renderer = fixture["Renderer"]


class QuietRenderer(Renderer):
    def log_message(self, *args):
        pass


class LargeMedia(unittest.TestCase):
    def test_range_after_four_gib(self):
        device = http.server.ThreadingHTTPServer(("127.0.0.1", 0), QuietRenderer)
        device.actions = queue.Queue()
        device.probed = threading.Event()
        device.description = fixture["DESCRIPTION"]
        device.transport = b"PLAYING"
        self.addCleanup(device.server_close)
        threading.Thread(target=device.serve_forever, daemon=True).start()
        self.addCleanup(device.shutdown)
        url = f"http://127.0.0.1:{device.server_port}/description.xml"
        with tempfile.TemporaryDirectory() as root:
            media = Path(root) / "mire à trous.mp4"
            offset = 2**32 + 7
            payload = b"range-end"
            size = offset + len(payload)
            with media.open("wb") as stream:
                stream.seek(offset)
                stream.write(payload)
            for cycle in range(options.cycles):
                with self.subTest(cycle=cycle):
                    proc = subprocess.Popen([options.binary, "--device", url, "--file", media])
                    try:
                        method, uri = device.actions.get(timeout=10)
                        self.assertEqual(method, "SetAVTransportURI")
                        self.assertEqual(device.actions.get(timeout=5)[0], "Play")
                        source = urlsplit(uri)
                        self.assertEqual(source.hostname, "127.0.0.1")
                        conn = http.client.HTTPConnection(source.hostname, source.port, timeout=4)
                        try:
                            conn.request("GET", source.path, headers={"Range": f"bytes={offset}-"})
                            reply = conn.getresponse()
                            self.assertEqual(reply.status, 206)
                            self.assertEqual(reply.getheader("Content-Range"),
                                             f"bytes {offset}-{size - 1}/{size}")
                            self.assertEqual(reply.read(10), payload)
                        finally:
                            conn.close()
                        proc.terminate()
                        self.assertEqual(device.actions.get(timeout=5)[0], "Stop")
                        self.assertEqual(proc.wait(timeout=5), 0)
                        with self.assertRaises(ConnectionRefusedError):
                            conn.connect()
                    finally:
                        if proc.poll() is None:
                            proc.kill()
                            proc.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("binary")
    parser.add_argument("--cycles", type=int, default=30)
    options = parser.parse_args()
    if options.cycles < 1:
        parser.error("expected at least one cycle")
    unittest.main(argv=[__file__])
