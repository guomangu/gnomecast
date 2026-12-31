// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"errors"
	"io"
	"math"
	"time"
)

type castMixer interface {
	ReadMixer(context.Context, int) (*float64, *bool, error)
	WriteMixer(context.Context, int, *float64, *bool) error
}
type remoteMixer struct {
	client                   castMixer
	session                  int
	state                    mixerState
	disabled                 bool
	volumeDenied, muteDenied bool
}

func validLevel(level float64) bool { return level >= 0 && level <= 1 }

func (m *remoteMixer) read(ctx context.Context, id int) {
	m.state = mixerState{Volume: -1}
	if m.client == nil || id <= 0 || m.disabled || ctx.Err() != nil {
		return
	}
	if m.session != 0 && m.session != id {
		return
	}
	m.session = id
	p, cancel := context.WithTimeout(ctx, 750*time.Millisecond)
	defer cancel()
	level, mute, err := m.client.ReadMixer(p, id)
	if err != nil || p.Err() != nil {
		m.disabled = true
		return
	}
	if level != nil && validLevel(*level) {
		m.state.Volume = *level
		m.state.CanVolume = !m.volumeDenied
	}
	if mute != nil {
		m.state.Mute = *mute
		m.state.CanMute = !m.muteDenied
	}
	if !m.state.CanVolume && !m.state.CanMute {
		m.disabled = true
	}
}

func (m *remoteMixer) confirm(ctx context.Context, status remoteStatus, cmd fileCommand) (confirmed bool, terminal error) {
	if m == nil || m.client == nil || m.session <= 0 || m.disabled || !wantsMixer(ctx) || ctx.Err() != nil {
		return false, nil
	}
	p, cancel := context.WithTimeout(ctx, 3500*time.Millisecond)
	defer cancel()
	id := m.session
	var before mixerState
	attempted := false
	defer func() {
		if attempted && !confirmed && ctx.Err() == nil {
			if cmd.Mixer == "volume" {
				m.volumeDenied = true
				m.state.CanVolume = false
			} else {
				m.muteDenied = true
				m.state.CanMute = false
			}
		}
	}()
	for first := true; p.Err() == nil; first = false {
		state, reason, err := status(p)
		if errors.Is(err, errReplaced) {
			return false, err
		}
		if err != nil || p.Err() != nil || m.session != id || m.disabled {
			return false, nil
		}
		if state == "IDLE" {
			if reason == "FINISHED" {
				return false, io.EOF
			}
			return false, errors.New("receiver stopped during mixer command")
		}
		if state != "PLAYING" && state != "PAUSED" || (state == "PAUSED") != cmd.Pause {
			return false, nil
		}
		if !first {
			if cmd.Mixer == "volume" && m.state.CanVolume && math.Abs(m.state.Volume-cmd.Volume) <= 0.011 && (!before.CanMute || m.state.CanMute && before.Mute == m.state.Mute) {
				return true, nil
			}
			if cmd.Mixer == "mute" && m.state.CanMute && m.state.Mute == cmd.Mute {
				return true, nil
			}
			select {
			case <-p.Done():
				return false, nil
			case <-time.After(150 * time.Millisecond):
			}
			continue
		}
		before = m.state
		var level *float64
		var mute *bool
		switch cmd.Mixer {
		case "volume":
			if !before.CanVolume || !validLevel(cmd.Volume) {
				return false, nil
			}
			level = &cmd.Volume
		case "mute":
			if !before.CanMute {
				return false, nil
			}
			mute = &cmd.Mute
		default:
			return false, nil
		}
		attempted = true
		if p.Err() != nil || m.client.WriteMixer(p, id, level, mute) != nil {
			return false, nil
		}
	}
	return false, nil
}
