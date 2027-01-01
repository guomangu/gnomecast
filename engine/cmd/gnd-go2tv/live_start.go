// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"errors"
	"sync/atomic"
	"time"
)

var errCapture = errors.New("desktop capture unavailable")
var errHTTPUnreachable = errors.New("receiver did not fetch live media")

var errPlayRejected = errors.New("live play request rejected")
var errPlayTimeout = errors.New("live play request timed out")
var errPlayFailed = errors.New("live play request failed")

type liveAcceptanceKey struct{}

// Accepted means the receiver acknowledged the command. It is neither
// proof of an HTTP fetch nor confirmation of the receiver's player state.
func markLiveAccepted(ctx context.Context) {
	if accepted, _ := ctx.Value(liveAcceptanceKey{}).(*atomic.Bool); accepted != nil {
		accepted.Store(true)
	}
}

func playCommandError(ctx context.Context, r request, err error) error {
	if r.Source.Kind != "desktop" {
		return err
	}
	return liveCommandError(ctx, err)
}

func liveCommandError(ctx context.Context, err error) error {
	if errors.Is(err, errPlayTimeout) || errors.Is(err, errPair) || errors.Is(err, errCapture) || errors.Is(err, errRoute) {
		return err
	}
	if ctx.Err() != nil {
		return ctx.Err()
	}
	var timed interface{ Timeout() bool }
	if errors.Is(err, context.DeadlineExceeded) || errors.As(err, &timed) && timed.Timeout() {
		return errPlayTimeout
	}
	return errPlayFailed
}

type pinPrompt = func(context.Context) (string, error)
type livePlayer func(context.Context, chan<- struct{}, pinPrompt) error

// A PLAYING acknowledgement alone is insufficient: some receivers report it
// before contacting the HTTP server. A playlist fetch is not a media fetch.
func superviseLive(parent context.Context, budget time.Duration, playing chan<- struct{}, media <-chan struct{}, failed, finished <-chan error, stopHTTP func(), ask pinPrompt, play livePlayer, traces ...*transportTrace) error {
	var trace *transportTrace
	if len(traces) > 0 {
		trace = traces[0]
	}
	var accepted atomic.Bool
	ctx, cancel := context.WithCancel(context.WithValue(parent, liveAcceptanceKey{}, &accepted))
	defer cancel()
	timer := time.NewTimer(budget)
	defer timer.Stop()
	deadline := time.Now().Add(budget)
	timeout := timer.C
	pairing := make(chan bool)
	ready := make(chan struct{})
	result := make(chan error, 1)
	var prompt pinPrompt
	if ask != nil {
		prompt = func(p context.Context) (string, error) {
			select {
			case pairing <- true:
			case <-ctx.Done():
				return "", ctx.Err()
			}
			pin, err := ask(p)
			select {
			case pairing <- false:
			case <-ctx.Done():
				return "", ctx.Err()
			}
			return pin, err
		}
	}
	go func() { result <- play(ctx, ready, prompt) }()
	// The worker owns the send side. Disable receives after the first signal.
	var receiver <-chan struct{} = ready
	var err error
	for err == nil {
		select {
		case <-ctx.Done():
			err = ctx.Err()
		case <-failed:
			err = trace.httpFailure()
		case <-finished:
			err = errCapture
		case e := <-result:
			if parent.Err() != nil {
				return parent.Err()
			}
			if e != nil {
				if errors.Is(e, errPair) || errors.Is(e, errCapture) || errors.Is(e, errRoute) || errors.Is(e, errPlayRejected) || errors.Is(e, errPlayFailed) || errors.Is(e, errPlayTimeout) {
					return e
				}
				if !accepted.Load() && receiver != nil {
					return liveCommandError(ctx, e)
				}
			}
			if media != nil {
				select {
				case <-media:
				default:
					return trace.httpFailure()
				}
			}
			return e
		case paused := <-pairing:
			if paused {
				budget = time.Until(deadline)
				timer.Stop()
				timeout = nil
			} else {
				deadline = time.Now().Add(budget)
				timer.Reset(budget)
				timeout = timer.C
			}
		case <-timeout:
			select {
			case <-receiver:
				receiver = nil
			default:
			}
			select {
			case <-media:
				media = nil
			default:
			}
			switch {
			case receiver == nil && media == nil:
				timeout = nil
			case receiver != nil && !accepted.Load():
				err = errPlayTimeout
			case media != nil:
				err = trace.httpFailure()
			default:
				err = errPlayTimeout
			}
		case <-media:
			media = nil
		case <-receiver:
			receiver = nil
		}
		if err == nil && playing != nil && receiver == nil && media == nil && ctx.Err() == nil {
			timer.Stop()
			timeout = nil
			close(playing)
			playing = nil
		}
	}
	cancel()
	stopHTTP()
	resultErr := <-result
	if parent.Err() != nil {
		return parent.Err()
	}
	if errors.Is(resultErr, errPair) || errors.Is(resultErr, errPlayRejected) {
		return resultErr
	}
	return err
}
