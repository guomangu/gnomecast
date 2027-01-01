// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"context"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"
)

type vlcTransport func(*http.Request) (*http.Response, error)

func (fn vlcTransport) RoundTrip(req *http.Request) (*http.Response, error) { return fn(req) }

func TestReceiverVLCSharedInput(t *testing.T) {
	var calls atomic.Int32
	body, src := io.Pipe()
	defer src.Close()
	stopped := make(chan struct{})
	r := &castReceiver{ctx: context.Background(), streams: make(map[string]*incomingStream), emit: func(message) {}}
	s := &incomingStream{Protocol: "cast", Live: true, ContentType: "video/x-matroska", SourceURL: "http://vlc.invalid/chromecast/1/stream", ID: "a"}
	r.setIncomingStream(s)
	defer s.cleanup()
	s.vlc.client = &http.Client{Transport: vlcTransport(func(req *http.Request) (*http.Response, error) {
		calls.Add(1)
		go func() { <-req.Context().Done(); body.Close(); close(stopped) }()
		return &http.Response{Body: body, StatusCode: 200}, nil
	})}
	r.handleRelayStream(httptest.NewRecorder(), httptest.NewRequest("HEAD", "/relay/stream/a.mkv", nil))
	if calls.Load() != 0 {
		t.Fatal("HEAD started VLC")
	}
	preview, leave := s.vlc.subscribe(r, s)
	defer leave()
	read := func(ch <-chan []byte, want string) {
		t.Helper()
		select {
		case b := <-ch:
			if string(b) != want {
				t.Fatalf("got %x want %x", b, want)
			}
		case <-time.After(time.Second):
			t.Fatal("reader stalled")
		}
	}
	const cluster = "\x1f\x43\xb6\x75\xff\xe7\x81\x00"
	for _, data := range []string{"init" + cluster + "older" + cluster + "old" + cluster[:2], cluster[2:] + "new"} {
		if _, err := io.WriteString(src, data); err != nil {
			t.Fatal(err)
		}
		read(preview, data)
	}
	tv, unsub := s.vlc.subscribe(r, s)
	defer unsub()
	read(tv, "init"+cluster+"old"+cluster+"new")
	leave()
	if _, err := io.WriteString(src, "more"); err != nil {
		t.Fatal(err)
	}
	read(tv, "more")
	if calls.Load() != 1 {
		t.Fatal("multiple GETs")
	}
	r.clearIncomingStream(s.ID, "stop")
	select {
	case <-stopped:
	case <-time.After(time.Second):
		t.Fatal("source not canceled")
	}
}

func TestReceiverFFmpegStartupFailure(t *testing.T) {
	dir := t.TempDir()
	if err := os.WriteFile(filepath.Join(dir, "ffmpeg"), []byte("#!/bin/sh\necho invalid-input >&2\nexit 7\n"), 0700); err != nil {
		t.Fatal(err)
	}
	t.Setenv("PATH", dir)
	done := make(chan error, 1)
	go func() {
		r := &castReceiver{}
		done <- r.relayLiveStream(context.Background(), "test", &incomingStream{ID: "test"}, route{Protocol: "airplay", AirPlay1: true, AirPlay1HLS: true}, "127.0.0.1", "", "av", false, make(chan struct{}))
	}()
	select {
	case err := <-done:
		if err == nil || !strings.Contains(err.Error(), "invalid-input") {
			t.Fatalf("lost stderr: %v", err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("FFmpeg waited twice")
	}
	b := boundedBuffer{max: 4}
	if n, err := b.Write(bytes.Repeat([]byte("ab"), 10)); n != 20 || err != nil || b.String() != "abab" {
		t.Fatal("short stderr write")
	}
}

// Generate an actual non-seekable MKV, join late, then probe both relay formats.
// No listener, device or persistent media is needed.
func TestReceiverMatroskaOutputs(t *testing.T) {
	ff, err := exec.LookPath("ffmpeg")
	if err != nil {
		t.Skip("ffmpeg unavailable")
	}
	probe, err := exec.LookPath("ffprobe")
	if err != nil {
		t.Skip("ffprobe unavailable")
	}
	encoder := pickRelayVideoEncoder(ff)
	if encoder[1] == "mpeg2video" {
		t.Skip("no H.264 encoder")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	t.Cleanup(cancel)
	args := []string{"-loglevel", "error", "-f", "lavfi", "-i", "testsrc2=size=160x90:rate=25", "-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-t", "4", "-g", "25", "-c:a", "aac"}
	args = append(args, encoder...)
	args = append(args, "-f", "matroska", "pipe:1")
	mkv, err := exec.CommandContext(ctx, ff, args...).Output()
	if err != nil {
		t.Fatal(err)
	}
	hub := newLiveBroadcaster()
	hub.mkv = &matroskaReplay{}
	for len(mkv) > 0 {
		n := min(313, len(mkv))
		hub.Write(mkv[:n])
		mkv = mkv[n:]
	}
	late, leave := hub.Subscribe()
	defer leave()
	if !hub.mkv.clustered {
		t.Fatal("missing Cluster")
	}
	data := <-late
	input := filepath.Join(t.TempDir(), "late.mkv")
	if err := os.WriteFile(input, data, 0600); err != nil {
		t.Fatal(err)
	}
	for _, format := range []string{"ts", "hls"} {
		for _, mode := range []string{"audio", "video", "av"} {
			t.Run(format+"-"+mode, func(t *testing.T) {
				t.Parallel()
				dir := ""
				if format == "hls" {
					dir = t.TempDir()
				}
				args := relayArgs(input, &incomingStream{Live: true, ContentType: "video/x-matroska"}, mode, true, encoder, dir)
				cmd := exec.CommandContext(ctx, ff, args...)
				var stderr bytes.Buffer
				cmd.Stderr = &stderr
				out, err := cmd.Output()
				if err != nil {
					t.Fatalf("%v %s", err, stderr.String())
				}
				media := "pipe:0"
				if dir != "" {
					media = filepath.Join(dir, "playlist.m3u8")
				}
				check := exec.CommandContext(ctx, probe, "-v", "error", "-show_entries", "stream=codec_name", "-of", "csv=p=0", media)
				check.Stdin = bytes.NewReader(out)
				result, err := check.CombinedOutput()
				if err != nil || bytes.Contains(result, []byte("h264")) != (mode != "audio") || bytes.Contains(result, []byte("aac")) != (mode != "video") {
					t.Fatalf("%v: %s", err, result)
				}
			})
		}
	}
}
