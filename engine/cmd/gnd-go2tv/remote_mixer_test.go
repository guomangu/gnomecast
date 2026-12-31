// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"errors"
	"math"
	"testing"
	"time"
)

type receiverMixer struct {
	level           float64
	muted           bool
	writes          int
	missing, ignore bool
}

func (c *receiverMixer) ReadMixer(ctx context.Context, id int) (*float64, *bool, error) {
	if id != 7 || c.missing {
		return nil, nil, nil
	}
	return &c.level, &c.muted, nil
}
func (c *receiverMixer) WriteMixer(ctx context.Context, id int, level *float64, mute *bool) error {
	c.writes++
	if id != 7 || (level == nil) == (mute == nil) {
		return errors.New("invalid command")
	}
	if !c.ignore {
		if level != nil {
			c.level = *level
		} else {
			c.muted = *mute
		}
	}
	return nil
}

func TestRemoteMixerEffectiveRead(t *testing.T) {
	ctx := context.WithValue(t.Context(), mixerKey{}, make(chan mixerState, 1))
	receiver := &receiverMixer{level: 0.4, muted: true}
	m := remoteMixer{client: receiver}
	poll := func(p context.Context) (string, string, error) { m.read(p, 7); return "PAUSED", "", nil }
	poll(ctx)
	if receiver.writes != 0 || !m.state.CanVolume || !m.state.CanMute {
		t.Fatal("initial read")
	}
	for _, cmd := range []fileCommand{{Mixer: "volume", Volume: 0, Pause: true}, {Mixer: "mute", Mute: false, Pause: true}} {
		ok, err := m.confirm(ctx, poll, cmd)
		if err != nil || !ok || m.state.Volume != 0 || m.state.Mute != (cmd.Mixer == "volume") {
			t.Fatal(cmd, err, m.state)
		}
	}
	for _, cmd := range []fileCommand{{Mixer: "volume", Volume: math.NaN(), Pause: true}, {Mixer: "volume", Volume: 1.5, Pause: true}, {Mixer: "mute", Mute: true}} {
		if ok, _ := m.confirm(ctx, poll, cmd); ok {
			t.Fatal(cmd)
		}
	}
	if ok, _ := m.confirm(t.Context(), poll, fileCommand{Mixer: "mute", Pause: true}); ok {
		t.Fatal("no opt-in")
	}
	if receiver.writes != 2 {
		t.Fatal("unexpected write", receiver.writes)
	}
	receiver.missing = true
	poll(ctx)
	if m.state.CanMute || m.state.CanVolume || m.state.Volume != -1 {
		t.Fatal("fabricated capabilities")
	}
}

func TestRemoteMixerUnconfirmed(t *testing.T) {
	for _, replacement := range []int{0, 1, 2} {
		ctx, cancel := context.WithTimeout(context.WithValue(t.Context(), mixerKey{}, make(chan mixerState, 1)), 25*time.Millisecond)
		c := &receiverMixer{ignore: true}
		m := remoteMixer{client: c}
		m.read(ctx, 7)
		polls := 0
		status := func(p context.Context) (string, string, error) {
			polls++
			if polls == replacement {
				return "", "", errReplaced
			}
			m.read(p, 7)
			return "PLAYING", "", nil
		}
		ok, err := m.confirm(ctx, status, fileCommand{Mixer: "volume", Volume: 0.5})
		cancel()
		if ok || errors.Is(err, errReplaced) != (replacement > 0) || c.writes > 1 || replacement == 1 && c.writes != 0 {
			t.Fatal(replacement, ok, err, c.writes)
		}
	}
}
