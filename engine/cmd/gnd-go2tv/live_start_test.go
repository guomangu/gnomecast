// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"errors"
	"testing"
	"time"
)

func TestLiveReceiverCannotConfirmWithoutMedia(t *testing.T) {
	for _, playlist := range []bool{false, true} {
		trace := newTransportTrace()
		trace.listen(1234)
		if playlist {
			trace.advance(false)
		}
		playing := make(chan struct{})
		stopped := false
		err := superviseLive(t.Context(), 30*time.Millisecond, playing, trace.firstMedia, nil, nil, func() { stopped = true }, nil,
			func(ctx context.Context, ready chan<- struct{}, _ pinPrompt) error {
				close(ready)
				<-ctx.Done()
				return ctx.Err()
			})
		if !errors.Is(err, errHTTPUnreachable) || !stopped {
			t.Fatalf("error %v, stopped %t", err, stopped)
		}
		select {
		case <-playing:
			t.Fatal("false positive")
		default:
		}
	}
}

func TestLivePINExcludesUserWait(t *testing.T) {
	ctx, cancel := context.WithTimeout(t.Context(), 3*time.Second)
	defer cancel()
	trace := newTransportTrace()
	trace.listen(1234)
	playing := make(chan struct{})
	budget := 100 * time.Millisecond
	ask := func(p context.Context) (string, error) {
		select {
		case <-time.After(2 * budget):
			return "0012", nil
		case <-p.Done():
			return "", p.Err()
		}
	}
	err := superviseLive(ctx, budget, playing, trace.firstMedia, nil, nil, trace.stop, ask,
		func(ctx context.Context, ready chan<- struct{}, pin pinPrompt) error {
			value, e := pin(ctx)
			if e != nil || value != "0012" {
				return errors.New("PIN interrupted")
			}
			trace.advance(true)
			close(ready)
			select {
			case <-playing:
			case <-ctx.Done():
				return ctx.Err()
			}
			select {
			case <-time.After(2 * budget):
				return nil
			case <-ctx.Done():
				return ctx.Err()
			}
		})
	if err != nil {
		t.Fatal(err)
	}
}

func TestLiveCancelDuringPIN(t *testing.T) {
	ctx, cancel := context.WithCancel(t.Context())
	defer cancel()
	err := superviseLive(ctx, time.Second, make(chan struct{}), make(chan struct{}), nil, nil, func() {},
		func(p context.Context) (string, error) { cancel(); <-p.Done(); return "", p.Err() },
		func(ctx context.Context, _ chan<- struct{}, pin pinPrompt) error { _, err := pin(ctx); return err })
	if !errors.Is(err, context.Canceled) {
		t.Fatal(err)
	}
}

func TestLiveBytesAloneCannotConfirm(t *testing.T) {
	media := make(chan struct{})
	close(media)
	playing := make(chan struct{})
	err := superviseLive(t.Context(), 30*time.Millisecond, playing, media, nil, nil, func() {}, nil,
		func(ctx context.Context, _ chan<- struct{}, _ pinPrompt) error { <-ctx.Done(); return ctx.Err() })
	if err == nil || errors.Is(err, errHTTPUnreachable) {
		t.Fatal(err)
	}
	select {
	case <-playing:
		t.Fatal("playing without receiver")
	default:
	}
}

func TestLivePlayBeforeReady(t *testing.T) {
	for _, tc := range []struct {
		name         string
		accepted     bool
		result, want error
	}{
		{"no-response", false, nil, errPlayTimeout},
		{"rejected", false, errPlayRejected, errPlayRejected},
		{"failed", false, errPlayFailed, errPlayFailed},
		{"accepted-no-media", true, nil, errHTTPUnreachable},
	} {
		t.Run(tc.name, func(t *testing.T) {
			trace := newTransportTrace()
			trace.listen(1234)
			playing := make(chan struct{})
			err := superviseLive(t.Context(), 100*time.Millisecond, playing, trace.firstMedia,
				nil, nil, trace.stop, nil,
				func(ctx context.Context, _ chan<- struct{}, _ pinPrompt) error {
					if tc.accepted {
						markLiveAccepted(ctx)
					}
					if tc.result != nil {
						return tc.result
					}
					<-ctx.Done()
					return ctx.Err()
				}, trace)
			if !errors.Is(err, tc.want) {
				t.Fatalf("got %v, want %v", err, tc.want)
			}
			select {
			case <-playing:
				t.Fatal("playing before receiver readiness")
			default:
			}
		})
	}
}
