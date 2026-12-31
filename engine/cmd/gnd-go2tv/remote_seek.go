package main

import (
	"context"
	"errors"
	"io"
	"math"
	"time"
)

type remoteProgress struct {
	position, duration, end int64
	seek                    func(context.Context, int64, bool) error
}

func remoteMillis(seconds float64) int64 {
	if math.IsNaN(seconds) || seconds < 0 || seconds > float64(math.MaxInt64/int64(time.Second)) {
		return -1
	}
	return int64(math.Round(seconds * 1000))
}

func (r *remoteProgress) update(ctx context.Context, position, duration, end float64, allowed bool) {
	r.position, r.duration, r.end = remoteMillis(position), remoteMillis(duration), remoteMillis(end)
	if r.duration <= 0 {
		r.duration = -1
	}
	if !allowed || r.position < 0 || r.seek == nil {
		r.end = -1
	}
	if wantsProgress(ctx) && ctx.Err() == nil {
		reportProgress(ctx, r.position, r.duration, r.end > 0)
	}
}

// Read the session identity and the available range again at dispatch. A
// successful response to the command alone never confirms the position.
func (r *remoteProgress) confirm(ctx context.Context, status remoteStatus, target int64, paused bool) (bool, error) {
	if r == nil || r.seek == nil || target < 0 || !wantsProgress(ctx) || ctx.Err() != nil {
		return false, nil
	}
	p, cancel := context.WithTimeout(ctx, 1500*time.Millisecond)
	defer cancel()
	previous := ""
	for p.Err() == nil {
		state, reason, err := status(p)
		if errors.Is(err, errReplaced) || errors.Is(err, errUnconfirmedEnd) {
			return false, err
		}
		if err != nil || p.Err() != nil {
			return false, nil
		}
		if state == "IDLE" {
			if reason == "FINISHED" {
				return false, io.EOF
			}
			return false, errors.New("receiver stopped during seek")
		}
		if previous == "" {
			if (state == "PAUSED") != paused || (state != "PLAYING" && state != "PAUSED") || target >= r.end || r.duration <= 0 || target >= r.duration {
				return false, nil
			}
			previous = state
			if err := r.seek(p, target, state == "PAUSED"); err != nil {
				if errors.Is(err, errReplaced) {
					return false, err
				}
				return false, nil
			}
			continue
		}
		if state == previous && r.duration > 0 && r.position >= 0 && r.position >= target-1000 && r.position <= target+1500 {
			return true, nil
		}
		select {
		case <-p.Done():
			return false, nil
		case <-time.After(100 * time.Millisecond):
		}
	}
	return false, nil
}
