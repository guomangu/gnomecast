package main

import (
	"context"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestCastSubtitleShift(t *testing.T) {
	raw := []byte("WEBVTT\n\n00:00.500 --> 00:01.000\nété\n\n00:01.000 --> 01:00:02.000\nنص\n")
	if got := string(shiftVTT(raw, -1250)); got != "WEBVTT\n\n00:00:00.000 --> 01:00:00.750\nنص\n" {
		t.Fatal(got)
	}
	if got := string(shiftVTT(raw, 500)); !strings.Contains(got, "00:00:01.000 --> 00:00:01.500\nété") {
		t.Fatal(got)
	}
}

func TestCastSubtitleHandler(t *testing.T) {
	handler := castHandler(func(w http.ResponseWriter, _ *http.Request) { w.WriteHeader(202) }, "/movie", "/text.vtt", "127.0.0.1", []byte("WEBVTT\n"))
	for _, tc := range []struct {
		method, path string
		status       int
	}{
		{"GET", "/movie", 202}, {"GET", "/text.vtt", 200}, {"HEAD", "/text.vtt", 200}, {"OPTIONS", "/text.vtt", 204}, {"POST", "/text.vtt", 405}, {"GET", "/text.vtt?", 404}, {"GET", "/text%2evtt", 404}, {"GET", "/other", 404},
	} {
		r := httptest.NewRequest(tc.method, tc.path, nil)
		w := httptest.NewRecorder()
		handler(w, r)
		if w.Code != 404 {
			t.Fatal("wrong peer")
		}
		r.RemoteAddr = "127.0.0.1:1234"
		w = httptest.NewRecorder()
		handler(w, r)
		if w.Code != tc.status || tc.status < 300 && w.Header().Get("Access-Control-Allow-Origin") != "*" {
			t.Fatal(tc, w.Code)
		}
		if tc.status == 200 && ((tc.method == "GET") != (w.Body.String() == "WEBVTT\n")) {
			t.Fatal(tc)
		}
	}
}

func TestCastSubtitleFixture(t *testing.T) {
	root := os.Getenv("GND_MEDIA_FIXTURES")
	if root == "" {
		t.Skip("set GND_MEDIA_FIXTURES")
	}
	for _, sub := range []*subtitleSpec{{Track: 1, Burn: true}, {Path: filepath.Join(root, "légendes.srt"), Burn: true}} {
		text := castWebVTT(context.Background(), sourceSpec{Kind: "file", Path: filepath.Join(root, "deux pistes.mkv"), Subtitle: sub})
		if !strings.Contains(string(text), "été") || !strings.Contains(string(text), "اختبار") {
			t.Fatal("missing multilingual cues")
		}
	}
}
