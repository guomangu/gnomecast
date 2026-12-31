// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"time"
)

type controlKey struct{}

// Each file monitor receives its own queue through the session context.
// No channel is shared with a later generation or a desktop transport.
type fileCommand struct {
	Pause, Seek bool
	Mixer       string
	Volume      float64
	Mute        bool
	mixed       chan mixerState
	PositionMS  int64
	confirmed   chan mediaProgress
	result      chan bool
}

func (c fileCommand) Finish(ok bool) {
	// Buffered so a stop or EOF never strands a receiver goroutine.
	select {
	case c.result <- ok:
	default:
	}
}

func withFileControls(ctx context.Context) (context.Context, chan fileCommand) {
	queue := make(chan fileCommand)
	return context.WithValue(ctx, controlKey{}, queue), queue
}

func fileControls(ctx context.Context) <-chan fileCommand {
	queue, _ := ctx.Value(controlKey{}).(chan fileCommand)
	return queue
}

type pendingControl struct {
	command  fileCommand
	dispatch chan fileCommand
	expiry   <-chan time.Time
}

func (p *pendingControl) beginMeasured(r, active request, state string, desktop bool, queue chan fileCommand, latest mediaProgress, mixer mixerState) string {
	var cmd fileCommand
	switch {
	case desktop:
		return "UNAVAILABLE"
	case queue == nil || active.Session == "" || r.Session != active.Session || r.Generation != active.Generation:
		return "STALE_SESSION"
	case p.command.result != nil:
		return "BUSY"
	case r.Op == "volume" || r.Op == "mute":
		if state != "playing" && state != "paused" {
			return "INVALID_STATE"
		}
		if !active.Mixer {
			return "UNAVAILABLE"
		}
		if problem := mixer.prepare(r, &cmd); problem != "" {
			return problem
		}
	case r.Op == "seek":
		if state != "playing" && state != "paused" {
			return "INVALID_STATE"
		}
		if !active.Progress || !latest.seekable {
			return "UNAVAILABLE"
		}
		if r.PositionMS == nil || *r.PositionMS < 0 || *r.PositionMS >= latest.duration {
			return "INVALID_POSITION"
		}
	case r.Op == "pause" && state != "playing" || r.Op == "resume" && state != "paused":
		return "INVALID_STATE"
	}
	cmd.result = make(chan bool, 1)
	cmd.Pause = r.Op == "pause" || (cmd.Mixer != "" && state == "paused")
	p.command = cmd
	if r.Op == "seek" {
		p.command.Seek = true
		p.command.Pause = state == "paused"
		p.command.PositionMS = *r.PositionMS
		p.command.confirmed = make(chan mediaProgress, 1)
	}
	p.dispatch = queue
	p.expiry = time.After(5 * time.Second)
	return ""
}

type progressKey struct{}
type mediaProgress struct {
	position, duration int64
	seekable           bool
}

func wantsProgress(ctx context.Context) bool {
	return ctx.Value(progressKey{}) != nil
}

// Use a synchronous hand-off to the owning session. A stale sample must
// never remain queued behind a confirmed seek. Cancellation releases senders.
func reportProgress(ctx context.Context, positionMS, durationMS int64, seekable bool) {
	out, _ := ctx.Value(progressKey{}).(chan mediaProgress)
	if out == nil {
		return
	}
	select {
	case out <- newProgress(positionMS, durationMS, seekable):
	case <-ctx.Done():
	}
}

func newProgress(position, duration int64, seekable bool) mediaProgress {
	// Keep wire integers exactly representable by GTK's double-valued scale.
	const exact = 1<<53 - 1
	if duration <= 0 || duration > exact {
		duration = -1
	}
	if position < 0 || position > exact {
		position = -1
	}
	if duration > 0 && position > duration {
		position = duration
	}
	return mediaProgress{position, duration, seekable && position >= 0 && duration > 0}
}

func (c fileCommand) FinishSeek(positionMS, durationMS int64) {
	p := newProgress(positionMS, durationMS, true)
	if !p.seekable || p.position < c.PositionMS-1500 || p.position > c.PositionMS+1500 {
		c.Finish(false)
		return
	}
	select {
	case c.confirmed <- p:
	default:
		c.Finish(false)
		return
	}
	c.Finish(true)
}
