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

func TestPositionOptIn(t *testing.T) {
	ctx, cancel := context.WithCancel(t.Context())
	out := make(chan mediaProgress, 1)
	reportProgress(ctx, 1, 2, true)
	if wantsProgress(ctx) {
		t.Fatal("unexpected opt-in")
	}
	ctx = context.WithValue(ctx, progressKey{}, out)
	reportProgress(ctx, 7000, 8000, true)
	sample := <-out
	if !wantsProgress(ctx) || !sample.seekable || sample.position != 7000 {
		t.Fatal(sample)
	}
	if newProgress(-1, 8000, true).seekable || newProgress(1, 0, true).seekable || newProgress(1, 1<<53, true).seekable {
		t.Fatal("invalid bounds")
	}
	out <- sample
	cancel()
	reportProgress(ctx, 1, 2, true)
}

func TestSeekControls(t *testing.T) {
	_, queue := withFileControls(t.Context())
	active := request{Session: "media", Generation: 3, Progress: true}
	target := int64(4000)
	req := request{Op: "seek", Session: "media", Generation: 3, PositionMS: &target}
	sample := newProgress(2000, 9000, true)
	for _, tc := range []struct {
		ms    int64
		state string
		want  string
	}{
		{-1, "playing", "INVALID_POSITION"}, {9000, "playing", "INVALID_POSITION"}, {0, "connecting", "INVALID_STATE"},
		{0, "paused", ""}, {4000, "playing", ""},
	} {
		target = tc.ms
		var p pendingControl
		if got := p.begin(req, active, tc.state, false, queue, sample); got != tc.want {
			t.Fatalf("got %s", got)
		}
		if tc.want != "" {
			continue
		}
		if !p.command.Seek || p.command.Pause != (tc.state == "paused") {
			t.Fatal("playback state")
		}
		if p.begin(req, active, tc.state, false, queue, sample) != "BUSY" {
			t.Fatal("overlap")
		}
		p.command.FinishSeek(target+100, 9000)
		if !<-p.command.result || (<-p.command.confirmed).position != target+100 {
			t.Fatal("confirmation")
		}
	}
	var p pendingControl
	if p.begin(req, active, "playing", true, queue, sample) != "UNAVAILABLE" {
		t.Fatal("desktop")
	}
	if p.begin(req, active, "playing", false, queue, newProgress(1, 2, false)) != "UNAVAILABLE" {
		t.Fatal("unsupported")
	}
	active.Progress = false
	if p.begin(req, active, "playing", false, queue, sample) != "UNAVAILABLE" {
		t.Fatal("no opt-in")
	}
	active.Progress = true
	if p.begin(req, active, "playing", false, queue, sample) != "" {
		t.Fatal("rejected")
	}
	p.command.FinishSeek(8000, 9000)
	if <-p.command.result {
		t.Fatal("unconfirmed jump")
	}
}

func (p *pendingControl) begin(r, active request, state string, desktop bool, queue chan fileCommand, latest ...mediaProgress) string {
	var sample mediaProgress
	if len(latest) > 0 {
		sample = latest[0]
	}
	return p.beginMeasured(r, active, state, desktop, queue, sample, mixerState{Volume: -1})
}
