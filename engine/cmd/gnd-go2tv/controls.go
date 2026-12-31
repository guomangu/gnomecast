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
	Pause  bool
	result chan bool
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

func (p *pendingControl) begin(r, active request, state string, desktop bool, queue chan fileCommand) string {
	switch {
	case desktop:
		return "UNAVAILABLE"
	case queue == nil || active.Session == "" || r.Session != active.Session || r.Generation != active.Generation:
		return "STALE_SESSION"
	case p.command.result != nil:
		return "BUSY"
	case r.Op == "pause" && state != "playing" || r.Op == "resume" && state != "paused":
		return "INVALID_STATE"
	}
	p.command = fileCommand{Pause: r.Op == "pause", result: make(chan bool, 1)}
	p.dispatch = queue
	p.expiry = time.After(5 * time.Second)
	return ""
}
