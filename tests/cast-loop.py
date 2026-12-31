# SPDX-License-Identifier: GPL-3.0-or-later
"""Minimal local Cast V2 media receiver for the isolated PipeWire test."""
import json
import queue
import socketserver
import ssl
import struct
import subprocess
import threading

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
        app = None
        media = None
        for _ in range(100):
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
                if action == "LAUNCH":
                    app = dict(appId=body["appId"], sessionId="local", transportId="stream",
                               displayName="Simulated", isIdleScreen=False)
                if action == "STOP":
                    self.server.actions.put(("Stop", None))
                    app = None
                reply = dict(type="RECEIVER_STATUS", status=dict(
                    applications=[app] if app else [], volume=dict(level=0.4, muted=False)))
            elif ns == "media":
                if action == "LOAD":
                    media = body["media"]
                    assert media["streamType"] == "LIVE"
                    self.server.actions.put(("Play", media["contentId"]))
                elif action == "STOP":
                    self.server.actions.put(("Stop", None))
                    media = None
                status = dict(mediaSessionId=1, currentTime=1, playbackRate=1,
                              playerState="PLAYING", media=media)
                reply = dict(type="MEDIA_STATUS", status=[status] if media else [])
            else:
                continue
            if "requestId" in body:
                reply["requestId"] = body["requestId"]
            raw = Envelope(version=0, source=msg.destination, destination=msg.source,
                           namespace=msg.namespace, kind=0, payload=json.dumps(reply)).SerializeToString()
            self.wfile.write(struct.pack(">I", len(raw)) + raw)


def receiver(case):
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                    "-config", "/dev/null", "-subj", "/CN=localhost", "-days", "1",
                    "-keyout", "/tmp/local.key", "-out", "/tmp/local.crt"],
                   stderr=subprocess.DEVNULL, timeout=8, check=True)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain("/tmp/local.crt", "/tmp/local.key")
    server = socketserver.ThreadingTCPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    server.socket = ctx.wrap_socket(server.socket, server_side=True)
    server.server_port = server.server_address[1]
    server.actions = queue.Queue()
    case.addCleanup(server.server_close)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    case.addCleanup(server.shutdown)
    return server
