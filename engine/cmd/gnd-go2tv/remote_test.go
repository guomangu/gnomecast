package main

import (
	"context"
	"errors"
	"io"
	"testing"
	"time"
)

func TestRemoteStates(t *testing.T) {
	for _, tc := range []struct {
		name            string
		states          []string
		reason          string
		played, success bool
	}{
		{"finish", []string{"BUFFERING", "PLAYING", "PLAYING", "IDLE"}, "FINISHED", true, true},
		{"early", []string{"IDLE"}, "FINISHED", false, false},
		{"disconnect", []string{"PLAYING"}, "", true, false},
		{"failed", []string{"IDLE"}, "ERROR", false, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			playing := make(chan struct{})
			i := 0
			err := monitorRemote(context.Background(), playing, func(context.Context) (string, string, error) {
				if i == len(tc.states) {
					return "", "", io.EOF
				}
				s := tc.states[i]
				i++
				return s, tc.reason, nil
			}, time.Millisecond)
			if (err == nil) != tc.success {
				t.Fatalf("unexpected result %v", err)
			}
			select {
			case <-playing:
				if !tc.played {
					t.Fatal("false start")
				}
			default:
				if tc.played {
					t.Fatal("missing start")
				}
			}
		})
	}
}
func TestRemoteCancel(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	err := monitorRemote(ctx, make(chan struct{}), func(context.Context) (string, string, error) {
		t.Fatal("polled after cancellation")
		return "", "", nil
	}, time.Millisecond)
	if !errors.Is(err, context.Canceled) {
		t.Fatal(err)
	}
}
func TestPairCacheScope(t *testing.T) {
	var p pairCache
	p.SetString("a", "test")
	if p.String("b") != "" || p.String("a") != "test" {
		t.Fatal("incorrect key isolation")
	}
	p.clear()
	if p.String("a") != "" {
		t.Fatal("retained record")
	}
}

func TestRemoteFileCommands(t *testing.T) {
	base, cancel := context.WithTimeout(t.Context(), 2*time.Second)
	defer cancel()
	ctx, commands := withFileControls(base)
	started := make(chan struct{})
	done := make(chan error, 1)
	state := "PLAYING"
	attempts := 0
	go func() {
		done <- monitorRemoteControlled(ctx, started, func(context.Context) (string, string, error) {
			return state, "", nil
		}, time.Millisecond, func(p context.Context, pause bool) error {
			if deadline, ok := p.Deadline(); !ok || time.Until(deadline) > 4*time.Second {
				return errors.New("missing control deadline")
			}
			attempts++
			if attempts == 1 {
				return errNoControl
			}
			if pause {
				state = "PAUSED"
			} else {
				state = "PLAYING"
			}
			return nil
		})
	}()
	select {
	case <-started:
	case <-ctx.Done():
		t.Fatal("not started")
	}
	for i, want := range []bool{false, true, true} {
		cmd := fileCommand{Pause: i < 2, result: make(chan bool, 1)}
		select {
		case commands <- cmd:
		case <-ctx.Done():
			t.Fatal("no control receiver")
		}
		select {
		case ok := <-cmd.result:
			if ok != want {
				t.Fatal("wrong confirmation", i, ok)
			}
		case <-ctx.Done():
			t.Fatal("no confirmation")
		}
	}
	cancel()
	if err := <-done; !errors.Is(err, context.Canceled) || attempts != 3 || state != "PLAYING" {
		t.Fatal(err, attempts, state)
	}
}

func TestRemotePauseNeedsProof(t *testing.T) {
	ctx, cancel := context.WithTimeout(t.Context(), 25*time.Millisecond)
	defer cancel()
	calls := 0
	ok, err := confirmRemote(ctx, true, func(context.Context) (string, string, error) { return "PLAYING", "", nil }, func(context.Context, bool) error { calls++; return nil }, time.Millisecond)
	if ok || err != nil || calls != 1 {
		t.Fatal(ok, err, calls)
	}
}
