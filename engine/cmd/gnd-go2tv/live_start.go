// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"errors"
	"time"
)

var errCapture = errors.New("desktop capture unavailable")
var errHTTPUnreachable = errors.New("receiver did not fetch live media")

type pinPrompt = func(context.Context) (string, error)
type livePlayer func(context.Context, chan<- struct{}, pinPrompt) error

// A PLAYING acknowledgement alone is insufficient: some receivers report it
// before contacting the HTTP server. A playlist fetch is not a media fetch.
func superviseLive(parent context.Context, budget time.Duration, playing chan<- struct{}, media <-chan struct{}, failed, finished <-chan error, stopHTTP func(), ask pinPrompt, play livePlayer) error {
	ctx, cancel := context.WithCancel(parent)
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
			err = errHTTPUnreachable
		case <-finished:
			err = errCapture
		case e := <-result:
			if e == nil && media != nil && ctx.Err() == nil {
				return errHTTPUnreachable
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
			if media != nil {
				err = errHTTPUnreachable
			} else {
				err = errors.New("live playback not confirmed")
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
	<-result
	return err
}
