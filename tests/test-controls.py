# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise actual file control traffic on loopback with a synthetic MP4."""
import json
from pathlib import Path
import runpy
import select
import subprocess
import sys
import unittest

HERE = Path(__file__).resolve().parent
dlna = runpy.run_path(str(HERE / "test-dlna.py"))
cast = runpy.run_path(str(HERE / "cast-loop.py"))
air = runpy.run_path(str(HERE / "airplay-loop.py"))


class Controls(unittest.TestCase):
    def test_cast(self):
        self.exercise("cast", cast["receiver"](self, "BUFFERED"))

    def test_replaced_cast(self):
        self.exercise("cast", cast["receiver"](self, "BUFFERED"), True)

    def test_cast_stop_after_replacement(self):
        self.exercise("cast", cast["receiver"](self, "BUFFERED"), True, stop_now=True)

    def test_airplay(self):
        self.exercise("airplay", air["receiver"](self))

    def test_refused_airplay(self):
        device = air["receiver"](self)
        device.deny_pause = True
        self.exercise("airplay", device)

    def test_replaced_dlna(self):
        self.dlna_case(True)

    def test_dlna(self):
        self.dlna_case(False)

    def test_seek_airplay(self):
        self.exercise("airplay", air["receiver"](self), seek=True)

    def test_seek_cast(self):
        self.exercise("cast", cast["receiver"](self, "BUFFERED"), seek=True)

    def test_seek_dlna(self):
        self.dlna_case(False, seek=True)

    def test_read_only_dlna(self):
        self.dlna_case(False, seek=True, no_seek=True)

    def test_mixer_dlna(self):
        self.dlna_case(False, mixer=True)

    def test_mixer_dlna_replaced(self):
        self.dlna_case(True, mixer=True)

    def test_mixer_cast(self):
        self.exercise("cast", cast["receiver"](self, "BUFFERED"), mixer=True)

    def test_mixer_airplay(self):
        self.exercise("airplay", air["receiver"](self), mixer=True)

    def dlna_case(self, replaced, seek=False, no_seek=False, mixer=False):
        case = dlna["DLNA"]()
        self.addCleanup(case.doCleanups)
        device = case.renderer()
        device.controls = True
        device.no_seek = no_seek
        if mixer:
            device.levels = {"Volume": 40, "Mute": 0}
            device.description = device.description.replace(
                b"</serviceList>", dlna["MIXER"] + b"</serviceList>")
        self.exercise("dlna", device, replaced, seek=seek, mixer=mixer)

    def exercise(self, protocol, device, replaced=False, stop_now=False, seek=False, mixer=False):
        start = json.loads((HERE.parent / "protocol/v1/start.jsonl").read_text())
        addr = f"127.0.0.1:{device.server_port}"
        route = start["route"]
        route.update(protocol=protocol, location=addr, device="fixture")
        if protocol == "dlna":
            route.update(location=f"http://{addr}/description.xml", device="uuid:demo")
        elif protocol == "airplay":
            route.update(device="02:00:00:00:00:01", airplay1=True, airplay1_hls=True)
        start["source"]["path"] = str(media.resolve(strict=True))
        if seek:
            device.position = 2
            start["progress"] = True
        if mixer:
            start["mixer"] = True
        proc = subprocess.Popen([helper, "--ipc"], stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, bufsize=0)
        self.addCleanup(proc.stdout.close)
        self.addCleanup(proc.stdin.close)
        self.addCleanup(proc.wait, timeout=5)
        self.addCleanup(proc.kill)

        updates = []
        levels = []

        def receive():
            self.assertTrue(select.select([proc.stdout], [], [], 15)[0], "IPC timeout")
            msg = json.loads(proc.stdout.readline(262145))
            self.assertEqual(msg["v"], 1)
            return msg

        def read():
            for _ in range(20):
                msg = receive()
                if msg.get("event") == "mixer":
                    self.assertTrue(mixer)
                    levels.append(msg)
                    continue
                if msg.get("event") != "progress":
                    return msg
                self.assertTrue(seek, "unexpected progress without opt-in")
                self.assertEqual((msg["session"], msg["generation"]), ("s1", 1))
                updates.append(msg)
            self.fail("too many progress messages")

        def send(req, ok=True):
            proc.stdin.write(json.dumps(req).encode() + b"\n")
            reply = read()
            self.assertEqual(reply.get("reply"), req["id"], reply)
            self.assertIs(reply["ok"], ok, reply)
            return reply

        def command(i, op, gen=1):
            return send(dict(v=1, id=str(i), session="s1", generation=gen, op=op), gen == 1)

        def state(expected):
            msg = read()
            self.assertEqual((msg.get("event"), msg.get("state")), ("state", expected), msg)
            self.assertEqual((msg["session"], msg["generation"]), ("s1", 1))

        def wire(action):
            self.assertEqual(device.actions.get(timeout=5)[0], action)

        send(dict(v=1, id="1", op="hello", features=["files"]))
        send(start)
        state("connecting")
        msg = read()
        if msg.get("state") == "preparing":
            msg = read()
        if msg.get("state") == "connecting":
            msg = read()
        self.assertEqual(msg.get("state"), "playing", msg)
        if protocol == "dlna":
            wire("SetAVTransportURI")
        wire("Play")
        self.assertEqual(command(8, "pause", 2)["error"], "STALE_SESSION")
        self.assertTrue(device.actions.empty())
        if mixer:
            first = levels.pop(0) if levels else receive()
            self.assertEqual(first.get("event"), "mixer", first)
            self.assertEqual((first["session"], first["generation"]), ("s1", 1))
            self.assertTrue(device.actions.empty(), "unsolicited volume change")

            def mixer_request(i, op, value, gen=1, error=None):
                req = dict(v=1, id=str(i), op=op, session="s1", generation=gen)
                req[op] = value
                response = send(req, not error)
                if error:
                    self.assertEqual(response["error"], error)
                    self.assertTrue(device.actions.empty())
                    return
                method, actual = device.actions.get(timeout=5)
                self.assertEqual(method, op)
                self.assertAlmostEqual(actual, value, places=4)
                result = read()
                self.assertEqual((result["session"], result["generation"]), ("s1", 1))
                if device.ignore_mixer:
                    self.assertEqual(result["event"], "control_failed", result)
                    self.assertEqual(result["code"], "CONTROL_FAILED")
                else:
                    self.assertEqual(result["event"], "mixer_changed", result)
                return result

            if protocol == "airplay":
                self.assertFalse(first["can_volume"] or first["can_mute"])
                self.assertEqual(first["code"], "MIXER_UNAVAILABLE")
                mixer_request(30, "volume", .5, error="UNAVAILABLE")
            else:
                self.assertTrue(first["can_volume"] and first["can_mute"], first)
                self.assertAlmostEqual(first["volume"], .4, places=4)
                self.assertFalse(first["mute"])
                mixer_request(31, "volume", .7, gen=2, error="STALE_SESSION")
                mixer_request(32, "volume", 1.1, error="INVALID_VOLUME")
                mixer_request(38, "mute", 1, error="INVALID_MUTE")
                if replaced:
                    device.uri = "http://127.0.0.1/replaced.mp4"
                    send(dict(v=1, id="39", op="volume", session="s1", generation=1, volume=.5))
                    self.assertEqual(read()["event"], "control_failed")
                    command(40, "stop")
                    self.assertEqual(read()["event"], "ended")
                    proc.stdin.close()
                    self.assertEqual(proc.wait(timeout=5), 0)
                    self.assertTrue(device.actions.empty(), list(device.actions.queue))
                    return
                device.ignore_mixer = False
                for i, (op, value, expected, muted) in enumerate((
                        ("mute", True, .4, True), ("volume", 0, 0, True),
                        ("volume", .2, .2, True), ("mute", False, .2, False)), 34):
                    result = mixer_request(i, op, value)
                    self.assertAlmostEqual(result["volume"], expected, places=4)
                    self.assertIs(result["mute"], muted)
        if getattr(device, "no_seek", False):
            progress = updates.pop(0) if updates else receive()
            self.assertEqual(progress.get("event"), "progress", progress)
            self.assertEqual(progress["duration_ms"], 120000)
            self.assertFalse(progress["seekable"])
            self.assertEqual(progress["code"], "SEEK_UNAVAILABLE")
            req = dict(v=1, id="26", op="seek", session="s1", generation=1, position_ms=15000)
            self.assertEqual(send(req, False)["error"], "UNAVAILABLE")
            self.assertTrue(device.actions.empty())
        elif seek:
            for _ in range(8):
                progress = updates.pop(0) if updates else receive()
                self.assertEqual(progress.get("event"), "progress", progress)
                if progress.get("seekable"):
                    break
            self.assertTrue(progress["seekable"], progress)
            self.assertEqual((progress["position_ms"], progress["duration_ms"]), (2000, 120000))

            def jump(i, ms, expected="seeked", gen=1, playback="playing"):
                req = dict(v=1, id=str(i), op="seek", session="s1", generation=gen, position_ms=ms)
                if expected in ("INVALID_POSITION", "STALE_SESSION"):
                    self.assertEqual(send(req, False)["error"], expected)
                    self.assertTrue(device.actions.empty())
                    return
                send(req)
                self.assertEqual(device.actions.get(timeout=5), ("Seek", ms / 1000))
                result = read()
                self.assertEqual(result.get("event"), expected, result)
                self.assertEqual((result["session"], result["generation"]), ("s1", 1))
                self.assertEqual(result["state"], playback)
                if expected == "seeked":
                    self.assertEqual(result["position_ms"], ms)
                else:
                    self.assertEqual(result["code"], "CONTROL_FAILED")

            jump(20, 45000, "STALE_SESSION", gen=2)
            jump(21, 120000, "INVALID_POSITION")
            jump(22, 75000)
            device.ignore_seek = True
            jump(23, 24000, "control_failed")
            device.ignore_seek = False
            jump(24, 0)
        if getattr(device, "deny_pause", False):
            command(13, "pause")
            wire("Denied")
            failure = read()
            self.assertEqual(failure.get("event"), "control_failed", failure)
            self.assertEqual(failure["code"], "CONTROL_FAILED")
            self.assertEqual(failure["state"], "playing")
            device.deny_pause = False
        if replaced and protocol == "cast":
            device.media_id = 2
            if stop_now:
                command(9, "stop")
            else:
                self.assertEqual(read()["event"], "error")
            self.assertEqual(read()["event"], "ended")
            proc.stdin.close()
            self.assertEqual(proc.wait(timeout=5), 0)
            self.assertTrue(device.actions.empty(), list(device.actions.queue))
            return
        if replaced:
            device.uri = "http://127.0.0.1/other.mp4"
            command(9, "pause")
            failure = read()
            self.assertEqual(failure.get("event"), "control_failed", failure)
            self.assertEqual(failure["code"], "CONTROL_FAILED")
            self.assertEqual(failure["state"], "playing")
            self.assertTrue(device.actions.empty())
        else:
            self.toggle(command, state, wire)
            if mixer and protocol != "airplay":
                paused = mixer_request(41, "volume", .3)
                self.assertEqual(paused["state"], "paused")
                self.assertAlmostEqual(paused["volume"], .3, places=4)
                device.ignore_mixer = True
                mixer_request(42, "volume", .9)
                device.ignore_mixer = False
                if protocol == "cast":
                    mixer_request(43, "volume", .4, error="UNAVAILABLE")
                    still_mutable = mixer_request(44, "mute", True)
                    self.assertIs(still_mutable["mute"], True)
                    self.assertFalse(still_mutable["can_volume"])
            if seek and not getattr(device, "no_seek", False):
                jump(25, 31000, playback="paused")
        command(12, "stop")
        self.assertEqual(read()["event"], "ended")
        if not replaced:
            wire("Stop")
        proc.stdin.close()
        self.assertEqual(proc.wait(timeout=5), 0)
        self.assertTrue(device.actions.empty(), list(device.actions.queue))

    @staticmethod
    def toggle(command, state, wire):
        for i, op, action, result in ((9, "pause", "Pause", "paused"),
                                      (10, "resume", "Play", "playing"),
                                      (11, "pause", "Pause", "paused")):
            command(i, op)
            state(result)
            wire(action)


if __name__ == "__main__":
    helper, media = sys.argv.pop(1), Path(sys.argv.pop(1))
    unittest.main()
