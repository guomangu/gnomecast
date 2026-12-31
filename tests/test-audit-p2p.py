# SPDX-License-Identifier: GPL-3.0-or-later
import runpy
import unittest
from pathlib import Path

summarize = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/audit-p2p.py"))["summarize"]


def line(t, phase, reason="none", dev="test"):
    return f"[{t}.100] device (p2p-{dev}): state change: config -> {phase} (reason '{reason}', ...)"


class Audit(unittest.TestCase):
    def test_interleaved(self):
        lines = [line(1, "prepare"), line(2, "config"), line(3, "prepare", dev="other"),
                 line(4, "ip-config", dev="other"), line(46, "failed", "supplicant-timeout"),
                 line(47, "disconnected", "user-requested"), line(48, "failed", "private", "other")]
        self.assertEqual(list(summarize(lines)), [
            ("config", "failed", "supplicant-timeout", "45.000 s"),
            ("ip-config", "failed", "autre", "45.000 s")])

    def test_incomplete(self):
        lines = [line(1, "config"), line(2, "prepare"), line(3, "config"), "unrelated data"]
        self.assertEqual(list(summarize(lines)), [("config", "fin non observée", "?", "?")])


if __name__ == "__main__":
    unittest.main()
