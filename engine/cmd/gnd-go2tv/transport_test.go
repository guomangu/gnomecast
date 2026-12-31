// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"errors"
	"go2tv.app/screencast/capture"
	"io"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"testing"
	"time"
)

func TestLiveTransportPhases(t *testing.T) {
	for _, format := range []string{"ts", "hls"} {
		t.Run(format, func(t *testing.T) {
			trace := newTransportTrace()
			var stream io.ReadCloser
			var dir string
			if format == "ts" {
				stream = io.NopCloser(strings.NewReader("video"))
			} else {
				dir = t.TempDir()
				for _, name := range []string{"playlist.m3u8", "segment_001.ts"} {
					if err := os.WriteFile(filepath.Join(dir, name), []byte("data"), 0600); err != nil {
						t.Fatal(err)
					}
				}
			}
			raw, stop, _, err := serveTracedLive(t.Context(), "127.0.0.1", "127.0.0.1", stream, dir, trace)
			if err != nil {
				t.Fatal(err)
			}
			defer stop()
			u, err := url.Parse(raw)
			if err != nil {
				t.Fatal(err)
			}
			expect := func(phase string) {
				t.Helper()
				select {
				case p := <-trace.events:
					if p.phase != phase || strconv.Itoa(p.port) != u.Port() {
						t.Fatal(p)
					}
				case <-time.After(time.Second):
					t.Fatal("missing", phase)
				}
			}
			client := http.Client{Timeout: time.Second}
			check := func(method, target, span string, status int) {
				t.Helper()
				req, err := http.NewRequest(method, target, nil)
				if err != nil {
					t.Fatal(err)
				}
				if span != "" {
					req.Header.Set("Range", span)
				}
				res, err := client.Do(req)
				if err != nil {
					t.Fatal(err)
				}
				defer res.Body.Close()
				if _, err = io.Copy(io.Discard, res.Body); err != nil || res.StatusCode != status {
					t.Fatalf("status %d, error %v", res.StatusCode, err)
				}
			}
			expect("listening")
			check("HEAD", raw, "", 200)
			check("GET", raw+"?bad", "", 404)
			check("GET", raw, "bytes=999-", 416)
			if len(trace.events) != 0 {
				t.Fatal("invalid request advanced transport")
			}
			check("GET", raw, "", 200)
			expect("requested")
			if format == "hls" {
				if len(trace.events) != 0 {
					t.Fatal("playlist counted as video")
				}
				segment := strings.TrimSuffix(raw, "playlist.m3u8") + "segment_001.ts"
				check("GET", segment, "bytes=0-1", 206)
				check("GET", segment, "", 200)
			}
			expect("sending")
			stop()
			trace.advance(true)
			if len(trace.events) != 0 {
				t.Fatal("duplicate or late event")
			}
		})
	}
}

type failedTransportWrite struct{ *httptest.ResponseRecorder }

func (failedTransportWrite) Write([]byte) (int, error) { return 0, errors.New("disconnected") }

func TestTransportFailureAndConcurrency(t *testing.T) {
	trace := newTransportTrace()
	trace.listen(12345)
	w := transportWriter{ResponseWriter: failedTransportWrite{httptest.NewRecorder()}, trace: trace, media: true}
	w.WriteHeader(200)
	if _, err := w.Write([]byte("test")); err == nil || len(trace.events) != 2 {
		t.Fatal("failed write counted")
	}
	var group sync.WaitGroup
	for range 32 {
		group.Go(func() { trace.advance(true) })
	}
	group.Wait()
	if len(trace.events) != 3 {
		t.Fatal("missing transition")
	}
}

func TestSendingEncoder(t *testing.T) {
	socks, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_STREAM, 0)
	if err != nil {
		t.Fatal(err)
	}
	defer syscall.Close(socks[1])
	release, err := capture.BindPortalWithEncoder(socks[0], 42, false, false, false, true)
	if err != nil {
		syscall.Close(socks[0])
		t.Fatal(err)
	}
	defer release()
	_, report := capture.DesktopEncoderOptions()
	report("libx264")
	trace := newTransportTrace()
	trace.listen(8765)
	trace.advance(true)
	release()
	for _, want := range []string{"", "", "libx264"} {
		select {
		case p := <-trace.events:
			if p.encoder != want {
				t.Fatal(p.phase, p.encoder)
			}
		default:
			t.Fatal("missing transport event")
		}
	}
}
