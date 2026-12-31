# SPDX-License-Identifier: GPL-3.0-or-later
"""Local AirPlay 1 video receiver for the isolated PipeWire exercise."""
import http.client
import http.server
import plistlib
import queue
import re
import threading
from urllib.parse import parse_qs, urlsplit


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, data=b"", status=200):
        self.send_response(status)
        self.send_header("Content-Length", str(len(data)))
        if data:
            self.send_header("Content-Type", "text/x-apple-plist+xml")
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        length = int(self.headers.get("Content-Length", 0))
        if not 0 <= length < 4096:
            return self.reply(status=400)
        body = self.rfile.read(length)
        if self.path == "/play":
            if self.headers.get_content_type() == "application/x-apple-binary-plist":
                url = plistlib.loads(body)["Content-Location"]
            else:
                url = next((line.split(":", 1)[1].strip() for line in body.decode().splitlines()
                            if line.lower().startswith("content-location:")), "")
            if not url or not self.headers.get("X-Apple-Session-ID"):
                return self.reply(status=400)
            self.server.session = self.headers["X-Apple-Session-ID"]
            self.server.actions.put(("Play", url))
        elif self.path.startswith("/scrub?") and self.headers.get("X-Apple-Session-ID") == self.server.session:
            target = float(parse_qs(urlsplit(self.path).query)["position"][0])
            assert 0 <= target < 120
            self.server.actions.put(("Seek", target))
            if not getattr(self.server, "ignore_seek", False):
                self.server.position = target
        elif self.path.startswith("/rate?") and self.headers.get("X-Apple-Session-ID") == self.server.session:
            rate = float(parse_qs(urlsplit(self.path).query)["value"][0])
            assert rate in (0, 1)
            if getattr(self.server, "deny_pause", False) and rate == 0:
                self.server.actions.put(("Denied", None))
                return self.reply(status=403)
            self.server.rate = rate
            self.server.actions.put(("Play" if rate else "Pause", None))
        elif self.path == "/stop" and self.headers.get("X-Apple-Session-ID") == self.server.session:
            self.server.actions.put(("Stop", None))
        else:
            return self.reply(status=404)
        self.reply()

    def do_GET(self):
        if self.path == "/playback-info":
            self.reply(plistlib.dumps(dict(rate=self.server.rate, duration=120.0 if hasattr(self.server, "position") else 10.0,
                                           position=float(getattr(self.server, "position", 2)), readyToPlay=True,
                                           playbackBufferEmpty=False, playbackLikelyToKeepUp=True)))
        elif self.path == "/server-info":
            self.reply(plistlib.dumps(dict(features=0x12BFFEBB, model="AppleTV3,2",
                                           deviceid="02:00:00:00:00:01", srcvers="220.68")))
        else:
            self.reply(status=404)


def receiver(case):
    device = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    device.actions = queue.Queue()
    device.session = None
    device.rate = 1.0
    case.addCleanup(device.server_close)
    threading.Thread(target=device.serve_forever, daemon=True).start()
    case.addCleanup(device.shutdown)
    return device


def read_hls(source):
    def read(path):
        client = http.client.HTTPConnection("127.0.0.1", source.port, timeout=8)
        try:
            client.request("GET", path)
            response = client.getresponse()
            assert response.status == 200, response.status
            return response.read(4 * 1024 * 1024)
        finally:
            client.close()
    assert source.path.endswith("/playlist.m3u8")
    text = read(source.path).decode()
    assert text.startswith("#EXTM3U")
    segments = [line for line in text.splitlines() if line and not line.startswith("#")]
    assert segments and all(re.fullmatch(r"segment_[0-9]+\.ts", s) for s in segments)
    return read(source.path.rsplit("/", 1)[0] + "/" + segments[-1])
