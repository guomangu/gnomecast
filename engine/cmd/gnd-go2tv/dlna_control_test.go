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

type seekRenderer struct {
	controlRenderer
	clocks []string
	target string
}

func (r *seekRenderer) GetPositionInfoContext(ctx context.Context) (soapcalls.PositionInfo, error) {
	p, err := r.controlRenderer.GetPositionInfoContext(ctx)
	p.TrackDuration = "00:02:00"
	p.RelTime = r.clocks[0]
	r.clocks = r.clocks[1:]
	return p, err
}

func (r *seekRenderer) SeekSoapCallContext(ctx context.Context, target string) error {
	r.target = target
	return nil
}

func TestDLNASeek(t *testing.T) {
	const play, pause = "PLAYING", "PAUSED_PLAYBACK"
	for _, tc := range []struct {
		name                 string
		states, uris, clocks []string
		want                 int64
		target, action       string
		changed              bool
	}{
		{"playing", []string{play, play}, []string{"a", "a"}, []string{"00:00:01", "00:01:02"}, 62000, "00:01:01.250", "", false},
		{"restore", []string{pause, play, pause}, []string{"a", "a", "a"}, []string{"00:00:01", "00:01:01", "00:01:01.250"}, 61250, "00:01:01.250", "Pause", false},
		{"stale", []string{play}, []string{"b"}, []string{"00:00:01"}, -1, "", "", true},
		{"changed", []string{pause, play}, []string{"a", "b"}, []string{"00:00:01", "00:01:01"}, -1, "00:01:01.250", "", true},
		{"unknown", []string{play}, []string{"a"}, []string{"NOT_IMPLEMENTED"}, -1, "", "", false},
		{"unconfirmed", []string{play, play}, []string{"a", "a"}, []string{"00:00:01", "00:00:10"}, -1, "00:01:01.250", "", false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			r := &seekRenderer{controlRenderer: controlRenderer{states: tc.states, uris: tc.uris}, clocks: tc.clocks}
			pos, total, changed := seekDLNA(t.Context(), r, "a", 61250, tc.states[0] == pause)
			if pos != tc.want || (pos >= 0 && total != 120000) || changed != tc.changed || r.action != tc.action || r.target != tc.target {
				t.Fatalf("position=%d duration=%d changed=%v action=%q target=%q", pos, total, changed, r.action, r.target)
			}
		})
	}
}

func TestDLNASeekActions(t *testing.T) {
	for actions, want := range map[string]bool{"Play, Seek ,Pause": true, "Play,Stop": false, "X_Seek": false, "": false} {
		data := []byte("<Envelope><Body><GetCurrentTransportActionsResponse><Actions>" + actions + "</Actions></GetCurrentTransportActionsResponse></Body></Envelope>")
		if dlnaActionsAllowSeek(data) != want {
			t.Errorf("actions=%q", actions)
		}
	}
}
