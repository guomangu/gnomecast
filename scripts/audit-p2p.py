#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Summarize Wi-Fi Direct state transitions without printing identifiers."""
import argparse
import re
import subprocess
from decimal import Decimal

CHANGE = re.compile(r"\[([0-9]+[.][0-9]+)\] device \((p2p-[^)]{1,32})\): "
                    r"state change: [a-z-]+ -> ([a-z-]+) \(reason '([a-z-]+)'")
PHASES = ("prepare", "config", "need-auth", "ip-config", "ip-check", "secondaries", "activated")
REASONS = {"user-requested", "supplicant-timeout", "supplicant-failed", "supplicant-disconnect",
           "ip-config-unavailable", "dhcp-failed", "dhcp-error", "dhcp-start-failed",
           "wifi-p2p-peer-not-found", "no-secrets", "config-failed", "removed"}


def summarize(lines):
    sessions = {}
    for line in lines:
        match = CHANGE.search(line)
        if not match:
            continue
        stamp, key, phase, reason = match.groups()
        if phase == "prepare":
            sessions[key] = (Decimal(stamp), phase)
        elif key in sessions:
            start, previous = sessions[key]
            if phase in PHASES:
                sessions[key] = start, phase
            elif phase in ("deactivating", "failed", "disconnected", "unavailable"):
                del sessions[key]
                elapsed = Decimal(stamp) - start
                duration = f"{elapsed:.3f} s" if elapsed >= 0 else "?"
                yield previous, phase, reason if reason in REASONS else "autre", duration
    for _, phase in sessions.values():
        yield phase, "fin non observée", "?", "?"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--since", default="15 min ago")
    args = parser.parse_args()
    result = subprocess.run(["journalctl", "-b", "-u", "NetworkManager", "--no-pager",
                                    "-o", "cat", "--since", args.since,
                                    "--grep", r"device \(p2p-.*state change:"],
                                   stdout=subprocess.PIPE, text=True, errors="replace")
    if result.returncode not in (0, 1):
        raise SystemExit(result.returncode)
    events = list(summarize(result.stdout.splitlines()))
    if not events:
        print("Aucune tentative complète ou commencée dans les journaux accessibles.")
    for i, event in enumerate(events, 1):
        print(i, *event, sep=" | ")
