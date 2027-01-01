// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"bytes"
	"context"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/textproto"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"

	"go2tv.app/go2tv/v3/airplay"
	"howett.net/plist"
)

type airPipe struct{ net.Conn }

func (l *airPipe) Accept() (net.Conn, error) {
	if l.Conn == nil {
		return nil, net.ErrClosed
	}
	c := l.Conn
	l.Conn = nil
	return c, nil
}
func (l *airPipe) Close() error   { return nil }
func (l *airPipe) Addr() net.Addr { return &net.TCPAddr{IP: net.IPv4(127, 0, 0, 1)} }
func testAirPipe(t *testing.T, emit func(message)) net.Conn {
	cl, srv := net.Pipe()
	cl.SetDeadline(time.Now().Add(5 * time.Second))
	r := &castReceiver{streams: map[string]*incomingStream{}, ctx: context.Background(), emit: emit}
	a := newAirPlayReceiver(r)
	mux := http.NewServeMux()
	a.registerRoutes(mux)
	server := http.Server{Handler: a.serve(mux), ConnContext: a.bind}
	go server.Serve(newRTSPHTTPListener(&airPipe{srv}))
	t.Cleanup(func() { cl.Close(); server.Close() })
	return cl
}
func TestAirControlEncryptedTransition(t *testing.T) {
	c := testAirPipe(t, func(message) {})
	call := func(method, path string, b []byte) []byte {
		t.Helper()
		raw := fmt.Sprintf("%s %s RTSP/1.0\r\nCSeq: 7\r\nX-Apple-HKP: 4\r\nContent-Length: %d\r\n\r\n", method, path, len(b))
		if _, err := c.Write(append([]byte(raw), b...)); err != nil {
			t.Fatal(err)
		}
		br := bufio.NewReader(c)
		status, err := br.ReadString('\n')
		if err != nil || !strings.HasPrefix(status, "RTSP/1.0 200") {
			t.Fatal(status, err)
		}
		h, err := textproto.NewReader(br).ReadMIMEHeader()
		if err != nil || h.Get("CSeq") != "7" {
			t.Fatal(h, err)
		}
		n, err := strconv.Atoi(h.Get("Content-Length"))
		if err != nil {
			t.Fatal(err)
		}
		out := make([]byte, n)
		if _, err := io.ReadFull(br, out); err != nil {
			t.Fatal(err)
		}
		return out
	}
	res := hapDecode(call("POST", "/pair-setup", []byte{0, 1, 0, 6, 1, 1, 19, 1, 16}))
	pub, proof, want, key := transientClientProof(t, res[2], res[3])
	res = hapDecode(call("POST", "/pair-setup", hapReply(3, hapField(3, pub), hapField(4, proof))))
	if !bytes.Equal(res[4], want) {
		t.Fatal("invalid M4")
	}
	var err error
	c, err = newHAPChannel(c, key, "Control", "Read", "Write")
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 3; i++ {
		var info map[string]any
		if _, err := plist.Unmarshal(call("GET", "/info", nil), &info); err != nil {
			t.Fatal(err)
		}
		if len(info["pk"].([]byte)) != 32 {
			t.Fatal("identity")
		}
	}
}
func TestAirControlVideo(t *testing.T) {
	r := &castReceiver{streams: map[string]*incomingStream{}, emit: func(message) {}}
	s := &airControlSession{owner: newAirPlayReceiver(r), secret: make([]byte, 32), video: true}
	send := func(kind string, rate int) {
		inner, _ := plist.Marshal(map[string]any{"type": kind, "rate": rate, "item": map[string]any{"uuid": "a", "Content-Location": "http://example.invalid/film.m3u8"}}, plist.BinaryFormat)
		raw, _ := plist.Marshal(map[string]any{"params": map[string]any{"data": inner}}, plist.BinaryFormat)
		w := httptest.NewRecorder()
		s.command(w, httptest.NewRequest("POST", "/command", bytes.NewReader(raw)))
		if w.Code != 200 {
			t.Fatal(w.Code)
		}
	}
	send("insertPlayQueueItem", 1)
	original := r.getActiveStream()
	send("insertPlayQueueItem", 1)
	if original == nil || original != r.getActiveStream() || !original.Live {
		t.Fatal("duplicate item")
	}
	send("setRate", 0)
	if s.state != "paused" {
		t.Fatal("pause")
	}
	send("setRate", 1)
	if s.state != "playing" {
		t.Fatal("play")
	}
	send("removePlayQueueItem", 0)
	if r.getActiveStream() != nil {
		t.Fatal("leak")
	}
}
func TestRAOPMedia(t *testing.T) {
	ff, err := exec.LookPath("ffmpeg")
	if err != nil {
		t.Skip("no ffmpeg")
	}
	for _, compressed := range []bool{false, true} {
		p, err := parseRAOP("a=rtpmap:96 L16/44100/2\r\n")
		if err != nil {
			t.Fatal(err)
		}
		if compressed {
			p, err = apAudioParams(352, 44100, 2, 0x40000, make([]byte, 32))
			if err != nil {
				t.Fatal(err)
			}
		}
		a := raopStream{params: p, running: true, hub: newLiveBroadcaster()}
		ch, end := a.hub.Subscribe()
		var input, want bytes.Buffer
		input.Write(p.header())
		for i := 0; i < 20; i++ {
			pcm := make([]byte, 352*4)
			for j := 0; j < len(pcm); j += 2 {
				binary.BigEndian.PutUint16(pcm[j:], uint16(i*700+j))
			}
			want.Write(pcm)
			data := pcm
			pkt := make([]byte, 12)
			pkt[0] = 128
			pkt[1] = 96
			binary.BigEndian.PutUint16(pkt[2:], uint16(65530+i))
			binary.BigEndian.PutUint32(pkt[4:], uint32(352*i))
			if compressed {
				frame := []byte{32, 0, 2}
				for _, x := range pcm {
					frame[len(frame)-1] |= x >> 7
					frame = append(frame, x<<1)
				}
				frame[len(frame)-1] |= 1
				frame = append(frame, 192)
				nonce := make([]byte, 12)
				binary.LittleEndian.PutUint64(nonce[4:], uint64(i))
				data = append(p.aead.Seal(nil, nonce, frame, pkt[4:]), nonce[4:]...)
				bad := append(bytes.Clone(pkt), data...)
				bad[14] ^= 1
				if a.packet(bad) {
					t.Fatal("bad tag")
				}
			}
			pkt = append(pkt, data...)
			if !a.packet(pkt) || a.packet(pkt) {
				t.Fatal("sequence", i)
			}
			input.Write(<-ch)
		}
		end()
		cmd := exec.Command(ff, "-v", "error", "-i", "pipe:0", "-f", "s16be", "pipe:1")
		cmd.Stdin = &input
		var log bytes.Buffer
		cmd.Stderr = &log
		out, err := cmd.Output()
		if err != nil || !bytes.Equal(out, want.Bytes()) {
			t.Fatalf("ALAC %v %v %d bytes: %s", compressed, err, len(out), log.String())
		}
	}
}

func TestRAOPReordering(t *testing.T) {
	p, err := parseRAOP("a=rtpmap:96 AppleLossless\r\na=fmtp:96 352 0 16 40 10 14 2 255 0 0 44100")
	if err != nil || !p.alac || p.spf != 352 {
		t.Fatal(p, err)
	}
	if _, err := parseRAOP("a=rtpmap:96 L16/44100/2\r\na=rsaaeskey:unsupported"); err == nil {
		t.Fatal("encrypted input accepted")
	}
	a := raopStream{params: p, running: true, hub: newLiveBroadcaster()}
	defer a.close()
	ch, end := a.hub.Subscribe()
	defer end()
	for _, n := range []byte{1, 3, 2, 4, 6} {
		b := []byte{128, 96, 0, n, 0, 0, 0, n, 1, 2, 3, 4, n}
		if !a.packet(b) {
			t.Fatal(n)
		}
	}
	for _, n := range []byte{1, 2, 3, 4, 6} {
		select {
		case b := <-ch:
			if b[len(b)-1] != n {
				t.Fatal(n, b)
			}
		case <-time.After(time.Second):
			t.Fatal("stalled", n)
		}
	}
}

func TestReceiverIndependentControls(t *testing.T) {
	var controls []message
	r := &castReceiver{streams: map[string]*incomingStream{}, emit: func(m message) {
		if m["event"] == "incoming_control" {
			controls = append(controls, m)
		}
	}}
	r.setIncomingStream(&incomingStream{ID: "one", Protocol: "dlna"})
	r.setIncomingStream(&incomingStream{ID: "two", Protocol: "cast"})
	d := &dlnaReceiver{parent: r, streamID: "one"}
	send := func(action string) {
		req := httptest.NewRequest("POST", "/dlna", strings.NewReader(""))
		req.Header.Set("SOAPAction", action)
		d.handleAVTransportControl(httptest.NewRecorder(), req)
	}
	send("Pause")
	state, _, _ := r.streamState("two")
	if state != "PLAYING" || len(controls) != 1 || controls[0]["stream_id"] != "one" {
		t.Fatal(state, controls)
	}
	send("Stop")
	send("Stop")
	newAirPlayReceiver(r).handleStop(httptest.NewRecorder(), httptest.NewRequest("POST", "/stop", nil))
	r.handleAPIStop(httptest.NewRecorder(), httptest.NewRequest("POST", "/api/stop", nil))
	if len(r.listStreams()) != 1 || r.getActiveStream().ID != "two" {
		t.Fatal("unrelated stream stopped")
	}
}

// A real compressed ALAC encoder exercises the codec cookie, not only
// the literal-sample frames produced by the bundled sender.
func TestRAOPCompressedALAC(t *testing.T) {
	ff, err := exec.LookPath("ffmpeg")
	if err != nil {
		t.Skip("no FFmpeg")
	}
	probe, err := exec.LookPath("ffprobe")
	if err != nil {
		t.Skip("no FFprobe")
	}
	raw := make([]byte, 4*4096*3)
	for i := 0; i < len(raw); i += 2 {
		binary.LittleEndian.PutUint16(raw[i:], uint16(i%4096))
	}
	file := filepath.Join(t.TempDir(), "packets.m4a")
	enc := exec.Command(ff, "-v", "error", "-f", "s16le", "-ar", "44100", "-ac", "2", "-i", "pipe:0", "-c:a", "alac", file)
	enc.Stdin = bytes.NewReader(raw)
	if b, err := enc.CombinedOutput(); err != nil {
		t.Fatal(err, string(b))
	}
	pkt, err := exec.Command(probe, "-v", "error", "-show_entries", "packet=pos,size", "-of", "json", file).Output()
	if err != nil {
		t.Fatal(err)
	}
	var index struct{ Packets []struct{ Pos, Size string } }
	if err := json.Unmarshal(pkt, &index); err != nil {
		t.Fatal(err)
	}
	src, err := os.ReadFile(file)
	if err != nil {
		t.Fatal(err)
	}
	p, err := parseRAOP("a=rtpmap:96 AppleLossless\na=fmtp:96 4096 0 16 40 10 14 2 255 0 0 44100")
	if err != nil {
		t.Fatal(err)
	}
	var input bytes.Buffer
	input.Write(p.header())
	for i, f := range index.Packets {
		offset, _ := strconv.Atoi(f.Pos)
		size, _ := strconv.Atoi(f.Size)
		if size <= 0 || offset < 0 || offset+size > len(src) {
			t.Fatal(f)
		}
		input.Write(audioCluster(uint64(i*4096*1000/44100), src[offset:offset+size]))
	}
	dec := exec.Command(ff, "-v", "error", "-i", "pipe:0", "-f", "s16le", "pipe:1")
	dec.Stdin = &input
	output, err := dec.Output()
	if err != nil || !bytes.Equal(raw, output) {
		t.Fatalf("ALAC roundtrip %d/%d: %v", len(output), len(raw), err)
	}
}

// The full socket test remains in the mandatory suite even when the local
// sandbox only allows the in-memory tests above.
func TestAirPlayReceiverLoopback(t *testing.T) {
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	r, err := newCastReceiver(ctx, receiverConfig{Interface: "lo", EnableAirPlay: true, DisableMDNS: true, Name: "Test"}, func(message) {})
	if err != nil {
		t.Fatal(err)
	}
	defer r.Close()
	addr := net.JoinHostPort(r.ip, strconv.Itoa(r.httpPort))
	auth := airplay.Auth{Transient: true}
	video, err := airplay.Dial(ctx, addr, auth, airplay.Options{})
	if err != nil {
		t.Fatal(err)
	}
	defer video.Close()
	const media = "http://127.0.0.1:9999/test.mp4"
	if err := video.Play(ctx, media, airplay.PlayOptions{}); err != nil {
		t.Fatal(err)
	}
	if err := video.WaitStarted(ctx); err != nil {
		t.Fatal(err)
	}
	first := r.getActiveStream()
	if first == nil || first.SourceURL != media {
		t.Fatal("video URL not queued")
	}
	audio, err := airplay.DialAudio(ctx, addr, auth, airplay.Options{})
	if err != nil {
		t.Fatal(err)
	}
	defer audio.Close()
	stream := r.getActiveStream()
	if stream == nil || stream.liveHub == nil || stream == first {
		t.Fatal("missing audio session")
	}
	ch, end := stream.liveHub.Subscribe()
	defer end()
	if b := <-ch; !bytes.HasPrefix(b, []byte{0x1a, 0x45, 0xdf, 0xa3}) {
		t.Fatal("missing Matroska header")
	}
	if err := audio.Play(ctx, io.NopCloser(bytes.NewReader(make([]byte, 44100*4))), airplay.AudioOptions{}); err != nil {
		t.Fatal(err)
	}
	select {
	case b := <-ch:
		if !bytes.HasPrefix(b, clusterID) {
			t.Fatal("missing ALAC cluster")
		}
	case <-ctx.Done():
		t.Fatal(ctx.Err())
	}
	if r.getStreamByID(first.ID) != first {
		t.Fatal("audio displaced video")
	}
}
