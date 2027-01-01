// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"context"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestReceiverLoungeRestart(t *testing.T) {
	for _, app := range []string{"YouTube", "YouTubeMusic"} {
		t.Run(app, func(t *testing.T) {
			r := &castReceiver{ctx: context.Background(), streams: map[string]*incomingStream{}, emit: func(message) {}}
			d := &dlnaReceiver{parent: r, loungeApps: map[string]*youtubeLoungeSession{}}
			call := func(method string) string {
				w := httptest.NewRecorder()
				d.handleDIALApp(w, httptest.NewRequest(method, "/apps/"+app, strings.NewReader("v=demo")))
				if w.Code >= 300 {
					t.Fatal(w.Code)
				}
				return w.Body.String()
			}
			call("POST")
			sess := d.getOrCreateLounge(app)
			original := r.getActiveStream()
			if original == nil || strings.HasPrefix(original.ContentType, "audio/") != (app == "YouTubeMusic") {
				t.Fatal("DIAL source")
			}
			sess.handleBCJSON([]byte(`[[1,["setPlaylist",{"videoId":"demo"}]],[2,["pause"]],[2,["play"]]]`))
			state, _, _ := r.streamState(original.ID)
			if r.getActiveStream() != original || state != "PAUSED_PLAYBACK" {
				t.Fatal("replayed event", state)
			}
			sess.screenID = "mock"
			sess.loungeToken = "do-not-publish"
			body := call("GET")
			if !strings.Contains(body, "mock") || strings.Contains(body, sess.loungeToken) {
				t.Fatal("DIAL metadata")
			}
			call("DELETE")
			call("POST")
			if r.getActiveStream() == original || r.getActiveStream() == nil || sess == d.getOrCreateLounge(app) {
				t.Fatal("stale session")
			}
			call("DELETE")
		})
	}
}
func TestReceiverMiracastPackets(t *testing.T) {
	ts := make([]byte, 188)
	ts[0] = 0x47
	header := []byte{0xb1, 33, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0, 3}
	raw := append(append(bytes.Clone(header), ts...), 0, 2)
	if !bytes.Equal(stripRTPHeaderIfPresent(raw), ts) || !bytes.Equal(stripRTPHeaderIfPresent(ts), ts) {
		t.Fatal("TS payload")
	}
	for _, p := range [][]byte{raw[:17], raw[:len(raw)-2], ts[:187], append(bytes.Clone(ts), make([]byte, 188)...)} {
		if len(stripRTPHeaderIfPresent(p)) > 0 {
			t.Fatal("corruption forwarded")
		}
	}
}
func TestReceiverWebStopOwner(t *testing.T) {
	r := &castReceiver{streams: map[string]*incomingStream{}, emit: func(message) {}}
	for _, ip := range []string{"192.0.2.1:10", "192.0.2.2:20"} {
		req := httptest.NewRequest("POST", "/api/cast-url", strings.NewReader(`{"url":"https://example.invalid/video.mp4"}`))
		req.RemoteAddr = ip
		r.handleAPICastURL(httptest.NewRecorder(), req)
	}
	req := httptest.NewRequest("POST", "/api/stop", nil)
	req.RemoteAddr = "192.0.2.1:11"
	r.handleAPIStop(httptest.NewRecorder(), req)
	if len(r.listStreams()) != 1 || r.getActiveStream().Sender != "192.0.2.2" {
		t.Fatal("unrelated Web stream stopped")
	}
}
