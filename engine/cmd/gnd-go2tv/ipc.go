package main

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"io"
	"path/filepath"
	"time"
	"unicode/utf8"
)

var errAdapt = errors.New("conversion failed")
var errPair = errors.New("pairing failed")

const maxLine = 256 * 1024

type request struct {
	SubtitleURL                string `json:"-"`
	V                          int
	ID, Op, Session, Interface string
	Generation                 uint64
	Route                      route
	PIN                        string
	Credentials                map[string]string `json:"credentials,omitempty"`
	Source                     sourceSpec
	Mixer                      bool            `json:"mixer,omitempty"`
	Volume                     json.RawMessage `json:"volume,omitempty"`
	Mute                       json.RawMessage `json:"mute,omitempty"`
	Progress                   bool            `json:"progress,omitempty"`
	PositionMS                 *int64          `json:"position_ms,omitempty"`
}

type sourceSpec struct {
	Kind, Path  string
	Node        uint32
	Audio       *bool         `json:"audio,omitempty"`
	AudioDevice string        `json:"audio_device,omitempty"`
	Subtitle    *subtitleSpec `json:"subtitle,omitempty"`
	AudioTrack  int           `json:"audio_track,omitempty"`
	Fill        bool          `json:"fill,omitempty"`
	Software    bool          `json:"software,omitempty"`
	Economy     bool          `json:"economy,omitempty"`
	Window      bool          `json:"window,omitempty"`
}

// A pointer to bool would conflate an absent property with explicit null.
func (s *sourceSpec) UnmarshalJSON(data []byte) error {
	type plain sourceSpec
	var wire struct {
		plain
		Audio       json.RawMessage `json:"audio"`
		AudioDevice json.RawMessage `json:"audio_device"`
		Subtitle    json.RawMessage `json:"subtitle"`
		AudioTrack  json.RawMessage `json:"audio_track"`
		Fill        json.RawMessage `json:"fill"`
		Software    json.RawMessage `json:"software"`
		Economy     json.RawMessage `json:"economy"`
		Window      json.RawMessage `json:"window"`
	}
	if err := json.Unmarshal(data, &wire); err != nil {
		return err
	}
	if wire.Audio != nil {
		if wire.Kind != "desktop" || (string(wire.Audio) != "true" && string(wire.Audio) != "false") {
			return errors.New("audio requires a desktop source and a boolean")
		}
		enabled := string(wire.Audio) == "true"
		wire.plain.Audio = &enabled
	}
	if wire.AudioDevice != nil {
		var dev string
		if wire.Kind != "desktop" || string(wire.AudioDevice) == "null" || json.Unmarshal(wire.AudioDevice, &dev) != nil || len(dev) > 256 {
			return errors.New("audio_device requires a desktop source and a valid string")
		}
		if dev != "" && dev != "default" && dev != "none" &&
			!(len(dev) > 5 && dev[:5] == "sink:" && safeText(dev[5:])) &&
			!(len(dev) > 7 && dev[:7] == "source:" && safeText(dev[7:])) {
			return errors.New("invalid audio_device")
		}
		wire.plain.AudioDevice = dev
	}
	if wire.AudioTrack != nil && (wire.Kind != "file" || string(wire.AudioTrack) == "null" ||
		json.Unmarshal(wire.AudioTrack, &wire.plain.AudioTrack) != nil || wire.plain.AudioTrack < 0 || wire.plain.AudioTrack > 64) {
		return errors.New("audio_track requires a file and an integer from 0 to 64")
	}
	if wire.Subtitle != nil {
		sub, err := parseSubtitle(wire.Subtitle)
		if err != nil || wire.Kind != "file" {
			return errSubtitle
		}
		wire.plain.Subtitle = sub
	}
	if wire.Fill != nil {
		if wire.Kind != "desktop" || (string(wire.Fill) != "true" && string(wire.Fill) != "false") {
			return errors.New("fill requires a desktop source and a boolean")
		}
		wire.plain.Fill = string(wire.Fill) == "true"
	}
	if wire.Window != nil {
		if wire.Kind != "desktop" || (string(wire.Window) != "true" && string(wire.Window) != "false") {
			return errors.New("window requires a desktop source and a boolean")
		}
		wire.plain.Window = string(wire.Window) == "true"
	}
	if wire.Economy != nil {
		if wire.Kind != "desktop" || (string(wire.Economy) != "true" && string(wire.Economy) != "false") {
			return errors.New("economy requires a desktop source and a boolean")
		}
		wire.plain.Economy = string(wire.Economy) == "true"
	}
	if wire.Software != nil {
		if wire.Kind != "desktop" || (string(wire.Software) != "true" && string(wire.Software) != "false") {
			return errors.New("software requires a desktop source and a boolean")
		}
		wire.plain.Software = string(wire.Software) == "true"
	}
	*s = sourceSpec(wire.plain)
	return nil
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
	_, err := destination(r.Route)
	return err == nil && r.Session != "" && r.Generation > 0 && r.Source.Kind == "file" && r.Source.Audio == nil && r.Source.AudioDevice == "" && !r.Source.Fill && !r.Source.Window && !r.Source.Economy && !r.Source.Software && filepath.IsAbs(r.Source.Path)
}

func serveIPC(parent context.Context, in io.Reader, out io.Writer) error {
	return sessionIPC(parent, in, out, -1)
}

func sessionIPC(parent context.Context, in io.Reader, out io.Writer, fd int) error {
	desktop := fd >= 0
	consumed := false
	var liveDetail string
	ctx, release := context.WithCancel(parent)
	defer release()
	commands := make(chan request, 8)
	go readCommands(ctx, in, commands)
	enc := json.NewEncoder(out)
	var keys pairCache
	defer keys.clear()
	credUpdates := make(chan map[string]string, 4)
	keys.onChange = func(snap map[string]string) {
		select {
		case credUpdates <- snap:
		default:
		}
	}
	challenges := make(chan challenge)
	var pending *challenge
	var controls chan fileCommand
	var control pendingControl
	var samples chan mediaProgress
	var levels chan mixerState
	var mixer mixerState
	var knownMixer bool
	var latest mediaProgress
	var earlySample bool
	var active request
	var seq uint64
	var trace *transportTrace
	var transport <-chan transportPhase
	var stop context.CancelFunc
	var done chan error
	var playing chan struct{}
	var preparing chan bool
	failureCode := "PLAYBACK_FAILED"
	state := "idle"
	hello := false
	var incoming <-chan announcement
	var probeStatus <-chan message
	var halt func()
	routes := make(shelf)
	tick := time.NewTicker(time.Second)
	defer tick.Stop()
	defer func() {
		if halt != nil {
			halt()
		}
	}()
	publish := func(a announcement, now time.Time) error {
		if m := routes.update(a, now); m != nil {
			return enc.Encode(m)
		}
		return nil
	}
	defer func() {
		if done != nil {
			stop()
			<-done
		}
	}()
	emitTransport := func(p transportPhase) error {
		seq++
		m := message{"v": 1, "session": active.Session, "generation": active.Generation, "seq": seq, "event": "transport", "port": p.port, "phase": p.phase}
		if p.phase == "sending" && p.encoder != "" {
			m["encoder"] = p.encoder
		}
		return enc.Encode(m)
	}
	drainTransport := func() error {
		for {
			select {
			case p := <-transport:
				if err := emitTransport(p); err != nil {
					return err
				}
			default:
				return nil
			}
		}
	}
	completed := false
	event := func(kind string) error {
		seq++
		m := message{"v": 1, "session": active.Session, "generation": active.Generation, "seq": seq, "event": kind, "state": state}
		if desktop && kind == "state" && state == "playing" {
			m["detail"] = liveDetail
		}
		if kind == "mixer" || kind == "mixer_changed" {
			mixer.fields(m)
		}
		if kind == "progress" || kind == "seeked" {
			m["position_ms"], m["duration_ms"], m["seekable"] = latest.position, latest.duration, latest.seekable
			if !latest.seekable {
				m["code"] = "SEEK_UNAVAILABLE"
			}
		}
		if kind == "ended" {
			m["completed"] = completed
		}
		if kind == "control_failed" {
			m["code"] = "CONTROL_FAILED"
		}
		if kind == "error" {
			m["code"] = failureCode
		}
		return enc.Encode(m)
	}
	for {
		select {
		case <-ctx.Done():
			return nil
		case update := <-probeStatus:
			if err := enc.Encode(update); err != nil {
				return err
			}
		case a := <-incoming:
			if err := publish(a, time.Now()); err != nil {
				return err
			}
		case now := <-tick.C:
			for _, e := range routes {
				if !now.Before(e.expires) {
					if err := publish(announcement{route: e.route}, now); err != nil {
						return err
					}
				}
			}
		case creds := <-credUpdates:
			if state != "stopping" && active.Session != "" {
				seq++
				m := message{"v": 1, "session": active.Session, "generation": active.Generation, "seq": seq, "event": "pair_credentials", "credentials": creds}
				if err := enc.Encode(m); err != nil {
					return err
				}
			}
		case prompt := <-challenges:
			if state != "stopping" && prompt.ctx.Err() == nil {
				pending = &prompt
				if err := event("pairing_required"); err != nil {
					return err
				}
			}
		case activePreparation := <-preparing:
			if state != "stopping" {
				state = "connecting"
				if activePreparation {
					state = "preparing"
				}
				if err := event("state"); err != nil {
					return err
				}
			}
		case p := <-transport:
			if err := emitTransport(p); err != nil {
				return err
			}
		case control.dispatch <- control.command:
			control.dispatch = nil
			control.expiry = nil
		case <-control.expiry:
			// A monitor busy polling its receiver cannot pick up a stale command later.
			control = pendingControl{}
			if err := event("control_failed"); err != nil {
				return err
			}
		case level := <-levels:
			if state == "stopping" || control.command.Mixer != "" || (knownMixer && mixer == level) {
				continue
			}
			mixer, knownMixer = level, true
			if state == "playing" || state == "paused" {
				if err := event("mixer"); err != nil {
					return err
				}
			}
		case sample := <-samples:
			if state == "connecting" || state == "preparing" {
				latest = sample
				earlySample = true
			}
			if state == "playing" || state == "paused" {
				latest = sample
				if !control.command.Seek {
					if err := event("progress"); err != nil {
						return err
					}
				}
			}
		case confirmed := <-control.command.result:
			kind := "control_failed"
			refreshMixer := false
			if control.command.Mixer != "" {
				select {
				case reading := <-control.command.mixed:
					refreshMixer = !confirmed && (!knownMixer || mixer != reading)
					mixer, knownMixer = reading, true
					if confirmed {
						kind = "mixer_changed"
					}
				default:
				}
			} else if confirmed && control.command.Seek {
				select {
				case latest = <-control.command.confirmed:
					kind = "seeked"
				default:
				}
			} else if confirmed {
				kind = "state"
				state = "playing"
				if control.command.Pause {
					state = "paused"
				}
			}
			control = pendingControl{}
			if err := event(kind); err != nil {
				return err
			}
			if refreshMixer {
				if err := event("mixer"); err != nil {
					return err
				}
			}
		case <-playing:
			if err := drainTransport(); err != nil {
				return err
			}
			playing = nil
			state = "playing"
			if err := event("state"); err != nil {
				return err
			}
			if knownMixer {
				if err := event("mixer"); err != nil {
					return err
				}
			}
			if earlySample {
				if err := event("progress"); err != nil {
					return err
				}
				earlySample = false
			}
		case err := <-done:
			levels = nil
			knownMixer = false
			samples = nil
			control = pendingControl{}
			controls = nil
			preparing = nil
			pending = nil
			stop()
			done = nil
			trace.stop()
			if err := drainTransport(); err != nil {
				return err
			}
			transport = nil
			// A short file may have both PLAYING and FINISHED queued. Preserve
			// the observed transition even when select picked FINISHED first.
			if !desktop && err == nil && playing != nil && state != "stopping" {
				select {
				case <-playing:
					state = "playing"
					if e := event("state"); e != nil {
						return e
					}
				default:
				}
			}
			playing = nil
			stateBefore := state
			state = "idle"
			completed = !desktop && stateBefore == "playing" && err == nil && ctx.Err() == nil
			if err != nil && err != errUnconfirmedEnd && stateBefore != "stopping" {
				failureCode = playbackCode(err, active.Route.AirPlay1)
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
				if desktop {
					reply["features"] = []string{"desktop"}
				} else {
					reply["features"] = []string{"files", "discover"}
				}
			case !hello:
				failure = "HELLO_REQUIRED"
			case r.Op == "start" && desktop && (r.Progress || r.Mixer):
				failure = "UNAVAILABLE"
			case r.Op == "start":
				if done != nil {
					failure = "BUSY"
				} else if desktop && (consumed || !validDesktop(r)) || !desktop && !validStart(r) {
					failure = "UNSUPPORTED_ROUTE"
				} else {
					start = true
					reply["session"] = r.Session
				}
			case r.Op == "pause" || r.Op == "resume" || r.Op == "seek" || r.Op == "volume" || r.Op == "mute":
				failure = control.beginMeasured(r, active, state, desktop, controls, latest, mixer)
			case r.Op == "stop" || r.Op == "cancel" || r.Op == "status":
				if done != nil && (r.Session != active.Session || r.Generation != active.Generation) {
					failure = "STALE_SESSION"
				} else if r.Op == "status" {
					reply["state"] = state
				} else if done != nil {
					control = pendingControl{}
					controls = nil
					trace.stop()
					stop()
					if err := drainTransport(); err != nil {
						return err
					}
					playing = nil
					pending = nil
					state = "stopping"
				}
			case r.Op == "stop_discovery":
				if halt != nil {
					halt()
					incoming, probeStatus, halt = nil, nil, nil
					for _, e := range routes {
						if err := publish(announcement{route: e.route}, time.Now()); err != nil {
							return err
						}
					}
				}
			case r.Op == "discover":
				if desktop {
					failure = "UNAVAILABLE"
				} else if halt != nil {
					failure = "BUSY"
				} else {
					incoming, probeStatus, halt = discover(ctx, r.Interface)
					if halt == nil {
						failure = "INTERFACE_UNAVAILABLE"
					}
				}
			case r.Op == "forget":
				if done != nil {
					failure = "BUSY"
				} else {
					keys.clear()
				}
			case r.Op == "pair_reply":
				switch {
				case pending == nil || pending.ctx.Err() != nil:
					failure = "UNAVAILABLE"
				case r.Session != active.Session || r.Generation != active.Generation:
					failure = "STALE_SESSION"
				case !validPIN(r.PIN):
					failure = "INVALID_PIN"
				default:
					pending.reply <- r.PIN
					pending = nil
				}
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
				r.PIN = ""
				if len(r.Credentials) > 0 {
					keys.load(r.Credentials)
					r.Credentials = nil
				}
				active = r
				seq = 0
				state = "connecting"
				if err := event("state"); err != nil {
					return err
				}
				session, release := context.WithCancel(ctx)
				stop = release
				if !desktop {
					session, controls = withFileControls(session)
					mixer = mixerState{Volume: -1}
					knownMixer = false
					if active.Mixer {
						levels = make(chan mixerState)
						session = context.WithValue(session, mixerKey{}, levels)
					}
					latest = newProgress(-1, -1, false)
					earlySample = false
					if active.Progress {
						samples = make(chan mediaProgress)
						session = context.WithValue(session, progressKey{}, samples)
					}
				}
				done = make(chan error, 1)
				playing = make(chan struct{})
				if !desktop && (r.Source.Subtitle != nil || r.Source.AudioTrack > 0 || (r.Route.Protocol != "dlna" && !r.Route.AudioOnly)) {
					preparing = make(chan bool)
				}
				if desktop {
					trace = newTransportTrace()
					transport = trace.events
				}
				consumed = true
				go func(result chan<- error, ready chan<- struct{}, phase chan<- bool) {
					defer release()
					ask := func(prompt context.Context) (string, error) {
						if desktop {
							return waitForPIN(prompt, challenges)
						}
						return askForPIN(prompt, challenges)
					}
					if desktop {
						// Closing ready publishes the detail to the IPC writer.
						result <- runDesktop(session, fd, r, ready, ask, &keys, &liveDetail, trace)
					} else {
						result <- run(session, r, ready, ask, &keys, phase)
					}
				}(done, playing, preparing)
			}
		}
	}
}

// Do not serialize receiver replies, paths, addresses or transport URLs.
func playbackCode(err error, legacy bool) string {
	switch {
	case errors.Is(err, errPlayRejected):
		return "PLAY_REJECTED"
	case errors.Is(err, errPlayTimeout):
		return "PLAY_TIMEOUT"
	case errors.Is(err, errPlayFailed):
		return "PLAY_FAILED"
	case errors.Is(err, errHTTPHeadOnly):
		return "HTTP_HEAD_ONLY"
	case errors.Is(err, errHTTPRejected):
		return "HTTP_REJECTED"
	case errors.Is(err, errHTTPNoData):
		return "HTTP_NO_DATA"
	case errors.Is(err, errHTTPPlaylistOnly):
		return "HTTP_PLAYLIST_ONLY"
	case errors.Is(err, errHTTPInterrupted):
		return "HTTP_INTERRUPTED"
	case errors.Is(err, errHTTPUnreachable):
		return "HTTP_UNREACHABLE"
	case errors.Is(err, errCapture):
		return "CAPTURE_FAILED"
	case errors.Is(err, errSubtitle):
		return "SUBTITLE_UNAVAILABLE"
	case errors.Is(err, errAudioTrack):
		return "AUDIO_TRACK_UNAVAILABLE"
	case errors.Is(err, errAdapt):
		return "TRANSCODER_FAILED"
	case errors.Is(err, errRoute):
		return "UNSUPPORTED_ROUTE"
	case legacy && errors.Is(err, errPair):
		return "AIRPLAY_AUTH_REQUIRED"
	case errors.Is(err, errPair):
		return "PAIRING_REJECTED"
	default:
		return "PLAYBACK_FAILED"
	}
}
