#!/usr/bin/env python3
"""Bind the locked screencast Linux backend to GTK's already authorized FD."""

from pathlib import Path
import argparse
import hashlib
import os
import tempfile

HERE = Path(__file__).resolve().parent
ORIGINAL = "67ce3f4c9223da41336d521b8d03dea5d32de3f1fc4f6c3429abeaa3e5d078f8"
PATCHED = "b6993c5211c7f6bc0dbb39457b992518988e05e62bc29eb679bfc43727b8401d"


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
\tfd, node, gate, err := takeRemote()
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
    text = text.replace("pipewire.NewStream(fd, node, 0, 0)", "pipewire.NewWindowStream(fd, node, 0, 0, gate)")
    return text.encode()


ENCODER = "002028bd2ece6c6116def5e98b87538cacc4aef92ab35daf1d4a174ab3818390"
ADAPTED = "d278425783c10a72370493e787b7fd3dc8ad3467324119dd0920452a0a5e8ee2"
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



def adapt_encoder(plan):
    # Keep FFmpeg's software codec lookup, but defer all device enumeration
    # until the grant's policy allows it. Probe only synthetic frames.
    start = plan.index('\tcandidates := hardwareEncoderCandidates(')
    end = plan.index('\tif _, err := exec.LookPath', start)
    candidates = plan[start:end].replace('hardwareEncoderCandidates(', 'enumerate(')
    plan = plan[:start] + plan[end:]
    plan = plan.replace('logOutput io.Writer, debug bool) VideoEncoderPlan {',
                        'logOutput io.Writer, debug, softwareOnly bool) VideoEncoderPlan {', 1)
    marker = '\tfor _, candidate := range candidates {'
    selector = """	return selectAvailable(software, available, ffmpegPath, baseFilter, gopArg, keyframeSeconds, logOutput, debug, softwareOnly, hardwareEncoderCandidates, probeVideoEncoder)
}

func selectAvailable(software VideoEncoderPlan, available map[string]struct{}, ffmpegPath, baseFilter, gopArg string, keyframeSeconds int, logOutput io.Writer, debug, softwareOnly bool,
	enumerate func(string, string, int) []VideoEncoderPlan, probe func(string, VideoEncoderPlan) error) VideoEncoderPlan {
"""
    forced = """	if softwareOnly {
		reportEncoderSelection(logOutput, debug, software, "software_requested")
		return software
	}

"""
    plan = plan.replace(marker, selector + OPENH264 + forced + candidates + marker, 1)
    return plan.replace('if err := probeVideoEncoder(ffmpegPath, candidate);', 'if err := probe(ffmpegPath, candidate);', 1)


def adapt_prepare(pipeline):
    pipeline = pipeline.replace(b"baseVideoFilter(fpsArg)", b"capture.DesktopFilter(baseVideoFilter(fpsArg))")
    pipeline = pipeline.replace(b"encoderPlan := SelectVideoEncoder(",
                                b"softwareOnly, report := capture.DesktopEncoderOptions()\n\tencoderPlan := SelectVideoEncoder(", 1)
    return pipeline.replace(b"p.cfg.GOPSeconds, p.cfg.LogOutput, p.debug)",
                            b"p.cfg.GOPSeconds, p.cfg.LogOutput, p.debug, softwareOnly)\n\treport(encoderPlan.Codec)", 1)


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
        plan = adapt_encoder(plan)
    if hashlib.sha256(plan.encode()).hexdigest() != ADAPTED:
        raise SystemExit("Unexpected encoder. Regenerate vendor.")
    encoder_test = encoder.with_name("gnomecast_encoder_linux_test.go")
    encoder_test_code = (files / "encoder_test.go.in").read_bytes()
    if encoder_test.resolve() != encoder_test or (encoder_test.exists() and encoder_test.read_bytes() != encoder_test_code):
        raise SystemExit("Unexpected encoder tests. Regenerate vendor.")
    prepare = encoder.with_name("prepare.go")
    if prepare.resolve() != prepare:
        raise SystemExit("Refusing symlink in pipeline sources")
    pipeline = prepare.read_bytes()
    if hashlib.sha256(pipeline).hexdigest() == "d488907712b4e249b05cf921e4cfe248f9b72c328cc51012c6dd979a9c389fa2":
        pipeline = adapt_prepare(pipeline)
    if hashlib.sha256(pipeline).hexdigest() != "f67b20b9f2c1a5d58121841789fe7d8fbcab4144f3d3b48efc341e93d9775d1b":
        raise SystemExit("Unexpected pipeline. Regenerate vendor.")
    wire = directory.parent / "internal/pipewire/pipewire.go"
    window = wire.with_name("gnomecast_window_linux.go")
    if wire.resolve() != wire or window.resolve() != window:
        raise SystemExit("Unexpected PipeWire paths")
    pw = wire.read_text()
    if hashlib.sha256(pw.encode()).hexdigest() == "eacab355c842196ff1aebadd414192455cebc8e0c79345ad98207264a57ec24f":
        pw = pw.replace('#include <spa/buffer/meta.h>', '#include <spa/buffer/meta.h>\n#include <spa/param/buffers.h>', 1)
        pw = pw.replace('int32_t stride);', 'int32_t stride, struct spa_meta_region *crop);', 1)
        pw = pw.replace('SPA_CHUNK_FLAG_CORRUPTED) > 0', '(SPA_CHUNK_FLAG_CORRUPTED | (data->is_audio ? 0 : SPA_CHUNK_FLAG_EMPTY))) > 0', 1)
        pw = pw.replace('on_frame_go(data->id, frame, size, d0->chunk->stride);', 'struct spa_meta_region *crop = spa_buffer_find_meta_data(buf, SPA_META_VideoCrop, sizeof(*crop));\n    on_frame_go(data->id, frame, size, d0->chunk->stride, crop);', 1)
        pw = pw.replace('const struct spa_pod *params[1];', 'const struct spa_pod *params[2];\n    params[1] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,\n        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_VideoCrop),\n        SPA_PARAM_META_size, SPA_POD_Int(sizeof(struct spa_meta_region)));', 1)
        pw = pw.replace('params, 1);', 'params, 2);', 1)
        pw = pw.replace('stride C.int32_t) {', 'stride C.int32_t, crop *C.struct_spa_meta_region) {', 1)
        pw = pw.replace('// The first usable frame', 'x,y,cw,ch := 0,0,0,0\n\t\tif crop != nil {\n\t\t\tx,y = int(crop.region.position.x),int(crop.region.position.y)\n\t\t\tcw,ch = int(crop.region.size.width),int(crop.region.size.height)\n\t\t}\n\t\tsrc, w, h, pitch := WindowRegion(src,int(in.width),int(in.height),int(stride),x,y,cw,ch)\n\t\tif src == nil { s.framesBad.Add(1); return }\n\t\tregion := *in\n\t\tregion.width,region.height = uint32(w),uint32(h)\n\t\tin = &region\n\t\tstride = C.int32_t(pitch)\n\t\t// The first usable frame', 1)
        pw = pw.replace('case packedRows &&', 'case outW != w || outH != h:\n\t\t\tbuf = make([]byte,n)\n\t\t\tResizeWindow(buf,outW,outH,src,w,h,pitch,in.swapRB,FillWindow.Load())\n\t\tcase packedRows &&', 1)
        pw = pw.replace('stride C.int32_t) {', 'stride C.int32_t, crop *C.struct_spa_meta_region) {', 1)
        pw = pw.replace('s.enqueueFrame(data, size, stride)', 's.enqueueFrame(data, size, stride, crop)')
        pw = pw.replace('frameCh chan []byte', 'gate *WindowGate\n\tframeCh chan []byte', 1)
        pw = pw.replace('func NewStream(fd int, nodeID uint32, width, height uint32) (*Stream, error) {', 'func NewStream(fd int, nodeID uint32, width, height uint32) (*Stream, error) {\n\treturn NewWindowStream(fd,nodeID,width,height,nil)\n}\n\nfunc NewWindowStream(fd int, nodeID uint32, width, height uint32, gate *WindowGate) (*Stream, error) {', 1)
        pw = pw.replace('kind:      "video",', 'kind:      "video",\n\t\tgate:      gate,', 1)
        pw = pw.replace('func (s *Stream) Stop() {', 'func (s *Stream) Stop() {\n\ts.gate.Stop()', 1)
        pw = pw.replace('src, w, h, pitch := WindowRegion', 'regionKey := [4]int{x,y,cw,ch}\n\t\tif cw == 0 && ch == 0 { regionKey[2],regionKey[3] = int(in.width),int(in.height) }\n\t\ts.gate.change(regionKey)\n\t\tsrc, w, h, pitch := WindowRegion', 1)
        pw = pw.replace('\n\t} else {\n\t\tbuf = make([]byte, int(size))', '\n\t\tif s.gate != nil { s.gate.Push(regionKey,buf,s.publishFrame); return }\n\t} else {\n\t\tbuf = make([]byte, int(size))', 1)
        pw = pw.replace('\n\ts.frameMu.RLock()', '\n\ts.publishFrame(buf)\n}\n\nfunc (s *Stream) publishFrame(buf []byte) {\n\ts.frameMu.RLock()', 1)
    if hashlib.sha256(pw.encode()).hexdigest() == "05d5d5c23834296f7880d5c915872e7849fcb4781b29f65aa8862820d5686c9f":
        pw = pw.replace(
            'static inline struct pw_stream * create_audio_stream(struct pw_core *core, const char *name, struct go_stream_data *data) {\n    struct pw_properties *props = d_pw_properties_new(\n                PW_KEY_MEDIA_TYPE, "Audio",\n                PW_KEY_MEDIA_CATEGORY, "Capture",\n                PW_KEY_STREAM_CAPTURE_SINK, "true",\n                NULL);',
            'static inline struct pw_stream * create_audio_stream(struct pw_core *core, const char *name, struct go_stream_data *data, const char *target, int capture_sink) {\n    struct pw_properties *props = (target != NULL && target[0] != \'\\0\')\n        ? d_pw_properties_new(\n                PW_KEY_MEDIA_TYPE, "Audio",\n                PW_KEY_MEDIA_CATEGORY, "Capture",\n                PW_KEY_TARGET_OBJECT, target,\n                capture_sink ? PW_KEY_STREAM_CAPTURE_SINK : NULL, capture_sink ? "true" : NULL,\n                NULL)\n        : d_pw_properties_new(\n                PW_KEY_MEDIA_TYPE, "Audio",\n                PW_KEY_MEDIA_CATEGORY, "Capture",\n                capture_sink ? PW_KEY_STREAM_CAPTURE_SINK : NULL, capture_sink ? "true" : NULL,\n                NULL);',
            1,
        )
        pw = pw.replace(
            'stream := C.create_audio_stream(s.core, name, s.cData)',
            'targetStr, captureSink := AudioTarget()\n\tvar cTarget *C.char\n\tif targetStr != "" {\n\t\tcTarget = C.CString(targetStr)\n\t\tdefer C.free(unsafe.Pointer(cTarget))\n\t}\n\tcapFlag := C.int(0)\n\tif captureSink {\n\t\tcapFlag = 1\n\t}\n\tstream := C.create_audio_stream(s.core, name, s.cData, cTarget, capFlag)',
            1,
        )
    if hashlib.sha256(pw.encode()).hexdigest() != "10765efd90623077f138f03816e6963bdd93bcebdea6376713d2f8aa9e505718":
        raise SystemExit("Unknown PipeWire input. Regenerate vendor.")
    region = (files / "window.go.in").read_bytes()
    if window.exists() and window.read_bytes() != region:
        raise SystemExit("Unexpected window adapter. Regenerate vendor.")
    # Upstream SeekFromStart refreshes the media ID and forces playback.
    cast_files = []
    for prefix, target, digest in (
        ("cast", "castprotocol/client.go", "69c86aff520320432cc2642bd4812650ac88128991dc0e560e1f1792f237698d"),
        ("cast_application", "castprotocol/v2/application/application.go", "fcbd034c3443d95d206e45daea5ab7230f100f8bc3dbe988f265b64d26226e17"),
    ):
        upstream = root / target
        if upstream.resolve() != upstream or hashlib.sha256(upstream.read_bytes()).hexdigest() != digest:
            raise SystemExit("Unexpected Cast sources. Regenerate the locked module.")
        for action in ("seek", "mixer"):
            name = f"{prefix}_{action}.go.in"
            overlay = upstream.with_name(f"gnomecast_{action}.go")
            contents = (files / name).read_bytes()
            if overlay.resolve() != overlay or (overlay.exists() and overlay.read_bytes() != contents):
                raise SystemExit("Unexpected Cast adapter. Regenerate the locked module.")
            cast_files.append((overlay, contents))
    for path, content in (*cast_files, (encoder_test, encoder_test_code), (wire, pw.encode()), (window, region), (prepare, pipeline), (encoder, plan.encode()), (adapter, code), (test, test_code), (source, modified)):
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
