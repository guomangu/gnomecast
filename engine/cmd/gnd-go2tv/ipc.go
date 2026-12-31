package main

import (
	"bufio"
	"context"
	"encoding/json"
	"io"
	"net/url"
	"path/filepath"
	"unicode/utf8"
)

const maxLine = 256 * 1024

type request struct {
	V               int
	ID, Op, Session string
	Generation      uint64
	Route           struct{ Protocol, Location, Interface string }
	Source          struct{ Kind, Path string }
}

type message map[string]any

func readCommands(ctx context.Context, in io.Reader, out chan<- request) {
	defer close(out)
	scanner := bufio.NewScanner(in)
	scanner.Buffer(nil, maxLine+2)
	for scanner.Scan() {
		line := scanner.Bytes()
		var r request
		if len(line) > maxLine || !utf8.Valid(line) || json.Unmarshal(line, &r) != nil || len(r.ID) > 128 || len(r.Session) > 128 {
			r = request{}
		}
		select {
		case out <- r:
		case <-ctx.Done():
			return
		}
	}
	if scanner.Err() != nil {
		select {
		case out <- request{}:
		case <-ctx.Done():
		}
	}
}

func validStart(r request) bool {
	u, err := url.Parse(r.Route.Location)
	return r.Session != "" && r.Generation > 0 && r.Route.Protocol == "dlna" &&
		(r.Route.Interface == "" || r.Route.Interface == "lo") && err == nil && u.Scheme == "http" &&
		u.Hostname() == "127.0.0.1" && u.Port() != "" && u.User == nil &&
		r.Source.Kind == "file" && filepath.IsAbs(r.Source.Path)
}

func serveIPC(parent context.Context, in io.Reader, out io.Writer) error {
	ctx, release := context.WithCancel(parent)
	defer release()
	commands := make(chan request, 8)
	go readCommands(ctx, in, commands)
	enc := json.NewEncoder(out)
	var active request
	var seq uint64
	var stop context.CancelFunc
	var done chan error
	var playing chan struct{}
	state := "idle"
	hello := false
	defer func() {
		if done != nil {
			stop()
			<-done
		}
	}()
	event := func(kind string) error {
		seq++
		m := message{"v": 1, "session": active.Session, "generation": active.Generation, "seq": seq, "event": kind, "state": state}
		if kind == "error" {
			m["code"] = "PLAYBACK_FAILED"
		}
		return enc.Encode(m)
	}
	for {
		select {
		case <-ctx.Done():
			return nil
		case <-playing:
			playing = nil
			state = "playing"
			if err := event("state"); err != nil {
				return err
			}
		case err := <-done:
			stop()
			done = nil
			playing = nil
			state = "idle"
			if err != nil {
				if err := event("error"); err != nil {
					return err
				}
			}
			if err := event("ended"); err != nil {
				return err
			}
		case r, ok := <-commands:
			if !ok {
				return nil
			}
			reply := message{"v": 1, "reply": r.ID, "ok": true}
			failure := ""
			start := false
			switch {
			case r.ID == "" || r.Op == "":
				failure = "INVALID_REQUEST"
			case r.V != 1:
				failure = "IPC_MISMATCH"
			case r.Op == "hello":
				hello = true
				reply["features"] = []string{"files"}
			case !hello:
				failure = "HELLO_REQUIRED"
			case r.Op == "start":
				if done != nil {
					failure = "BUSY"
				} else if !validStart(r) {
					failure = "UNSUPPORTED_ROUTE"
				} else {
					start = true
					reply["session"] = r.Session
				}
			case r.Op == "stop" || r.Op == "cancel" || r.Op == "status":
				if done != nil && (r.Session != active.Session || r.Generation != active.Generation) {
					failure = "STALE_SESSION"
				} else if r.Op == "status" {
					reply["state"] = state
				} else if done != nil {
					stop()
					playing = nil
					state = "stopping"
				}
			case r.Op == "stop_discovery":
				// Already stopped.
			case r.Op == "discover" || r.Op == "pair_reply":
				failure = "UNAVAILABLE"
			default:
				failure = "UNKNOWN_OP"
			}
			if failure != "" {
				reply["ok"] = false
				reply["error"] = failure
			}
			if err := enc.Encode(reply); err != nil {
				return err
			}
			if start {
				active = r
				seq = 0
				state = "connecting"
				if err := event("state"); err != nil {
					return err
				}
				var session context.Context
				session, stop = context.WithCancel(ctx)
				done = make(chan error, 1)
				playing = make(chan struct{})
				go func(result chan<- error, ready chan<- struct{}) {
					result <- run(session, r.Route.Location, r.Source.Path, ready)
				}(done, playing)
			}
		}
	}
}
