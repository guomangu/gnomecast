package main

import (
	"context"
	"errors"
	"testing"
	"time"

	"go2tv.app/go2tv/v3/soapcalls"
)

type controlRenderer struct {
	states, uris []string
	action       string
	refuse       bool
	cancel       context.CancelFunc
}

func (r *controlRenderer) GetTransportInfoContext(ctx context.Context) ([]string, error) {
	if len(r.states) == 0 {
		return nil, errors.New("no response")
	}
	state := r.states[0]
	r.states = r.states[1:]
	return []string{state}, nil
}

func (r *controlRenderer) GetPositionInfoContext(ctx context.Context) (soapcalls.PositionInfo, error) {
	if r.cancel != nil {
		r.cancel()
	}
	uri := r.uris[0]
	r.uris = r.uris[1:]
	return soapcalls.PositionInfo{TrackURI: uri}, nil
}

func (r *controlRenderer) PlayPauseStopSoapCallContext(ctx context.Context, action string) error {
	r.action += action
	if r.refuse {
		return errors.New("unsupported")
	}
	return nil
}

func TestDLNAControls(t *testing.T) {
	const playing, paused = "PLAYING", "PAUSED_PLAYBACK"
	for _, tc := range []struct {
		name         string
		pause        bool
		states, uris []string
		action       string
		ok, replaced bool
	}{
		{"pause", true, []string{playing, paused}, []string{"a", "a"}, "Pause", true, false},
		{"resume", false, []string{paused, playing}, []string{"a", "a"}, "Play", true, false},
		{"already", true, []string{paused}, []string{"a"}, "", true, false},
		{"no-uri", true, []string{playing}, []string{""}, "", false, false},
		{"foreign", false, []string{paused}, []string{"b"}, "", false, true},
		{"changed", true, []string{playing, paused}, []string{"a", "b"}, "Pause", false, true},
		{"refused", true, []string{playing}, []string{"a"}, "Pause", false, false},
		{"unconfirmed", true, []string{playing}, []string{"a"}, "Pause", false, false},
		{"stopped", false, []string{"STOPPED"}, []string{"a"}, "", false, false},
		{"cancel", true, []string{playing}, []string{"a"}, "", false, false},
		{"timeout", true, []string{playing, playing}, []string{"a", "a"}, "Pause", false, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			ctx, cancel := context.WithTimeout(t.Context(), 100*time.Millisecond)
			defer cancel()
			tv := &controlRenderer{states: tc.states, uris: tc.uris, refuse: tc.name == "refused"}
			if tc.name == "cancel" {
				tv.cancel = cancel
			}
			ok, replaced := controlDLNA(ctx, tv, "a", tc.pause)
			if ok != tc.ok || replaced != tc.replaced || tv.action != tc.action {
				t.Fatalf("ok=%v replaced=%v action=%q", ok, replaced, tv.action)
			}
		})
	}
}
