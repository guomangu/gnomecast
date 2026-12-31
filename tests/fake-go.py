#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The test selects the scenario through the symlink name."""
import json
import os
import sys
import time

mode = os.path.basename(sys.argv[0])
desktop = mode.startswith("desktop")
if sys.argv[1:] != ["--ipc-desktop" if desktop else "--ipc"] or json.loads(sys.stdin.readline()) != {
    "v": 1, "id": "1", "op": "hello", "features": ["files", "desktop"]
}:
    sys.exit(2)

if desktop:
    if mode == "desktop-precancel":
        os.write(3, b"!")
        sys.exit(4)
    features = ["files"] if mode == "desktop-feature" else ["desktop"]
    version = 2 if mode == "desktop-version" else 1
    print(json.dumps(dict(v=version, reply="1", ok=True, features=features)), flush=True)
    if mode == "desktop":
        request = json.loads(sys.stdin.readline())
        if request["op"] != "start" or request["source"] != {"kind": "desktop", "node": 42}:
            sys.exit(5)
        if os.read(3, 1) != b"X":
            sys.exit(6)
        print('{"v":1,"reply":"2","ok":true}', flush=True)
    sys.stdin.read()
    sys.exit(0)

if mode == "timeout":
    sys.stdin.read()
    sys.exit(0)
if mode == "version":
    print('{"v":2,"reply":"1","ok":true}', flush=True)
elif mode == "invalid":
    print("not JSON", flush=True)
elif mode == "partial":
    sys.stdout.write('{"v":1,"reply":"1","ok":true}')
    sys.exit(0)
elif mode == "oversize":
    sys.stdout.write('{"v":1,"reply":"1","ok":true}' + ' ' * 262144)
    sys.stdout.flush()
else:
    if mode == "exchange":
        sys.stderr.write("diagnostic\n" * 32768)
        sys.stderr.flush()
    print('{"v":1,"reply":"1","ok":true,"future":42}', flush=True)
    if mode == "stubborn":
        sys.stdin.read()
        time.sleep(30)
    if mode in ("crash", "eof"):
        # Wait for a request so the exit cannot race the ready signal.
        sys.stdin.readline()
        sys.exit(17 if mode == "crash" else 0)
    if mode == "exchange":
        line = sys.stdin.buffer.readline()
        if len(line) != 262145 or json.loads(line)["op"] != "status":
            sys.exit(3)
        print('{"v":1,"reply":"2","ok":true}', flush=True)

sys.stdin.read()
