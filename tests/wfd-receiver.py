# SPDX-License-Identifier: GPL-3.0-or-later
"""Single-profile WFD receiver. Run only with check-rtsp.sh in private loopback."""
import os
import socket
import time

mode = os.environ["GND_WFD_PROFILE"]
assert mode in ("high", "baseline", "reject")
profile = "01" if mode == "baseline" else "02"
video_mask = "00000004" if mode == "reject" else "00000020"
uri = "rtsp://127.0.0.1:7236/wfd1.0/streamid=0"
rtp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
rtp.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 2**20)
rtp.bind(("127.0.0.1", 16384))
rtp.settimeout(6)
ctl = socket.create_connection(("127.0.0.1", 7236), timeout=7)
stream = ctl.makefile("rb")


def receive(expected):
    start = stream.readline(4096)
    if not start:
        raise EOFError
    assert start.startswith(expected.encode()), start.split()[:2]
    headers = {}
    while (line := stream.readline(4096)) != b"\r\n":
        key, value = line.decode().split(":", 1)
        headers[key.lower()] = value.strip()
    size = int(headers.get("content-length", 0))
    assert 0 <= size < 65536
    return headers, stream.read(size).decode().rstrip("\0")


def reply(headers, body=""):
    ctl.sendall((f"RTSP/1.0 200 OK\r\nCSeq: {headers['cseq']}\r\n"
                 f"Content-Length: {len(body)}\r\n\r\n{body}").encode())


def request(method, target, seq, extra=""):
    ctl.sendall((f"{method} {target} RTSP/1.0\r\nCSeq: {seq}\r\n{extra}\r\n").encode())
    return receive("RTSP/1.0 200")[0]


reply(receive("OPTIONS")[0])
request("OPTIONS", "*", 1, "Require: org.wfa.wfd1.0\r\n")
headers, _ = receive("GET_PARAMETER")
reply(headers, f"wfd_video_formats: 28 00 {profile} 02 {video_mask} 00000000 00000000 00 0000 0000 00 none none\r\n"
               "wfd_audio_codecs: AAC 00000001 00\r\n"
               "wfd_client_rtp_ports: RTP/AVP/UDP;unicast 16384 16385 mode=play\r\n")
try:
    headers, params = receive("SET_PARAMETER")
except EOFError:
    if mode != "reject":
        raise
    print("WFD incompatible mode refused before SETUP")
    raise SystemExit
assert mode != "reject"
assert f"wfd_video_formats: 00 00 {profile} 02 {video_mask} " in params
reply(headers)
headers, params = receive("SET_PARAMETER")
assert "wfd_trigger_method: SETUP" in params
reply(headers)
setup = request("SETUP", uri, 2, "Transport: RTP/AVP/UDP;unicast;client_port=16384-16385\r\n")
session = "Session: " + setup["session"].split(";")[0] + "\r\n"
request("PLAY", uri, 3, session)
end = time.monotonic() + 8
with open("/out/pattern.ts", "wb") as dest:
    while time.monotonic() < end:
        packet = rtp.recv(65535)
        assert packet[0] == 0x80 and packet[12] == 0x47
        dest.write(packet[12:])
request("TEARDOWN", uri.rsplit("/", 1)[0], 4, session)
