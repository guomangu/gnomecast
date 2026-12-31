#!/usr/bin/env python3
"""Bind the locked screencast Linux backend to GTK's already authorized FD."""

from pathlib import Path
import argparse
import hashlib
import os
import tempfile

HERE = Path(__file__).resolve().parent
ORIGINAL = "67ce3f4c9223da41336d521b8d03dea5d32de3f1fc4f6c3429abeaa3e5d078f8"
PATCHED = "75f3cc93b9dc2cda7c7506745efe5ce29a9523115b839e708878631b5161ec51"


def transform(data):
    text = data.decode()
    text = text.replace('\n\t"go2tv.app/screencast/internal/xdgportal"', '')
    text = text.replace('\n\tsess   *xdgportal.Session', '')
    text = text.replace('\t\tsessErr := r.sess.Close()\n', '').replace('audioErr, sessErr)', 'audioErr)')
    begin = text.index('\tsess, err := xdgportal.CreateSession(nil)')
    end = text.index('\tdefer syscall.Close(fd)', begin)
    text = text[:begin] + '''\tif options.StreamIndex != 0 {
\t\treturn nil, ErrInvalidOptions
\t}
\tfd, node, err := takeRemote()
\tif err != nil {
\t\treturn nil, err
\t}
''' + text[end:]
    text = text.replace('selected.NodeID, hintW, hintH', 'node, 0, 0')
    text = text.replace('selected.NodeID', 'node')
    text = text.replace('selected.Size[0], selected.Size[1]', '0, 0')
    text = text.replace('\t\tselected.Size[0],\n\t\tselected.Size[1],', '\t\t0,\n\t\t0,')
    text = text.replace('\n\t\tsess:   sess,', '').replace('\tcleanupSession = false\n', '')
    return text.encode()


def apply(module):
    root = module.resolve()
    directory = root / "vendor/go2tv.app/screencast/capture"
    if directory.resolve() != directory or not (root / "vendor/modules.txt").is_file():
        raise SystemExit("Expected a prepared module and a real vendor directory")
    source = directory / "capture_linux.go"
    adapter = directory / "gnomecast_portal_linux.go"
    if source.is_symlink() or adapter.is_symlink():
        raise SystemExit("Refusing a symlink in capture sources")
    data = source.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    if digest not in (ORIGINAL, PATCHED):
        raise SystemExit("Unknown screencast backend. Check upstream.lock and regenerate vendor.")
    modified = transform(data) if digest == ORIGINAL else data
    if hashlib.sha256(modified).hexdigest() != PATCHED:
        raise SystemExit("Unexpected output while adapting the screencast backend")
    files = HERE.parent / "engine/portal"
    code = (files / "portal_linux.go").read_bytes()
    test = directory / "gnomecast_portal_linux_test.go"
    test_code = (files / "portal_linux_test.go").read_bytes()
    if test.is_symlink() or (test.exists() and test.read_bytes() != test_code):
        raise SystemExit("Unexpected portal tests. Regenerate vendor.")
    if adapter.exists() and adapter.read_bytes() != code:
        raise SystemExit("Unexpected portal adapter. Regenerate vendor.")
    for path, content in ((adapter, code), (test, test_code), (source, modified)):
        if path.exists() and path.read_bytes() == content:
            continue
        with tempfile.NamedTemporaryFile(dir=directory, delete=False) as out:
            out.write(content)
        os.replace(out.name, path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("module", type=Path)
    apply(parser.parse_args().module)
