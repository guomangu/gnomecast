#!/usr/bin/env python3
"""Bind the locked screencast Linux backend to GTK's already authorized FD."""

from pathlib import Path
import argparse
import hashlib
import os
import tempfile

HERE = Path(__file__).resolve().parent
ORIGINAL = "67ce3f4c9223da41336d521b8d03dea5d32de3f1fc4f6c3429abeaa3e5d078f8"
PATCHED = "9fc12b2a786e6b6ea7964a46bf601c7b4133480cbbf4dce87e1b0df4c5f21a29"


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
    text = text.replace('\treader := &linuxReadCloser{', '\tsetMonitor(audioReader != nil)\n\treader := &linuxReadCloser{')
    return text.encode()


ENCODER = "002028bd2ece6c6116def5e98b87538cacc4aef92ab35daf1d4a174ab3818390"
ADAPTED = "da7d10bfa6cc0410858266bba2c282c3b5e195d161480019013bce88454f6224"
OPENH264 = r"""	if _, x264 := available["libx264"]; !x264 {
		if _, open := available["libopenh264"]; open {
			software.Label, software.Codec = "libopenh264", "libopenh264"
			software.CodecArgs = []string{
				"-c:v", software.Codec, "-b:v", videoBitrate,
				"-pix_fmt", "yuv420p", "-g", gopArg,
				"-force_key_frames", fmt.Sprintf("expr:gte(t,n_forced*%d)", keyframeSeconds),
			}
		}
	}

"""


def apply(module, check):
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
    encoder = directory.parent / "internal/pipeline/video_encoder.go"
    if encoder.resolve() != encoder:
        raise SystemExit("Refusing symlink in encoder sources")
    plan = encoder.read_text()
    if hashlib.sha256(plan.encode()).hexdigest() == ENCODER:
        marker = '\tfor _, candidate := range candidates {'
        plan = plan.replace(marker, OPENH264 + marker, 1)
    if hashlib.sha256(plan.encode()).hexdigest() != ADAPTED:
        raise SystemExit("Unexpected encoder. Regenerate vendor.")
    prepare = encoder.with_name("prepare.go")
    if prepare.resolve() != prepare:
        raise SystemExit("Refusing symlink in pipeline sources")
    pipeline = prepare.read_bytes()
    if hashlib.sha256(pipeline).hexdigest() == "d488907712b4e249b05cf921e4cfe248f9b72c328cc51012c6dd979a9c389fa2":
        pipeline = pipeline.replace(b"baseVideoFilter(fpsArg)", b"capture.DesktopFilter(baseVideoFilter(fpsArg))")
    if hashlib.sha256(pipeline).hexdigest() != "7ec098c3a567af843ba066c503a774fdefd76df33a3fbdaa79adc64112b74933":
        raise SystemExit("Unexpected pipeline. Regenerate vendor.")
    for path, content in ((prepare, pipeline), (encoder, plan.encode()), (adapter, code), (test, test_code), (source, modified)):
        if path.exists() and path.read_bytes() == content:
            continue
        if check:
            raise SystemExit("Run scripts/bind-portal.py on the prepared module first")
        with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as out:
            out.write(content)
        os.replace(out.name, path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("module", type=Path)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    apply(args.module, args.check)
