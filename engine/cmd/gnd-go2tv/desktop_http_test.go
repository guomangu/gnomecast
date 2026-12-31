// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func requestLive(t *testing.T, method, url, wantRange string, status int) (string, http.Header) {
	t.Helper()
	req, err := http.NewRequest(method, url, nil)
	if err != nil {
		t.Fatal(err)
	}
	if wantRange != "" {
		req.Header.Set("Range", wantRange)
	}
	resp, err := (&http.Client{Timeout: 3 * time.Second}).Do(req)
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(resp.Body)
	if err != nil || resp.StatusCode != status {
		t.Fatalf("status=%d err=%v", resp.StatusCode, err)
	}
	return string(body), resp.Header
}

func TestLiveTS(t *testing.T) {
	url, stop, done, err := serveLive(t.Context(), "127.0.0.1", "127.0.0.1", io.NopCloser(strings.NewReader("packets")), "")
	if err != nil {
		t.Fatal(err)
	}
	defer stop()
	_, headers := requestLive(t, "HEAD", url, "", 200)
	if headers.Get("Content-Length") != "" || headers.Get("Accept-Ranges") != "none" {
		t.Fatal(headers)
	}
	requestLive(t, "GET", url, "bytes=1-2", 416)
	requestLive(t, "POST", url, "", 405)
	requestLive(t, "GET", url+"?probe", "", 404)
	requestLive(t, "GET", strings.Replace(url, "live.ts", "other.ts", 1), "", 404)
	select {
	case <-done:
		t.Fatal("probe consumed TS")
	default:
	}
	body, headers := requestLive(t, "GET", url, "bytes=0-", 200)
	if body != "packets" || headers.Get("Content-Length") != "" || headers.Get("Content-Type") != "video/mp2t" {
		t.Fatal(body, headers)
	}
	select {
	case err := <-done:
		if err != io.EOF {
			t.Fatal(err)
		}
	case <-time.After(time.Second):
		t.Fatal("missing EOF")
	}
	requestLive(t, "GET", url, "", 409)
	stop()
	if resp, err := http.Get(url); err == nil {
		resp.Body.Close()
		t.Fatal("listener still active")
	}
}

func TestLiveHLS(t *testing.T) {
	dir := t.TempDir()
	for name, content := range map[string]string{"playlist.m3u8": "#EXTM3U\nsegment_000.ts\n", "segment_000.ts": "segment", "private": "hidden"} {
		if err := os.WriteFile(filepath.Join(dir, name), []byte(content), 0600); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.Symlink("private", filepath.Join(dir, "segment_001.ts")); err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithCancel(t.Context())
	defer cancel()
	var last string
	for range 2 {
		url, stop, _, err := serveLive(ctx, "127.0.0.1", "127.0.0.1", nil, dir)
		if err != nil {
			t.Fatal(err)
		}
		defer stop()
		prefix := strings.TrimSuffix(url, "playlist.m3u8")
		token := strings.Split(prefix, "/")[3]
		if len(token) != 48 || token == last {
			t.Fatal("unexpected token")
		}
		last = token
		playlist, headers := requestLive(t, "GET", url, "", 200)
		if !strings.Contains(playlist, "segment_000.ts") || headers.Get("Cache-Control") != "no-store" {
			t.Fatal(playlist, headers)
		}
		segment, _ := requestLive(t, "GET", prefix+"segment_000.ts", "bytes=0-2", 206)
		if segment != "seg" {
			t.Fatal(segment)
		}
		for _, name := range []string{"", "private", "playlist.m3u8.tmp", "segment_001.ts", "%73egment_000.ts", "../private", "segment_000.ts?"} {
			requestLive(t, "GET", prefix+name, "", 404)
		}
	}
	cancel()
	if _, _, _, err := serveLive(ctx, "127.0.0.1", "127.0.0.1", nil, dir); err == nil {
		t.Fatal("cancelled start")
	}
}

func TestLivePeer(t *testing.T) {
	handler := liveHandler("/token/", "127.0.0.1", strings.NewReader("hidden"), "", func(error) {})
	req := httptest.NewRequest("GET", "/token/live.ts", nil)
	req.RemoteAddr = "127.0.0.2:1234"
	w := httptest.NewRecorder()
	handler(w, req)
	if w.Code != 404 {
		t.Fatal(w.Code)
	}
	for _, local := range []string{"", "0.0.0.0", "::", "127.0.0.2", "192.0.2.1"} {
		if _, _, _, err := serveLive(t.Context(), local, "127.0.0.1", nil, t.TempDir()); err == nil {
			t.Fatal("invalid address accepted")
		}
	}
}

func TestLegacyPlaylistBeforeAcceptance(t *testing.T) {
	gate := &legacyGate{ready: make(chan struct{})}
	trace := newTransportTrace()
	url, stop, _, err := serveGatedLive(t.Context(), "127.0.0.1", "127.0.0.1", nil, "", trace, gate)
	if err != nil {
		t.Fatal(err)
	}
	defer stop()
	body, _ := requestLive(t, "GET", url, "", 200)
	if !strings.HasPrefix(body, "#EXTM3U") || strings.Contains(body, ".ts") {
		t.Fatal("unexpected bootstrap playlist")
	}
	segment := strings.TrimSuffix(url, "playlist.m3u8") + "segment_000.ts"
	requestLive(t, "GET", segment, "", 404)
	select {
	case <-trace.firstMedia:
		t.Fatal("preflight counted as media")
	default:
	}
	gate.accepted.Store(true)
	gate.dir = t.TempDir()
	if err := os.WriteFile(filepath.Join(gate.dir, "segment_000.ts"), []byte("synthetic"), 0600); err != nil {
		t.Fatal(err)
	}
	close(gate.ready)
	body, _ = requestLive(t, "GET", segment, "", 200)
	if body != "synthetic" {
		t.Fatal("wrong segment")
	}
	select {
	case <-trace.firstMedia:
	case <-time.After(time.Second):
		t.Fatal("media unconfirmed")
	}
}
