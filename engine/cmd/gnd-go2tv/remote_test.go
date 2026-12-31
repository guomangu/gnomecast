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
