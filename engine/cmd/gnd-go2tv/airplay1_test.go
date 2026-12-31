// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

const legacyFixture = "http://127.0.0.1:12345/movie.mp4"

func legacyTestRequest(server *httptest.Server) request {
	var req request
	req.Route = route{Protocol: "airplay", AirPlay1: true, Device: "test", Interface: "lo", Location: server.Listener.Addr().String()}
	req.Source.Kind = "file"
	return req
}

func TestAirPlay1Playback(t *testing.T) {
	for _, fallback := range []bool{false, true} {
		t.Run(fmt.Sprintf("scrub=%t", fallback), func(t *testing.T) {
			var mu sync.Mutex
			var id string
			var play, info, scrub, stop int
			var accepted atomic.Int32
			playing := make(chan struct{})
			srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				mu.Lock()
				defer mu.Unlock()
				sid := r.Header.Get("X-Apple-Session-ID")
				if sid == "" || (id != "" && sid != id) {
					t.Error("missing or changed session ID")
				}
				id = sid
				switch r.Method + " " + r.URL.Path {
				case "POST /play":
					play++
					data, err := io.ReadAll(r.Body)
					if err != nil || r.Header.Get("Content-Type") != "text/parameters" ||
						string(data) != "Content-Location: "+legacyFixture+"\r\nStart-Position: 0.000000\r\n" {
						t.Error("invalid play parameters")
					}
				case "GET /playback-info":
					info++
					if play != 1 || (!fallback && accepted.Load() != 1) {
						t.Error("premature status request")
					}
					if fallback {
						w.WriteHeader(http.StatusNotFound)
						return
					}
					w.Header().Set("Content-Type", "text/x-apple-plist+xml")
					io.WriteString(w, `<plist version="1.0"><dict><key>rate</key><real>1</real><key>position</key><real>0.5</real></dict></plist>`)
				case "GET /scrub":
					scrub++
					if !fallback || info != 1 {
						t.Error("unexpected scrub fallback")
					}
					if scrub <= 2 {
						select {
						case <-playing:
							t.Error("reported playing before progress")
						default:
						}
					}
					fmt.Fprintf(w, "duration: 20\r\nposition: %d\r\n", scrub)
				case "POST /stop":
					stop++
					select {
					case <-playing:
					default:
						t.Error("stopped before playback")
					}
				default:
					t.Error("unexpected request")
					w.WriteHeader(http.StatusBadRequest)
				}
			}))
			defer srv.Close()
			ctx, cancel := context.WithTimeout(t.Context(), 3*time.Second)
			defer cancel()
			go func() {
				select {
				case <-playing:
					cancel()
				case <-ctx.Done():
				}
			}()
			req := legacyTestRequest(srv)
			var err error
			if fallback {
				err = playAirPlay1(ctx, req, legacyFixture, playing, 20*time.Millisecond)
			} else {
				err = playAirPlay1Accepted(ctx, req, legacyFixture, playing, 20*time.Millisecond, func() error {
					accepted.Add(1)
					return nil
				})
			}
			if !errors.Is(err, context.Canceled) {
				t.Fatalf("expected cancellation, got %v", err)
			}
			mu.Lock()
			defer mu.Unlock()
			if play != 1 || stop != 1 || info < 1 || (fallback && scrub < 2) {
				t.Fatalf("play=%d info=%d scrub=%d stop=%d", play, info, scrub, stop)
			}
		})
	}
}

func TestAirPlay1RejectBeforeAcceptance(t *testing.T) {
	for _, code := range []int{401, 403, 407, 470, 307, 200} {
		t.Run(fmt.Sprint(code), func(t *testing.T) {
			var calls atomic.Int32
			srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				if calls.Add(1) != 1 || r.Method != "POST" || r.URL.Path != "/play" {
					t.Error("unexpected follow-up request")
					w.WriteHeader(400)
					return
				}
				if code == 307 {
					w.Header().Set("Location", "/redirected")
				}
				w.WriteHeader(code)
				if code == 200 {
					io.WriteString(w, strings.Repeat("x", (64<<10)+1))
				}
			}))
			defer srv.Close()
			ctx, cancel := context.WithTimeout(t.Context(), 2*time.Second)
			defer cancel()
			playing := make(chan struct{})
			err := playAirPlay1Accepted(ctx, legacyTestRequest(srv), legacyFixture, playing, time.Millisecond, func() error {
				t.Error("unexpected acceptance callback")
				return errors.New("rejected")
			})
			want := errLegacyControl
			if code >= 400 {
				want = errPair
			}
			if calls.Load() != 1 || !errors.Is(err, want) {
				t.Fatalf("calls=%d error=%v", calls.Load(), err)
			}
			select {
			case <-playing:
				t.Error("false playback confirmation")
			default:
			}
		})
	}
}

func TestLegacyRateControl(t *testing.T) {
	var paused atomic.Bool
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("X-Apple-Session-ID") != "unit" {
			t.Error("missing session")
		}
		switch r.Method + " " + r.URL.Path {
		case "POST /rate":
			switch r.URL.Query().Get("value") {
			case "0.000000":
				paused.Store(true)
			case "1.000000":
				paused.Store(false)
			default:
				t.Error("unexpected rate")
			}
		case "GET /playback-info":
			rate := 1
			if paused.Load() {
				rate = 0
			}
			fmt.Fprintf(w, "<plist><dict><key>rate</key><real>%d</real></dict></plist>", rate)
		default:
			t.Error("unexpected request")
		}
	}))
	defer srv.Close()
	v := legacyVideo{client: srv.Client(), endpoint: srv.URL, id: "unit"}
	for _, pause := range []bool{true, false} {
		ok, err := confirmRemote(t.Context(), pause, v.status, v.setPaused, time.Millisecond)
		if err != nil || !ok || paused.Load() != pause {
			t.Fatal(ok, err)
		}
	}
	v.rateKnown = false
	if v.setPaused(t.Context(), true) == nil {
		t.Fatal("accepted control without rate")
	}
}
