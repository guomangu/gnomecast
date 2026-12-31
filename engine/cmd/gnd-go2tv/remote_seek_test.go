package main

import (
	"context"
	"errors"
	"math"
	"testing"
	"time"

	"go2tv.app/go2tv/v3/castprotocol"
)

func TestRemoteSeekBounds(t *testing.T) {
	for _, bad := range []float64{-1, math.NaN(), math.Inf(1), 1e19} {
		if remoteMillis(bad) != -1 {
			t.Fatal(bad)
		}
	}
	ctx := context.WithValue(t.Context(), progressKey{}, make(chan mediaProgress, 8))
	calls := 0
	p := remoteProgress{seek: func(context.Context, int64, bool) error { calls++; return nil }}
	status := func(c context.Context) (string, string, error) {
		p.update(c, 1.234, 100, 80, true)
		return "PAUSED", "", nil
	}
	for _, tc := range []struct {
		target int64
		paused bool
	}{{-1, true}, {80000, true}, {100000, true}, {2000, false}} {
		if ok, _ := p.confirm(ctx, status, tc.target, tc.paused); ok {
			t.Fatal(tc)
		}
	}
	if ok, _ := p.confirm(t.Context(), status, 5000, true); ok {
		t.Fatal("no opt-in")
	}
	if ok, err := p.confirm(ctx, func(context.Context) (string, string, error) { return "", "", errReplaced }, 5000, true); ok || !errors.Is(err, errReplaced) {
		t.Fatal(ok, err)
	}
	if calls != 0 || p.position != 1234 {
		t.Fatal(calls, p.position)
	}
	short, cancel := context.WithTimeout(ctx, 20*time.Millisecond)
	defer cancel()
	if ok, _ := p.confirm(short, status, 25000, true); ok || calls != 1 {
		t.Fatal("unconfirmed seek")
	}
}

type seekCast struct {
	castDouble
	position float32
	paused   bool
	session  int
}

func (c *seekCast) GetStatus() (*castprotocol.CastStatus, error) {
	c.polls++
	state := "PLAYING"
	if c.polls > 1 {
		state = "PAUSED"
	}
	return &castprotocol.CastStatus{MediaSessionID: 42, PlayerState: state, CurrentTime: c.position, Duration: 100, StreamType: "BUFFERED"}, nil
}
func (c *seekCast) SeekSession(id int, ms int64, paused bool) error {
	c.session = id
	c.paused = paused
	c.position = float32(ms) / 1000
	return nil
}

func TestRemoteCastSeekPaused(t *testing.T) {
	base, cancel := context.WithTimeout(t.Context(), 2*time.Second)
	defer cancel()
	progress := make(chan mediaProgress, 16)
	ctx, commands := withFileControls(context.WithValue(base, progressKey{}, progress))
	c := &seekCast{castDouble: castDouble{&fakeRemote{}}}
	r := request{Route: route{Protocol: "cast", Device: "test", Interface: "dummy0", Location: "169.254.1.2:9001"}, Source: sourceSpec{Kind: "file"}}
	a := remoteAdapters{interval: time.Second, cast: func(string) (castSession, error) { return c, nil }}
	done := make(chan error, 1)
	playing := make(chan struct{})
	go func() { done <- a.play(ctx, r, testRemoteURL, "video/mp4", playing, nil, &pairCache{}) }()
	select {
	case <-playing:
	case <-ctx.Done():
		t.Fatal("not started")
	}
	cmd := fileCommand{Seek: true, Pause: true, PositionMS: 12375, result: make(chan bool, 1), confirmed: make(chan mediaProgress, 1)}
	select {
	case commands <- cmd:
	case <-ctx.Done():
		t.Fatal("dispatch")
	}
	select {
	case ok := <-cmd.result:
		if !ok {
			t.Fatal("refused")
		}
	case <-ctx.Done():
		t.Fatal("timeout")
	}
	cancel()
	if err := <-done; !errors.Is(err, context.Canceled) {
		t.Fatal(err)
	}
	if !c.paused || c.session != 42 || !c.stopped {
		t.Fatal("wrong session or state")
	}
	select {
	case got := <-cmd.confirmed:
		if got.position != 12375 || got.duration != 100000 || !got.seekable {
			t.Fatal(got)
		}
	default:
		t.Fatal("missing confirmation")
	}
}
