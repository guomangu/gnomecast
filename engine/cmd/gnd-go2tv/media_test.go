package main

import (
	"context"
	"net/http/httptest"
	"os"
	"testing"
)

func TestNumericRoute(t *testing.T) {
	for _, location := range []string{"example.org:8009", "8.8.8.8:8009", "192.0.2.3:8009", "127.0.0.2:8009", "192.168.1.2:0", "[::1]:80"} {
		if _, err := destination(route{Protocol: "cast", Device: "demo", Location: location, Interface: "en0"}); err == nil {
			t.Fatal(location)
		}
	}
	for _, protocol := range []string{"cast", "airplay", "dlna"} {
		loc := "192.168.1.10:8009"
		if protocol == "dlna" {
			loc = "http://192.168.1.10/path"
		}
		r := route{Protocol: protocol, Device: "demo", Location: loc, Interface: "en0"}
		if _, err := destination(r); err != nil {
			t.Fatal(err)
		}
		r.Interface = ""
		if _, err := destination(r); err == nil {
			t.Fatal("missing interface")
		}
	}
}

func TestPeerRestriction(t *testing.T) {
	f, err := os.CreateTemp(t.TempDir(), "test")
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	if _, err = f.WriteString("abcdef"); err != nil {
		t.Fatal(err)
	}
	info, err := f.Stat()
	if err != nil {
		t.Fatal(err)
	}
	handler := mediaHandler(f, info, "/token", "video/mp4", "192.0.2.1")
	for _, tc := range []struct {
		peer, path, method, span string
		status                   int
	}{
		{"192.0.2.1", "/token", "HEAD", "", 200},
		{"192.0.2.1", "/token", "GET", "bytes=1-3", 206},
		{"192.0.2.1", "/token", "GET", "bytes=7-", 416},
		{"192.0.2.2", "/token", "GET", "", 404},
		{"192.0.2.1", "/wrong", "GET", "", 404},
	} {
		rec := httptest.NewRecorder()
		req := httptest.NewRequest(tc.method, tc.path, nil)
		req.RemoteAddr = tc.peer + ":12345"
		req.Header.Set("Range", tc.span)
		handler(rec, req)
		if rec.Code != tc.status {
			t.Fatalf("%+v received %d", tc, rec.Code)
		}
	}
}

func TestPINChallenge(t *testing.T) {
	if !validPIN("0012") || validPIN("123") || validPIN("12ab") {
		t.Fatal("PIN syntax")
	}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	ch := make(chan challenge)
	go func() { q := <-ch; q.reply <- "0012" }()
	if pin, err := askForPIN(ctx, ch); err != nil || pin != "0012" {
		t.Fatal("PIN delivery")
	}
	cancel()
	if _, err := askForPIN(ctx, ch); err == nil {
		t.Fatal("cancellation")
	}
}
