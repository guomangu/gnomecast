// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"math"
	"testing"
)

func TestMixerOptIn(t *testing.T) {
	ctx, cancel := context.WithCancel(t.Context())
	m := mixerState{Volume: 0.4, CanVolume: true, CanMute: true}
	if wantsMixer(ctx) {
		t.Fatal("enabled without permission")
	}
	reportMixer(ctx, m)
	levels := make(chan mixerState, 1)
	ctx = context.WithValue(ctx, mixerKey{}, levels)
	reportMixer(ctx, m)
	if !wantsMixer(ctx) || <-levels != m {
		t.Fatal("missing initial reading")
	}
	m.Volume = math.NaN()
	reportMixer(ctx, m)
	if got := <-levels; got.Volume != -1 || got.CanVolume || !got.CanMute {
		t.Fatal(got)
	}
	levels <- m
	cancel()
	reportMixer(ctx, m)
}

func TestMixerControls(t *testing.T) {
	_, queue := withFileControls(t.Context())
	current := request{Session: "s", Generation: 2, Mixer: true}
	level := mixerState{Volume: 0.3, CanVolume: true, CanMute: true}
	for _, tc := range []struct{ op, vol, mute, want string }{
		{"volume", "", "", "INVALID_VOLUME"}, {"volume", "null", "", "INVALID_VOLUME"}, {"volume", "1.001", "", "INVALID_VOLUME"},
		{"volume", "-0.1", "", "INVALID_VOLUME"}, {"volume", "0", "true", "INVALID_VOLUME"}, {"volume", "true", "", "INVALID_VOLUME"},
		{"mute", "", "", "INVALID_MUTE"}, {"mute", "", "0", "INVALID_MUTE"}, {"mute", "", "null", "INVALID_MUTE"},
		{"mute", "", "false", ""}, {"volume", "0", "", ""}, {"volume", "1", "", ""},
	} {
		r := request{Op: tc.op, Volume: []byte(tc.vol), Mute: []byte(tc.mute), Session: "s", Generation: 2}
		var p pendingControl
		begin := func() string { return p.beginMeasured(r, current, "paused", false, queue, mediaProgress{}, level) }
		if got := begin(); got != tc.want {
			t.Fatalf("%+v got %s", tc, got)
		}
		if tc.want != "" {
			continue
		}
		if begin() != "BUSY" || !p.command.Pause {
			t.Fatal("state changed")
		}
		confirmed := level
		if tc.op == "volume" {
			confirmed.Volume = p.command.Volume
		}
		p.command.FinishMixer(confirmed)
		if !<-p.command.result || <-p.command.mixed != confirmed {
			t.Fatal("no confirmation")
		}
	}
	r := request{Op: "mute", Mute: []byte("true"), Session: "s", Generation: 2}
	var p pendingControl
	guard := func() string { return p.beginMeasured(r, current, "playing", false, queue, mediaProgress{}, level) }
	current.Mixer = false
	if guard() != "UNAVAILABLE" {
		t.Fatal("opt-in")
	}
	current.Mixer = true
	r.Generation = 1
	if guard() != "STALE_SESSION" {
		t.Fatal("generation")
	}
	r.Generation = 2
	level.CanMute = false
	if guard() != "UNAVAILABLE" {
		t.Fatal("unsupported")
	}
	level.CanMute = true
	if guard() != "" {
		t.Fatal("rejected")
	}
	p.command.FinishMixer(level)
	if <-p.command.result {
		t.Fatal("unconfirmed change")
	}
}
