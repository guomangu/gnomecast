"""Exercise the DLNA helper against a loopback-only MediaRenderer."""
import argparse
from xml.sax.saxutils import escape
import json
import select
import http.client
import http.server
from pathlib import Path
import queue
import subprocess
import tempfile
import threading
import unittest
from urllib.parse import urlsplit
import xml.etree.ElementTree as ET

DESCRIPTION = b"""<root><device><deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType>
<friendlyName>Local test</friendlyName><serviceList><service>
<serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType>
<serviceId>urn:upnp-org:serviceId:AVTransport</serviceId>
<controlURL>/control</controlURL><eventSubURL>/event</eventSubURL>
</service></serviceList></device></root>"""


MIXER = b"""<service>
<serviceType>urn:schemas-upnp-org:service:RenderingControl:1</serviceType>
<serviceId>urn:upnp-org:serviceId:RenderingControl</serviceId>
<controlURL>/mixer</controlURL><eventSubURL>/events</eventSubURL>
</service>"""


class Renderer(http.server.BaseHTTPRequestHandler):
    def render_control(self):
        root = ET.fromstring(self.rfile.read(int(self.headers["Content-Length"])))
        action = root.find(".//{*}Body")[0]
        service = "urn:schemas-upnp-org:service:RenderingControl:1"
        method = action.tag.split("}")[-1]
        assert self.headers["SOAPAction"].strip('"') == service + "#" + method
        assert action.findtext("{*}Channel") == "Master"
        assert action.findtext("{*}InstanceID") == "0"
        assert method in ("GetVolume", "GetMute", "SetVolume", "SetMute")
        key = method[3:]
        if method.startswith("Get"):
            value = self.server.levels[key]
            content = f"<Current{key}>{value}</Current{key}>"
        else:
            value = int(action.findtext("{*}Desired" + key))
            assert 0 <= value <= (1 if key == "Mute" else 100)
            self.server.actions.put((key.lower(), bool(value) if key == "Mute" else value / 100))
            if not getattr(self.server, "ignore_mixer", False):
                self.server.levels[key] = value
            content = ""
        body = f"""<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/">
            <s:Body><u:{method}Response xmlns:u="{service}">{content}</u:{method}Response>
            </s:Body></s:Envelope>""".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/xml")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path != "/description.xml":
            return self.send_error(404)
        self.send_response(200)
        self.send_header("Content-Type", "text/xml")
        self.end_headers()
        self.wfile.write(self.server.description)

    def do_POST(self):
        if self.path == "/mixer" and hasattr(self.server, "levels"):
            return self.render_control()
        if self.path != "/control":
            return self.send_error(404)
        root = ET.fromstring(self.rfile.read(int(self.headers["Content-Length"])))
        method = root.find(".//{*}Body")[0].tag.split("}")[-1]
        uri = root.findtext(".//{*}CurrentURI")
        self.send_response(200)
        self.end_headers()
        if method == "GetTransportInfo":
            self.wfile.write(b"""<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/">
            <s:Body><u:GetTransportInfoResponse xmlns:u="urn:schemas-upnp-org:service:AVTransport:1">
            <CurrentTransportState>PLAYING</CurrentTransportState>
            <CurrentTransportStatus>OK</CurrentTransportStatus><CurrentSpeed>1</CurrentSpeed>
            </u:GetTransportInfoResponse></s:Body></s:Envelope>""".replace(b"PLAYING", self.server.transport))
            self.server.probed.set()
        elif method == "GetCurrentTransportActions":
            actions = b"Play,Pause,Stop"
            if hasattr(self.server, "position") and not getattr(self.server, "no_seek", False):
                actions += b",Seek"
            self.wfile.write(b"""<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/">
            <s:Body><u:GetCurrentTransportActionsResponse xmlns:u="urn:schemas-upnp-org:service:AVTransport:1">
            <Actions>VALUES</Actions>
            </u:GetCurrentTransportActionsResponse></s:Body></s:Envelope>""".replace(b"VALUES", actions))
        elif method == "GetPositionInfo":
            duration = b"00:02:00" if hasattr(self.server, "position") else b"00:00:04"
            minutes, seconds = divmod(getattr(self.server, "position", 4), 60)
            elapsed = f"00:{minutes:02d}:{seconds:02d}".encode()
            track = escape(getattr(self.server, "uri", "")).encode()
            self.wfile.write(b"""<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/">
            <s:Body><u:GetPositionInfoResponse xmlns:u="urn:schemas-upnp-org:service:AVTransport:1">
            <Track>1</Track><TrackDuration>DURATION</TrackDuration><TrackMetaData/>
            <TrackURI/><RelTime>ELAPSED</RelTime><AbsTime>ELAPSED</AbsTime>
            <RelCount>0</RelCount><AbsCount>0</AbsCount>
            </u:GetPositionInfoResponse></s:Body></s:Envelope>""".replace(
                b"<TrackURI/>", b"<TrackURI>" + track + b"</TrackURI>").replace(
                b"DURATION", duration).replace(b"ELAPSED", elapsed))
        else:
            if getattr(self.server, "controls", False):
                if method == "SetAVTransportURI":
                    self.server.uri = uri
                elif method == "Seek":
                    assert root.findtext(".//{*}Unit") == "REL_TIME"
                    h, m, sec = root.findtext(".//{*}Target").split(":")
                    uri = int(h) * 3600 + int(m) * 60 + int(sec)
                    if not getattr(self.server, "ignore_seek", False):
                        self.server.position = uri
                elif method in ("Pause", "Play"):
                    self.server.transport = b"PAUSED_PLAYBACK" if method == "Pause" else b"PLAYING"
            self.server.actions.put((method, uri))


class DLNA(unittest.TestCase):
    def test_play(self):
        self.play(False)

    def test_ipc_eof(self):
        self.play(True)

    def test_ipc_stop(self):
        self.play(True, "stop")

    def test_ipc_cancel(self):
        self.play(True, "cancel")

    def test_natural_restart(self):
        self.play(True, "restart")

    def test_foreign_control(self):
        self.play(True, "foreign")

    def renderer(self):
        device = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Renderer)
        device.actions = queue.Queue()
        device.probed = threading.Event()
        self.addCleanup(device.server_close)
        threading.Thread(target=device.serve_forever, daemon=True).start()
        self.addCleanup(device.shutdown)
        device.description = DESCRIPTION
        device.transport = b"PLAYING"
        return device

    def play(self, ipc, shutdown=None):
        device = self.renderer()
        if shutdown == "foreign":
            foreign = self.renderer()
            control = f"http://127.0.0.1:{foreign.server_port}/control"
            device.description = DESCRIPTION.replace(b"/control<", control.encode() + b"<")
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        media = Path(tmp.name) / "vidéo test.mp4"
        data = b"\x00\x00\x00\x18ftypisom" + bytes(range(256)) * 32
        media.write_bytes(data)
        device_url = f"http://127.0.0.1:{device.server_port}/description.xml"
        if ipc:
            proc = subprocess.Popen([binary, "--ipc"], stdin=subprocess.PIPE,
                                    stdout=subprocess.PIPE, bufsize=0)
            self.addCleanup(proc.stdin.close)
            self.addCleanup(proc.stdout.close)
        else:
            proc = subprocess.Popen([binary, "--device", device_url, "--file", media])

        def receive():
            self.assertTrue(select.select([proc.stdout], [], [], 8)[0], "IPC timeout")
            message = json.loads(proc.stdout.readline(262145))
            self.assertEqual(message["v"], 1)
            return message

        def send(request):
            proc.stdin.write(json.dumps(request).encode() + b"\n")
            response = receive()
            self.assertEqual(response["reply"], request["id"])
            self.assertTrue(response["ok"], response)
            return response

        try:
            if ipc:
                examples = Path(__file__).resolve().parents[1] / "protocol/v1"
                for line in (examples / "requests.jsonl").read_text().splitlines():
                    request = json.loads(line)
                    response = send(request)
                    if request["op"] == "hello":
                        self.assertIn("files", response["features"])
                start = json.loads((examples / "start.jsonl").read_text())
                start["route"]["location"] = device_url
                start["source"]["path"] = str(media)
                send(start)
                if shutdown == "foreign":
                    for expected in ("state", "error", "ended"):
                        event = receive()
                        self.assertEqual(event["event"], expected)
                        self.assertEqual(event["session"], "s1")
                    proc.stdin.close()
                    self.assertEqual(proc.wait(timeout=5), 0)
                    self.assertTrue(device.actions.empty())
                    self.assertTrue(foreign.actions.empty())
                    return
            method, uri = device.actions.get(timeout=10)
            self.assertEqual(method, "SetAVTransportURI")
            self.assertEqual(device.actions.get(timeout=5)[0], "Play")
            source = urlsplit(uri)
            self.assertEqual((source.scheme, source.hostname), ("http", "127.0.0.1"))
            target = source.path + ("?" + source.query if source.query else "")
            conn = http.client.HTTPConnection(source.hostname, source.port, timeout=3)
            self.addCleanup(conn.close)
            conn.request("HEAD", target)
            head = conn.getresponse()
            self.assertEqual(head.status, 200)
            self.assertEqual(head.getheader("Content-Length"), str(len(data)))
            self.assertEqual(head.read(), b"")
            conn.request("GET", target, headers={"Range": "bytes=20-51"})
            response = conn.getresponse()
            self.assertEqual(response.status, 206)
            self.assertEqual(response.getheader("Content-Range"), f"bytes 20-51/{len(data)}")
            self.assertEqual(response.read(), data[20:52])
            for method, path, headers, status in [
                ("GET", target, {}, 200),
                ("GET", target, {"Range": "bytes=99999-"}, 416),
                ("GET", "/", {}, 404),
                ("GET", target + "/../other", {}, 404),
                ("GET", target + "?file=other", {}, 404),
                ("POST", target, {}, 405),
            ]:
                with self.subTest(method=method, expected=status):
                    conn.request(method, path, headers=headers)
                    reply = conn.getresponse()
                    self.assertEqual(reply.status, status)
                    body = reply.read()
                    if status == 200:
                        self.assertEqual(body, data)
                    elif status == 416:
                        self.assertEqual(reply.getheader("Content-Range"), f"bytes */{len(data)}")
                    else:
                        self.assertNotIn(data, body)
            conn.close()
            if ipc:
                previous = 0
                for expected in ("connecting", "playing"):
                    event = receive()
                    self.assertEqual((event["event"], event["state"]), ("state", expected))
                    self.assertEqual((event["session"], event["generation"]), ("s1", 1))
                    self.assertGreater(event["seq"], previous)
                    previous = event["seq"]
                self.assertTrue(device.probed.wait(1))
                if shutdown == "restart":
                    device.transport = b"STOPPED"
                    ended = receive()
                    self.assertEqual((ended["event"], ended["session"], ended["generation"]),
                                     ("ended", "s1", 1))
                    self.assertGreater(ended["seq"], previous)
                    self.assertIs(ended.get("completed"), True)
                    self.assertTrue(device.actions.empty(), "redundant Stop after natural end")
                    with self.assertRaises(ConnectionRefusedError):
                        conn.connect()
                    send({"v": 1, "id": "forget", "op": "forget"})
                    device.transport = b"PLAYING"
                    start.update(id="restart", generation=2)
                    send(start)
                    method, next_uri = device.actions.get(timeout=5)
                    self.assertEqual(method, "SetAVTransportURI")
                    self.assertNotEqual(uri, next_uri)
                    self.assertEqual(device.actions.get(timeout=5)[0], "Play")
                    for expected in ("connecting", "playing"):
                        event = receive()
                        self.assertEqual((event["event"], event["state"]), ("state", expected))
                        self.assertEqual((event["session"], event["generation"]), ("s1", 2))
                    old = {"v": 1, "id": "old", "op": "stop", "session": "s1", "generation": 1}
                    proc.stdin.write(json.dumps(old).encode() + b"\n")
                    stale = receive()
                    self.assertFalse(stale["ok"])
                    self.assertEqual(stale["error"], "STALE_SESSION")
                    send(dict(old, id="new", generation=2))
                    ended = receive()
                    self.assertEqual((ended["event"], ended["generation"]), ("ended", 2))
                    self.assertIs(ended.get("completed", False), False)
                elif shutdown:
                    command = {"v": 1, "id": "8", "op": shutdown, "session": "s1", "generation": 2}
                    proc.stdin.write(json.dumps(command).encode() + b"\n")
                    stale = receive()
                    self.assertFalse(stale["ok"])
                    self.assertEqual(stale["error"], "STALE_SESSION")
                    command.update(id="9", generation=1)
                    send(command)
                    ended = receive()
                    self.assertEqual(ended["event"], "ended")
                    self.assertIs(ended.get("completed", False), False)
                    self.assertGreater(ended["seq"], previous)
                    command.update(id="10")
                    send(command)
                proc.stdin.close()
            else:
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
    binary = parser.parse_args().binary
    unittest.main(argv=[__file__])
