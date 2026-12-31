// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"testing"
	"time"
)

func TestFileControlGuards(t *testing.T) {
	ctx, queue := withFileControls(t.Context())
	if fileControls(context.Background()) != nil || fileControls(ctx) != queue {
		t.Fatal("wrong control scope")
	}
	active := request{Session: "current", Generation: 2}
	for _, tc := range []struct {
		op, session, state string
		gen                uint64
		desktop            bool
		want               string
	}{
		{"pause", "current", "playing", 2, true, "UNAVAILABLE"},
		{"pause", "previous", "playing", 2, false, "STALE_SESSION"},
		{"pause", "current", "playing", 1, false, "STALE_SESSION"},
		{"pause", "current", "connecting", 2, false, "INVALID_STATE"},
		{"pause", "current", "paused", 2, false, "INVALID_STATE"},
		{"resume", "current", "playing", 2, false, "INVALID_STATE"},
		{"resume", "current", "paused", 2, false, ""},
		{"pause", "current", "playing", 2, false, ""},
	} {
		var p pendingControl
		req := request{Op: tc.op, Session: tc.session, Generation: tc.gen}
		if got := p.begin(req, active, tc.state, tc.desktop, queue); got != tc.want {
			t.Fatalf("%+v: %s", tc, got)
		}
		if tc.want != "" {
			if p.dispatch != nil || p.command.result != nil {
				t.Fatal("queued rejected command")
			}
			continue
		}
		if p.command.Pause != (tc.op == "pause") || p.begin(req, active, tc.state, tc.desktop, queue) != "BUSY" {
			t.Fatal("overlapping request")
		}
		go func(c fileCommand) { c.Finish(true); c.Finish(false) }(p.command)
		select {
		case ok := <-p.command.result:
			if !ok {
				t.Fatal("lost confirmation")
			}
		case <-time.After(time.Second):
			t.Fatal("blocked completion")
		}
	}
}
