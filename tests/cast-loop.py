# SPDX-License-Identifier: GPL-3.0-or-later
"""Minimal local Cast V2 media receiver for the isolated PipeWire test."""
import json
import queue
import socketserver
import ssl
import struct
import subprocess
import threading
import tempfile

from google.protobuf import descriptor_pb2, message_factory

# Wire layout of CastMessage. Only JSON messages are needed for this fixture.
schema = descriptor_pb2.FileDescriptorProto(name="local.proto", syntax="proto2")
envelope = schema.message_type.add(name="Envelope")
for i, name in enumerate(("version", "source", "destination", "namespace", "kind", "payload"), 1):
    envelope.field.add(name=name, number=i, type=5 if i in (1, 5) else 9, label=1)
Envelope = message_factory.GetMessages([schema])["Envelope"]


class Handler(socketserver.StreamRequestHandler):
    def handle(self):
        self.connection.settimeout(20)
        state = "PLAYING"
        app = None
        media = None
        for _ in range(1024):  # Repeated status polls during unconfirmed seeks.
            try:
                prefix = self.rfile.read(4)
            except (BrokenPipeError, ConnectionResetError):
                return  # STOP is checked by the test after the sender closes.
            if not prefix:
                return
            length, = struct.unpack(">I", prefix)
            assert 0 < length <= 65536
            msg = Envelope.FromString(self.rfile.read(length))
            body = json.loads(msg.payload)
            action = body["type"]
            ns = msg.namespace.rsplit(".", 1)[-1]
            print(ns, action, flush=True)
            if action in ("CONNECT", "CLOSE", "PONG"):
                continue
            if action == "PING":
                reply = dict(type="PONG")
            elif ns == "receiver":
                if action == "SET_VOLUME":
                    change = body["volume"]
                    assert len(change) == 1, change
                    if "muted" in change:
                        assert isinstance(change["muted"], bool)
                        self.server.actions.put(("mute", change["muted"]))
                    else:
                        assert 0 <= change["level"] <= 1
                        self.server.actions.put(("volume", change["level"]))
                    if not getattr(self.server, "ignore_mixer", False):
                        self.server.volume.update(change)
                if action == "LAUNCH":
                    app = dict(appId=body["appId"], sessionId="local", transportId="stream",
                               displayName="Simulated", isIdleScreen=False)
                if action == "STOP":
                    self.server.actions.put(("Stop", None))
                    app = None
                reply = dict(type="RECEIVER_STATUS", status=dict(
                    applications=[app] if app else [], volume=self.server.volume))
            elif ns == "media":
                if action == "LOAD":
                    media = body["media"]
                    assert media["streamType"] == self.server.stream_type
                    if hasattr(self.server, "position"):
                        media["duration"] = 120
                    self.server.actions.put(("Play", media["contentId"]))
                elif action == "SEEK":
                    assert media and body["mediaSessionId"] == self.server.media_id
                    if body.get("resumeState") == "PLAYBACK_START":
                        state = "PLAYING"
                    elif body.get("resumeState") == "PLAYBACK_PAUSE":
                        state = "PAUSED"
                    target = body["currentTime"]
                    assert 0 <= target < media["duration"]
                    self.server.actions.put(("Seek", target))
                    if not getattr(self.server, "ignore_seek", False):
                        self.server.position = target
                elif action in ("PLAY", "PAUSE"):
                    assert media and body["mediaSessionId"] == 1
                    # Live Cast also sends PLAY after the initial LOAD.
                    if action == "PAUSE" or state == "PAUSED":
                        self.server.actions.put((action.title(), None))
                    state = "PAUSED" if action == "PAUSE" else "PLAYING"
                elif action == "STOP":
                    self.server.actions.put(("Stop", None))
                    media = None
                status = dict(mediaSessionId=self.server.media_id, currentTime=getattr(self.server, "position", 1),
                              playbackRate=1,
                              playerState=state, supportedMediaCommands=3, media=media)
                reply = dict(type="MEDIA_STATUS", status=[status] if media else [])
            else:
                continue
            if "requestId" in body:
                reply["requestId"] = body["requestId"]
            raw = Envelope(version=0, source=msg.destination, destination=msg.source,
                           namespace=msg.namespace, kind=0, payload=json.dumps(reply)).SerializeToString()
            self.wfile.write(struct.pack(">I", len(raw)) + raw)


def receiver(case, stream_type="LIVE"):
    tmp = tempfile.TemporaryDirectory()
    case.addCleanup(tmp.cleanup)
    key, cert = tmp.name + "/local.key", tmp.name + "/local.crt"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                    "-config", "/dev/null", "-subj", "/CN=localhost", "-days", "1",
                    "-keyout", key, "-out", cert],
                   stderr=subprocess.DEVNULL, timeout=8, check=True)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    server = socketserver.ThreadingTCPServer(("127.0.0.1", 0), Handler)
    server.stream_type = stream_type
    server.media_id = 1
    server.volume = dict(level=0.4, muted=False)
    server.daemon_threads = True
    server.socket = ctx.wrap_socket(server.socket, server_side=True)
    server.server_port = server.server_address[1]
    server.actions = queue.Queue()
    case.addCleanup(server.server_close)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    case.addCleanup(server.shutdown)
    return server
