// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
)

func TestHTTPDiagnostics(t *testing.T) {
	const peer = "192.0.2.1"
	var missing *transportTrace
	if missing.httpFailure() != errHTTPUnreachable {
		t.Fatal("nil trace")
	}
	for _, tc := range []struct {
		name, host, method, path, span, data string
		hls                                  bool
		want                                 error
		events                               int
	}{
		{"foreign", "192.0.2.2", "GET", "/key/live.ts", "", "", false, errHTTPUnreachable, 0},
		{"head", peer, "HEAD", "/key/live.ts", "", "", false, errHTTPHeadOnly, 0},
		{"token", peer, "GET", "/other/live.ts", "", "", false, errHTTPRejected, 0},
		{"method", peer, "POST", "/key/live.ts", "", "", false, errHTTPRejected, 0},
		{"range", peer, "GET", "/key/live.ts", "bytes=3-", "", false, errHTTPRejected, 0},
		{"empty", peer, "GET", "/key/live.ts", "", "", false, errHTTPNoData, 1},
		{"sent", peer, "GET", "/key/live.ts", "", "bytes", false, errHTTPInterrupted, 2},
		{"playlist", peer, "GET", "/key/playlist.m3u8", "", "", true, errHTTPPlaylistOnly, 1},
		{"segment-denied", peer, "GET", "/key/segment_001.ts", "", "", true, errHTTPRejected, 0},
		{"hls-query", peer, "GET", "/key/playlist.m3u8?bad", "", "", true, errHTTPRejected, 0},
	} {
		t.Run(tc.name, func(t *testing.T) {
			trace := newTransportTrace()
			trace.listen(1234)
			<-trace.events
			var stream io.Reader = strings.NewReader(tc.data)
			var gate *legacyGate
			if tc.hls {
				stream = nil
				gate = &legacyGate{}
			}
			handler := gatedLiveHandler("/key/", peer, stream, "", func(error) {}, trace, gate)
			req := httptest.NewRequest(tc.method, tc.path, nil)
			req.RemoteAddr = tc.host + ":5432"
			req.Header.Set("Range", tc.span)
			handler(httptest.NewRecorder(), req)
			trace.stop()
			if got := trace.httpFailure(); got != tc.want || len(trace.events) != tc.events {
				t.Fatalf("diagnosis %v, events %d", got, len(trace.events))
			}
		})
	}
}

func TestHTTPDiagnosticsConcurrent(t *testing.T) {
	trace := newTransportTrace()
	trace.listen(1234)
	var group sync.WaitGroup
	for range 12 {
		group.Go(func() {
			trace.observe(false, false, false)
			trace.observe(true, true, true)
			trace.httpFailure()
		})
	}
	w := transportWriter{ResponseWriter: httptest.NewRecorder(), trace: trace, media: true}
	w.WriteHeader(http.StatusPartialContent)
	if _, err := w.Write(nil); err != nil {
		t.Fatal(err)
	}
	group.Wait()
	if trace.httpFailure() != errHTTPNoData {
		t.Fatal("empty body counted as media")
	}
	trace.stop()
	trace.advance(true)
	if trace.httpFailure() != errHTTPNoData {
		t.Fatal("late confirmation")
	}
}
