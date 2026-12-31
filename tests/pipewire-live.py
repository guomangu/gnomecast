# SPDX-License-Identifier: GPL-3.0-or-later
"""Run only in the disposable environment created by check-pipewire.sh."""
from array import array
import http.client
import json
import os
from pathlib import Path
import runpy
import select
import signal
import socket
import subprocess as sp
import time
from urllib.parse import urlsplit

FF = ["ffmpeg", "-nostdin", "-v", "error"]


def wait_until(check):
    deadline = time.monotonic() + 14
    while time.monotonic() < deadline:
        result = check()
        if result:
            return result
        time.sleep(.15)
    raise RuntimeError("private PipeWire graph did not become ready")


def node(name):
    items = json.loads(sp.check_output(["pw-dump"], timeout=5))
    return next((x["id"] for x in items if x["type"] == "PipeWire:Interface:Node"
                 and x["info"]["props"].get("node.name") == name), None)


def complete_sample(data, audio):
    # The reader stops mid-broadcast. Keep only PES packets whose successor
    # has started on the same PID, without touching the encoded payload.
    assert len(data) % 188 == 0
    packets = [data[i:i+188] for i in range(0, len(data), 188)]
    def pid(packet):
        assert packet[0] == 0x47
        return ((packet[1] & 31) << 8) | packet[2]
    ends = {}
    for i, packet in enumerate(packets):
        if packet[1] & 0x40 and packet[3] & 0x10:
            offset = 5 + packet[4] if packet[3] & 0x20 else 4
            if packet[offset:offset+3] == bytes((0, 0, 1)):
                ends[pid(packet)] = i
    assert len(ends) >= (2 if audio else 1)
    return b"".join(p for i, p in enumerate(packets) if i < ends.get(pid(p), len(packets)))


def verify(data, audio, held=False, size_px=(640, 360)):
    sp.run(FF + ["-xerror", "-i", "pipe:0", "-f", "null", "-"],
           input=data, check=True, timeout=15)
    streams = json.loads(sp.check_output([
        "ffprobe", "-v", "error", "-show_entries", "stream=codec_name,width,height",
        "-of", "json", "pipe:0"], input=data, timeout=10))["streams"]
    assert {"codec_name": "h264", "width": size_px[0], "height": size_px[1]} in streams, streams
    if audio:
        assert {"codec_name": "aac"} in streams
    else:
        assert len(streams) == 1, streams
    frames = sp.check_output(FF + ["-i", "pipe:0", "-an", "-frames:v", "20",
        "-vf", "scale=64:36", "-pix_fmt", "gray", "-f", "rawvideo", "-"],
        input=data, timeout=10)
    size = 64 * 36
    assert len(frames) == 20 * size
    images = [frames[i:i+size] for i in range(0, len(frames), size)]
    if held:
        assert min(frames) > 35, "black image or border during interruption"
        assert len({max(range(size), key=f.__getitem__) for f in images}) <= 4, "no hold"
    else:
        assert len(set(images)) > 5
    if not audio:
        return
    samples = array("h", sp.check_output(FF + ["-i", "pipe:0", "-vn", "-ar", "48000",
        "-ac", "1", "-f", "s16le", "-"], input=data, timeout=10))
    # Test a contiguous half-second of the generated tone, allowing AAC startup.
    for start in range(0, len(samples) - 23999, 2400):
        window = samples[start:start+24000]
        crossings = sum(a < 0 <= b for a, b in zip(window, window[1:]))
        if max(window) > 500 and abs(crossings - 220) <= 4:
            return
    raise AssertionError("440 Hz system output not recovered")


def encoders():
    # Process namespace is private to the test. Ignore already exited children.
    active = []
    for status in Path("/proc").glob("[0-9]*/stat"):
        try:
            fields = status.read_text().split()
        except (FileNotFoundError, ProcessLookupError):
            continue
        if fields[1] == "(ffmpeg)" and fields[2] != "Z":
            active.append(fields[0])
    return active


def encoder_sample():
    # Only the private encoder, excluding the generator and test decoder.
    pid, = encoders()
    fields = Path(f"/proc/{pid}/stat").read_text().split()
    return (pid, time.monotonic(), int(fields[13]) + int(fields[14]),
            int(fields[23]) * os.sysconf("SC_PAGE_SIZE"))


def flashes():
    # Non-interactive shells may pass SIG_IGN to background tests.
    signal.signal(signal.SIGINT, signal.default_int_handler)
    import gi
    gi.require_version("Gst", "1.0")
    from gi.repository import Gst
    Gst.init(None)
    pipeline = Gst.parse_launch(
        "videotestsrc name=ball is-live=true pattern=ball background-color=0xff306080 ! "
        "video/x-raw,format=BGRA,width=640,height=360,framerate=30/1 ! "
        "identity drop-allocation=true ! pipewiresink mode=provide stream-properties=props,node.name=GnomecastTest,"
        "node.always-process=true,media.class=Video/Source")
    ball = pipeline.get_by_name("ball")
    def inject(pad, info):
        if Path("/tmp/flash").exists():
            pos = info.get_buffer().offset % 30
            if pos == 12:
                ball.set_property("background-color", 0xff000000)
                ball.set_property("pattern", 2)  # black
                with open("/tmp/injected", "a") as log:
                    print(pos, file=log)
            elif pos == 14 and os.environ["GND_TEST_END"] != "flash-long":
                ball.set_property("background-color", 0xff306080)
                ball.set_property("pattern", 18)  # moving ball
        return Gst.PadProbeReturn.OK
    ball.get_static_pad("src").add_probe(Gst.PadProbeType.BUFFER, inject)
    pipeline.set_state(Gst.State.PLAYING)
    try:
        while not pipeline.get_bus().timed_pop_filtered(100 * Gst.MSECOND, Gst.MessageType.ERROR):
            pass
        raise RuntimeError("test pattern failed")
    except KeyboardInterrupt:
        return
    finally:
        pipeline.set_state(Gst.State.NULL)


def stop_generator(proc):
    assert proc.poll() is None, f"generator exited prematurely: {proc.returncode}"
    proc.send_signal(signal.SIGINT)
    result = proc.wait(timeout=5)
    assert result == 0, f"generator failed: {result}"


def encoder_environment(software_codec):
    # Only the helper sees this wrapper, inside the private tmpfs. Announce
    # QSV, fail its probe deterministically, and run all software jobs for real.
    tools = Path("/tmp/encoder-tools")
    tools.mkdir(mode=0o700)
    wrapper = tools / "ffmpeg"
    wrapper.write_text("""#!/usr/bin/python3
import os, sys
args = sys.argv[1:]
if "-encoders" in args:
    print(" V..... h264_qsv")
    print(" V.....", os.environ["TEST_SOFTWARE_CODEC"])
    sys.exit(0)
if "-c:v" in args:
    codec = args[args.index("-c:v") + 1]
    with open("/tmp/codecs", "a") as log:
        print("live" if "rawvideo" in args else "probe", codec, file=log)
    if codec.startswith("h264_"):
        sys.exit(1)
os.execv("/usr/bin/ffmpeg", ["ffmpeg", *args])
""")
    wrapper.chmod(0o700)
    return dict(os.environ, PATH=f"{tools}:/usr/bin", TEST_SOFTWARE_CODEC=software_codec)


def run():
    if (os.getenv("PIPEWIRE_RUNTIME_DIR") != "/tmp/runtime" or
            Path("/tmp/runtime/pipewire-0").exists() or not Path("/renderer.py").is_file()):
        raise SystemExit("use scripts/check-pipewire.sh")
    # All subprocesses are confined to the test PID namespace, including on failure.
    sp.Popen(["pipewire"])
    wait_until(Path("/tmp/runtime/pipewire-0").exists)
    sp.Popen(["wireplumber", "-p", "policy"])
    wait_until(lambda: any(item["type"] == "PipeWire:Interface:Client" and
        item["info"]["props"].get("application.process.binary") == "wireplumber"
        for item in json.loads(sp.check_output(["pw-dump"], timeout=5))))
    sp.run(["pw-cli", "create-node", "adapter", "{ factory.name=support.null-audio-sink "
        "node.name=SimOutput node.always-process=true media.class=Audio/Sink "
        "object.linger=true audio.position=[ FL FR ] }"], check=True)
    sp.run(FF + ["-f", "lavfi", "-i", "sine=frequency=440:duration=55:sample_rate=48000",
                "-ac", "2", "test.wav"], check=True)
    sp.Popen(["pw-play", "--target", "SimOutput", "test.wav"])
    mode = os.environ.get("GND_TEST_END", "stop")
    audio = not mode.endswith("-silent")
    detail = "live" if audio else "video_only"
    fill = mode == "fill" or mode.endswith(("-fill", "-suspend", "-flash")) or not audio
    transport = mode.removesuffix("-fill").removesuffix("-silent").removesuffix("-suspend").removesuffix("-flash")
    test_encoder = mode.endswith(("-software", "-fallback", "-openh264"))
    software_codec = "libopenh264" if mode.endswith("-openh264") else "libx264"
    if test_encoder:
        transport = mode.split("-")[0]
        fill = transport == "cast"
    hd = mode.endswith(("-hd", "-eco"))
    eco = mode.endswith("-eco")
    if hd:
        transport = mode.split("-")[0]
        fill = transport == "cast"
    # The moving area is the central rectangle. All padding
    # must disappear from the decoded frame, including odd edge pixels.
    borders = {
        "portrait": ["top=-389", "bottom=-390", "right=-1"],
        "wide": ["left=-320", "right=-321", "bottom=-1"],
    }
    edges = borders.get(transport, ["top=-60", "bottom=-60"])
    dimensions = {"portrait": (608, 1080), "wide": (1280, 360)}
    size_px = (640, 360) if fill else dimensions.get(transport, (640, 360))
    padding = ["videobox", *edges, "!"] if fill or transport in borders else []
    width, height = 640, 360
    if hd:
        width, height = 1920, 1080
        size_px = (1280, 720) if eco else (width, height)
    command = ["gst-launch-1.0", "--no-fault", "-q", "videotestsrc", "is-live=true", "pattern=ball", "background-color=0xff306080", "!",
              f"video/x-raw,format=BGRA,width={width},height={height},framerate=30/1", "!", *padding,
              # Keep generator allocations independent of the consumer's pool
              # when the PipeWire connection is torn down.
              "identity", "drop-allocation=true", "!", "pipewiresink", "mode=provide",
              "stream-properties=props,node.name=GnomecastTest,node.always-process=true,media.class=Video/Source"]
    flash = mode.startswith("flash") or mode.endswith("-flash")
    generator = sp.Popen(["python3", "/test.py", "flashes"] if flash else command)
    video = wait_until(lambda: node("GnomecastTest"))
    helper_env = encoder_environment(software_codec) if test_encoder else None
    with socket.socket(socket.AF_UNIX) as grant:
        grant.connect("/tmp/runtime/pipewire-0")
        assert grant.fileno() == 3
        proc = sp.Popen(["/helper", "--ipc-desktop"], pass_fds=(3,), env=helper_env, stdin=sp.PIPE,
                        stdout=sp.PIPE, bufsize=0)
    case = runpy.run_path("/renderer.py")["DLNA"]()
    hls = runpy.run_path("/airplay-loop.py") if transport in ("cast", "airplay1") else None
    receiver = runpy.run_path("/cast-loop.py") if transport == "cast" else hls
    device = receiver["receiver"](case) if receiver else case.renderer()

    def send(**fields):
        proc.stdin.write(json.dumps({"v": 1, **fields}).encode() + b"\n")

    def receive():
        assert select.select([proc.stdout], [], [], 20)[0], "IPC timeout"
        msg = json.loads(proc.stdout.readline(262145))
        assert msg.get("event") != "error", msg.get("code")
        return msg

    send(op="hello", id="1", features=["desktop"])
    assert receive()["ok"]
    session = dict(session="sim", generation=1)
    desktop = dict(kind="desktop", node=video, audio=audio)
    if flash and mode != "flash-screen":
        desktop["window"] = True
    if fill:
        desktop["fill"] = True
    if (hd or test_encoder) and transport != "dlna":
        desktop["window"] = True
    if mode.endswith(("-software", "-openh264")):
        desktop["software"] = True
    if eco:
        desktop["economy"] = True
    send(op="start", id="2", **session, source=desktop,
         route=dict(protocol="airplay", device="02:00:00:00:00:01", interface="lo",
                    location=f"127.0.0.1:{device.server_port}", airplay1=True, airplay1_hls=True)
         if transport == "airplay1" else dict(protocol="cast", device="fixture", interface="lo",
                    location=f"127.0.0.1:{device.server_port}")
         if transport == "cast" else dict(protocol="dlna", device="uuid:test", interface="lo",
                    location=f"http://127.0.0.1:{device.server_port}/description.xml"))
    assert receive()["ok"]
    for _ in range(6):
        msg = receive()
        if msg.get("phase") == "listening":
            break
    else:
        raise AssertionError("no live listener")
    method, url = device.actions.get(timeout=8)
    if hls:
        assert method == "Play"
    else:
        assert method == "SetAVTransportURI"
        assert device.actions.get(timeout=8)[0] == "Play"
    source = urlsplit(url)
    assert source.hostname == "127.0.0.1" and source.port == msg["port"]
    if mode in ("kill", "no-get", "eof"):
        assert encoders()
        if mode == "no-get":
            # Deliberately acknowledge playback without requesting the TS.
            assert select.select([proc.stdout], [], [], 24)[0], "missing HTTP timeout"
            failure = json.loads(proc.stdout.readline(262145))
            assert failure.get("event") == "error"
            assert failure["code"] == "HTTP_UNREACHABLE"
            assert failure["session"] == session["session"]
            assert failure["generation"] == session["generation"]
            assert "://" not in json.dumps(failure)
            assert receive().get("event") == "ended"
        if mode == "kill":
            proc.kill()
        proc.stdin.close()
        assert proc.wait(timeout=7) == (-9 if mode == "kill" else 0)
        until = time.monotonic() + 3
        while encoders() and time.monotonic() < until:
            time.sleep(.05)
        assert not encoders(), "FFmpeg still active"
        with socket.socket() as probe:
            probe.settimeout(1)
            assert probe.connect_ex(("127.0.0.1", source.port)) != 0
        case.doCleanups()
        stop_generator(generator)
        print(f"PASS PipeWire → DLNA: {mode}, encoder exit and port closure")
        return
    if hls:
        data = hls["read_hls"](source)
        if hd:
            sample = encoder_sample()
            time.sleep(5)
            current = hls["read_hls"](source)
            assert data != current
            data = current
        if flash:
            before = data
            Path("/tmp/flash").touch()
            time.sleep(5)
            data = hls["read_hls"](source)
            assert data != before, "playlist stalled"
            assert len(Path("/tmp/injected").read_text().splitlines()) >= 3
        if mode.endswith("-suspend"):
            before = data
            generator.send_signal(signal.SIGSTOP)
            try:
                # Wait for a complete one-second segment without new video.
                time.sleep(4)
                frozen = hls["read_hls"](source)
                assert frozen != before, "playlist stalled"
            finally:
                generator.send_signal(signal.SIGCONT)
            time.sleep(4)
            data = hls["read_hls"](source)
            assert data not in (before, frozen), "stale playlist after resume"
            verify(before, audio)
            verify(frozen, audio, held=True)
    else:
        reader = http.client.HTTPConnection("127.0.0.1", source.port, timeout=12)
        reader.request("GET", source.path)
        reply = reader.getresponse()
        assert reply.status == 200
        if hd:
            chunks = []
            sample = encoder_sample()
            while time.monotonic() - sample[1] < 5:
                chunk = reply.read(188 * 20)
                assert chunk
                chunks.append(chunk)
            data = b"".join(chunks)
        elif flash:
            chunks = []
            start = time.monotonic()
            while time.monotonic() - start < 6:
                if time.monotonic() - start > 1:
                    Path("/tmp/flash").touch()
                chunk = reply.read(188 * 20)
                assert chunk
                chunks.append(chunk)
            assert len(Path("/tmp/injected").read_text().splitlines()) >= 3
            data = b"".join(chunks)
        elif mode == "suspend":
            chunks = []
            start = time.monotonic()
            for sig, seconds in [(None, 3), (signal.SIGSTOP, 6), (signal.SIGCONT, 10)]:
                if sig:
                    generator.send_signal(sig)
                while time.monotonic() - start < seconds:
                    chunk = reply.read(188 * 20)
                    assert chunk
                    chunks.append(chunk)
            data = b"".join(chunks)
        else:
            data = reply.read(188 * 600)
    if hd:
        pid, now, ticks, rss = encoder_sample()
        assert pid == sample[0]
        cpu = (ticks - sample[2]) / os.sysconf("SC_CLK_TCK") / (now - sample[1])
        print(f"ENCODER {mode} cpu_cores={cpu:.2f} rss_mib={rss / 2**20:.1f}")
    assert encoders()
    events = []
    for _ in range(8):
        events.append(receive())
        if events[-1].get("detail") == detail:
            break
    send(op="stop", id="3", **session)
    for _ in range(12):
        event = receive()
        events.append(event)
        if event.get("event") == "ended":
            break
    assert events[-1].get("event") == "ended"
    assert any(e.get("detail") == detail for e in events)
    assert {"requested", "sending"} <= {e.get("phase") for e in events}
    assert device.actions.get(timeout=6)[0] == "Stop"
    proc.stdin.close()
    assert proc.wait(timeout=6) == 0
    if not hls:
        reader.close()
    case.doCleanups()
    if test_encoder:
        expected = [] if mode.endswith(("-software", "-openh264")) else ["probe h264_qsv"]
        attempts = Path("/tmp/codecs").read_text().splitlines()
        print("ENCODER", mode, attempts)
        assert attempts == expected + [f"live {software_codec}"], attempts
        reports = [e.get("encoder") for e in events if e.get("phase") == "sending"]
        assert reports and all(name == software_codec for name in reports), reports
    with socket.socket() as probe:
        probe.settimeout(2)
        assert probe.connect_ex(("127.0.0.1", source.port)) != 0
    if not hls:
        data = complete_sample(data, audio)
    verify(data, audio, size_px=size_px)
    if fill or mode == "suspend" or flash:
        pixels = sp.check_output(FF + ["-i", "pipe:0", "-an", "-vf", "scale=64:36",
            "-pix_fmt", "gray", "-f", "rawvideo", "-"], input=data, timeout=12)
        size = 64 * 36
        images = [pixels[i:i+size] for i in range(0, len(pixels), size)]
        if flash:
            black = sum(max(frame) < 10 for frame in images)
            print("black frames", black, "of", len(images))
            assert len(images) >= (20 if hls else 100)
            if mode == "flash-long":
                assert black > 60 and all(max(f) < 10 for f in images[-30:])
            else:
                assert len(set(images[-30:])) > 5
                if mode == "flash-screen":
                    assert black >= 2
                else:
                    assert black == 0
        else:
            assert all(min(frame) > 35 for frame in images), "black image or border"
        if mode == "suspend":
            spots = [max(range(size), key=frame.__getitem__) for frame in images]
            assert len(spots) > 180 and len(set(spots[-30:])) > 5, "motion did not resume"
            assert any(len(set(spots[i:i+40])) <= 4 for i in range(len(spots)-40)), "no hold"
    stop_generator(generator)
    sound = "AAC 440 Hz" if audio else "no audio track"
    print(f"PASS PipeWire → {mode}: moving {size_px[0]}x{size_px[1]} H.264, {sound}, stop and port closure")


if __name__ == "__main__":
    import sys
    if sys.argv[1:] == ["flashes"] and os.getenv("PIPEWIRE_RUNTIME_DIR") == "/tmp/runtime":
        flashes()
    else:
        run()
