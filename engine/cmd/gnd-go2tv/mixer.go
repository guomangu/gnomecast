// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"encoding/json"
	"math"
)

type mixerKey struct{}
type mixerState struct {
	Volume                   float64
	Mute, CanVolume, CanMute bool
}

func (m mixerState) checked() mixerState {
	if m.Volume < 0 || m.Volume > 1 || math.IsNaN(m.Volume) {
		m.Volume = -1
		m.CanVolume = false
	}
	return m
}

func wantsMixer(ctx context.Context) bool { return ctx.Value(mixerKey{}) != nil }

// Observations are scoped to one playback generation. The stop path cancels
// the context, so it does not need to drain a receiver's pending reports.
func reportMixer(ctx context.Context, m mixerState) {
	out, _ := ctx.Value(mixerKey{}).(chan mixerState)
	if out == nil {
		return
	}
	select {
	case out <- m.checked():
	case <-ctx.Done():
	}
}

func (m mixerState) fields(msg message) {
	msg["volume"], msg["mute"] = m.Volume, m.Mute
	msg["can_volume"], msg["can_mute"] = m.CanVolume, m.CanMute
	if !m.CanVolume && !m.CanMute {
		msg["code"] = "MIXER_UNAVAILABLE"
	}
}

func (m mixerState) prepare(r request, c *fileCommand) string {
	switch r.Op {
	case "volume":
		if !m.CanVolume {
			return "UNAVAILABLE"
		}
		if len(r.Mute) > 0 || string(r.Volume) == "null" || json.Unmarshal(r.Volume, &c.Volume) != nil || c.Volume < 0 || c.Volume > 1 {
			return "INVALID_VOLUME"
		}
	case "mute":
		if !m.CanMute {
			return "UNAVAILABLE"
		}
		if len(r.Volume) > 0 || string(r.Mute) == "null" || json.Unmarshal(r.Mute, &c.Mute) != nil {
			return "INVALID_MUTE"
		}
	default:
		return "INVALID_REQUEST"
	}
	c.Mixer = r.Op
	c.mixed = make(chan mixerState, 1)
	return ""
}

func (c fileCommand) FinishMixer(m mixerState) {
	m = m.checked()
	ok := (c.Mixer == "volume" && m.CanVolume && math.Abs(m.Volume-c.Volume) <= 0.011) ||
		(c.Mixer == "mute" && m.CanMute && m.Mute == c.Mute)
	if ok {
		select {
		case c.mixed <- m:
		default:
			ok = false
		}
	}
	c.Finish(ok)
}
