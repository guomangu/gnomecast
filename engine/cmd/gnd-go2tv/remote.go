package main

import (
	"context"
	"errors"
	"io"
	"log/slog"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"go2tv.app/go2tv/v3/airplay"
	"go2tv.app/go2tv/v3/airplaycast"
	"go2tv.app/go2tv/v3/airplaycreds"
	"go2tv.app/go2tv/v3/castprotocol"
	"go2tv.app/go2tv/v3/utils"
)

// Implement Preferences in process memory only. One store per route prevents
// address fallback from carrying credentials over to a different device.
type pairCache struct {
	mu       sync.Mutex
	records  map[string]string
	onChange func(map[string]string)
}

func (p *pairCache) String(k string) string { p.mu.Lock(); defer p.mu.Unlock(); return p.records[k] }
func (p *pairCache) SetString(k, v string) {
	p.mu.Lock()
	if p.records == nil {
		p.records = make(map[string]string)
	}
	changed := p.records[k] != v
	p.records[k] = v
	var snap map[string]string
	cb := p.onChange
	if changed && cb != nil {
		snap = make(map[string]string, len(p.records))
		for rk, rv := range p.records {
			snap[rk] = rv
		}
	}
	p.mu.Unlock()
	if snap != nil {
		cb(snap)
	}
}
func (p *pairCache) load(records map[string]string) {
	if len(records) == 0 {
		return
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.records == nil {
		p.records = make(map[string]string, len(records))
	}
	for k, v := range records {
		if k != "" && v != "" && len(p.records) < 32 {
			p.records[k] = v
		}
	}
}
func (p *pairCache) clear() { p.mu.Lock(); defer p.mu.Unlock(); clear(p.records) }

type remoteStatus func(context.Context) (string, string, error)

func monitorRemote(ctx context.Context, playing chan<- struct{}, status remoteStatus, interval time.Duration) error {
	return monitorRemoteControlled(ctx, playing, status, interval, nil)
}

var errReplaced = errors.New("remote session replaced")
var errNoControl = errors.New("remote control unavailable")

type remoteControl func(context.Context, bool) error

// Poll immediately before a command so a replacement detected between
// regular polls cannot receive it. Never infer success from the write alone.
func confirmRemote(ctx context.Context, pause bool, status remoteStatus, control remoteControl, interval time.Duration) (bool, error) {
	p, cancel := context.WithTimeout(ctx, 4*time.Second)
	defer cancel()
	target := "PLAYING"
	if pause {
		target = "PAUSED"
	}
	for first := true; ; first = false {
		if p.Err() != nil {
			return false, nil
		}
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
			return false, errors.New("receiver stopped during command")
		}
		if state == target {
			return true, nil
		}
		if first {
			if state != "PLAYING" && state != "PAUSED" {
				return false, nil
			}
			if err := control(p, pause); err != nil {
				if errors.Is(err, errReplaced) {
					return false, err
				}
				return false, nil
			}
			continue
		}
		select {
		case <-p.Done():
			return false, nil
		case <-time.After(min(interval, 200*time.Millisecond)):
		}
	}
}

func monitorRemoteControlled(ctx context.Context, playing chan<- struct{}, status remoteStatus, interval time.Duration, control remoteControl) error {
	return monitorWithProgress(ctx, playing, status, interval, control, nil, nil)
}

func monitorWithProgress(ctx context.Context, playing chan<- struct{}, status remoteStatus, interval time.Duration, control remoteControl, progress *remoteProgress, mixer *remoteMixer) error {
	commands := fileControls(ctx)
	unavailable := wantsMixer(ctx) && mixer == nil && commands != nil && control != nil
	if control == nil {
		commands = nil
	}
	tick := time.NewTicker(interval)
	defer tick.Stop()
	start, cancel := context.WithTimeout(ctx, 45*time.Second)
	defer cancel()
	for {
		if err := ctx.Err(); err != nil {
			return err
		}
		poll, done := context.WithTimeout(ctx, 10*time.Second)
		state, reason, err := status(poll)
		done()
		if ctx.Err() != nil {
			return ctx.Err()
		}
		if err != nil {
			return err
		}
		switch state {
		case "PLAYING":
			if playing != nil {
				close(playing)
				playing = nil
				cancel()
			}
		case "IDLE":
			if playing == nil && reason == "FINISHED" {
				return nil
			}
			if playing == nil || reason != "" {
				return errors.New("receiver stopped unexpectedly")
			}
		}
		if playing == nil && wantsMixer(ctx) {
			if mixer != nil {
				reportMixer(ctx, mixer.state)
			} else if unavailable {
				reportMixer(ctx, mixerState{Volume: -1})
				unavailable = false
			}
		}
		var timeout <-chan struct{}
		if playing != nil {
			timeout = start.Done()
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-timeout:
			return start.Err()
		case cmd, ok := <-commands:
			if !ok {
				commands = nil
				continue
			}
			if ctx.Err() != nil || playing != nil || control == nil {
				cmd.Finish(false)
				continue
			}
			var terminal error
			if cmd.Mixer != "" {
				var ok bool
				ok, terminal = mixer.confirm(ctx, status, cmd)
				if ok && ctx.Err() == nil {
					cmd.FinishMixer(mixer.state)
				} else {
					// Publish a revoked capability together with the rejection.
					// A new command can arrive before the next status poll.
					if mixer != nil && terminal == nil && ctx.Err() == nil {
						select {
						case cmd.mixed <- mixer.state.checked():
						default:
						}
					}
					cmd.Finish(false)
				}
			} else if cmd.Seek {
				var ok bool
				ok, terminal = progress.confirm(ctx, status, cmd.PositionMS, cmd.Pause)
				if ok && ctx.Err() == nil {
					cmd.FinishSeek(progress.position, progress.duration)
				} else {
					cmd.Finish(false)
				}
			} else {
				var confirmed bool
				confirmed, terminal = confirmRemote(ctx, cmd.Pause, status, control, interval)
				cmd.Finish(confirmed && ctx.Err() == nil)
			}
			if errors.Is(terminal, io.EOF) {
				return nil
			}
			if terminal != nil {
				return terminal
			}
		case <-tick.C:
		}
	}
}

type castSession interface {
	ConnectContext(context.Context) error
	LoadMediaContext(context.Context, castprotocol.LoadRequest) error
	GetStatus() (*castprotocol.CastStatus, error)
	StopAndClose(time.Duration)
	ForceClose() error
}
type airSession interface {
	Connect(context.Context) error
	Load(context.Context, airplaycast.LoadRequest) error
	GetStatus(context.Context) (airplaycast.Status, error)
	Stop() error
	Finish() error
	ForceClose() error
}
type remoteAdapters struct {
	cast     func(string) (castSession, error)
	air      func(airplaycast.Config) airSession
	pair     func(context.Context, airplaycast.PairConfig) (airplaycreds.Record, error)
	interval time.Duration
}

func playRemote(ctx context.Context, r request, mediaURL, mime string, playing chan<- struct{}, askPIN func(context.Context) (string, error), keys *pairCache) error {
	adapters := remoteAdapters{
		cast:     func(addr string) (castSession, error) { return castprotocol.NewCastClient(addr) },
		air:      func(cfg airplaycast.Config) airSession { return airplaycast.New(cfg) },
		pair:     airplaycast.Pair,
		interval: time.Second,
	}
	return adapters.play(ctx, r, mediaURL, mime, playing, askPIN, keys)
}

func (a remoteAdapters) play(ctx context.Context, r request, mediaURL, mime string, playing chan<- struct{}, askPIN func(context.Context) (string, error), keys *pairCache) error {
	rt := r.Route
	if rt.AirPlay1 {
		return playAirPlay1(ctx, r, mediaURL, playing, a.interval)
	}
	_, err := destination(rt)
	if err != nil {
		return err
	}
	if rt.AudioOnly && !strings.HasPrefix(mime, "audio/") {
		return errors.New("audio receiver requires audio")
	}
	setup := ctx
	if r.Source.Kind != "desktop" {
		var cancel context.CancelFunc
		setup, cancel = context.WithTimeout(ctx, 2*time.Minute)
		defer cancel()
	}
	switch rt.Protocol {
	case "cast":
		c, err := a.cast("cast://" + rt.Location)
		if err != nil {
			return playCommandError(ctx, r, err)
		}
		defer c.ForceClose()
		if err = c.ConnectContext(setup); err != nil {
			return playCommandError(ctx, r, err)
		}
		if err = c.LoadMediaContext(setup, castprotocol.LoadRequest{SubtitleURL: r.SubtitleURL, MediaURL: mediaURL, ContentType: mime, Live: r.Source.Kind == "desktop"}); err != nil {
			return playCommandError(ctx, r, err)
		}
		markLiveAccepted(ctx)
		var mixer *remoteMixer
		if r.Source.Kind == "file" && wantsMixer(ctx) {
			client, _ := c.(castMixer)
			mixer = &remoteMixer{client: client, state: mixerState{Volume: -1}}
		}
		var session int
		var replaced atomic.Bool
		shutdown := sync.OnceFunc(func() {
			if !replaced.Load() {
				c.StopAndClose(time.Second)
			}
		})
		if r.Source.Kind != "file" {
			stop := context.AfterFunc(ctx, shutdown)
			defer stop()
		}
		// One in-flight read at most. A timed-out control may leave a status
		// read pending, but does not tear down an otherwise healthy Cast session.
		type castRead struct {
			status *castprotocol.CastStatus
			err    error
		}
		var pending chan castRead
		readStatus := func(p context.Context) (*castprotocol.CastStatus, error) {
			if p.Err() != nil {
				return nil, p.Err()
			}
			if pending == nil {
				pending = make(chan castRead, 1)
				go func(out chan<- castRead) {
					s, e := c.GetStatus()
					out <- castRead{s, e}
				}(pending)
			}
			select {
			case <-p.Done():
				return nil, p.Err()
			case read := <-pending:
				pending = nil
				if read.err != nil {
					return nil, read.err
				}
				if read.status == nil {
					return nil, errNoControl
				}
				return read.status, nil
			}
		}
		var progress remoteProgress
		if seek, ok := c.(interface{ SeekSession(int, int64, bool) error }); ok && r.Source.Kind == "file" && wantsProgress(ctx) {
			progress.seek = func(p context.Context, target int64, paused bool) error {
				id := session
				result := make(chan error, 1)
				go func() {
					if p.Err() != nil {
						result <- p.Err()
						return
					}
					result <- seek.SeekSession(id, target, paused)
				}()
				select {
				case <-p.Done():
					return p.Err()
				case err := <-result:
					return err
				}
			}
		}
		err = monitorWithProgress(ctx, playing, func(p context.Context) (string, string, error) {
			s, e := readStatus(p)
			if e != nil {
				return "", "", e
			}
			if s.MediaSessionID > 0 {
				if session != 0 && session != s.MediaSessionID {
					replaced.Store(true)
					return "", "", errReplaced
				}
				session = s.MediaSessionID
			} else if session != 0 && s.PlayerState != "IDLE" {
				replaced.Store(true)
				return "", "", errReplaced
			}
			if r.Source.Kind == "file" && s.PlayerState != "IDLE" {
				if mixer != nil && (s.PlayerState == "PLAYING" || s.PlayerState == "PAUSED") {
					mixer.read(p, session)
				}
				progress.update(p, float64(s.CurrentTime), float64(s.Duration), float64(s.Duration), session > 0 && s.StreamType == "BUFFERED")
			}
			return s.PlayerState, s.IdleReason, nil
		}, a.interval, func(p context.Context, pause bool) error {
			actions, ok := c.(interface {
				Pause() error
				Play() error
			})
			if r.Source.Kind != "file" || !ok || session == 0 || p.Err() != nil {
				return errNoControl
			}
			// Cast's synchronous API has no context. Keep cancellation responsive.
			result := make(chan error, 1)
			go func() {
				if p.Err() != nil {
					result <- p.Err()
					return
				}
				if pause {
					result <- actions.Pause()
				} else {
					result <- actions.Play()
				}
			}()
			select {
			case err := <-result:
				return err
			case <-p.Done():
				return p.Err()
			}
		}, &progress, mixer)
		if err != nil {
			if r.Source.Kind == "file" {
				if session == 0 || replaced.Load() {
					return err
				}
				// A poll started before cancellation cannot authorize STOP. Drain it
				// first, then obtain fresh evidence under one shared deadline.
				check, cancel := context.WithTimeout(context.Background(), 750*time.Millisecond)
				defer cancel()
				if pending != nil {
					prior, e := readStatus(check)
					if e != nil || prior.MediaSessionID != session {
						return err
					}
				}
				latest, e := readStatus(check)
				if e != nil || check.Err() != nil || latest.MediaSessionID != session || latest.PlayerState == "IDLE" {
					return err
				}
			}
			shutdown()
		}
		return err
	case "airplay":
		store := airplaycreds.NewPrefsStore(keys, rt.Interface+"\x00"+rt.Device+"\x00"+rt.Location)
		log := slog.New(slog.DiscardHandler)
		c := a.air(airplaycast.Config{Addr: rt.Location, DeviceID: rt.Device, AudioOnly: rt.AudioOnly, Store: store, Logger: log, SenderName: "Gnomecast"})
		defer c.ForceClose()
		err = c.Connect(setup)
		if errors.Is(err, airplaycast.ErrPairingRequired) && !errors.Is(err, airplay.ErrPasswordRequired) && askPIN != nil {
			_, err = a.pair(setup, airplaycast.PairConfig{Addr: rt.Location, DeviceID: rt.Device, Store: store, PIN: askPIN, Logger: log, SenderName: "Gnomecast"})
			if err != nil {
				return errors.Join(errPair, err)
			}
			err = c.Connect(setup)
		}
		if err != nil {
			if r.Source.Kind == "desktop" && (errors.Is(err, airplay.ErrPasswordRequired) || errors.Is(err, airplaycast.ErrPairingRequired)) {
				return errPair
			}
			return playCommandError(ctx, r, err)
		}
		req := airplaycast.LoadRequest{URL: mediaURL, Live: r.Source.Kind == "desktop", SubtitleTrack: -1, Image: strings.HasPrefix(mime, "image/")}
		if rt.AudioOnly {
			req.PCM = func(p context.Context, start time.Duration) (io.ReadCloser, error) {
				if p.Err() != nil {
					return nil, p.Err()
				}
				ffmpeg, e := utils.ResolveFFmpegPath("")
				if e != nil {
					return nil, e
				}
				return utils.OpenAudioPCM(r.Source.Path, &utils.TranscodeOptions{FFmpegPath: ffmpeg, SeekSeconds: int(start / time.Second)}), nil
			}
		}
		if err = c.Load(setup, req); err != nil {
			if r.Source.Kind == "desktop" && (errors.Is(err, airplay.ErrPasswordRequired) || errors.Is(err, airplaycast.ErrPairingRequired)) {
				return errPair
			}
			return playCommandError(ctx, r, err)
		}
		markLiveAccepted(ctx)
		var item uint64
		replaced := false
		var progress remoteProgress
		if seek, ok := c.(interface {
			Seek(context.Context, int) error
		}); ok && r.Source.Kind == "file" && wantsProgress(ctx) && !req.Image {
			progress.seek = func(p context.Context, target int64, paused bool) error { return seek.Seek(p, int(target/1000)) }
		}
		err = monitorWithProgress(ctx, playing, func(p context.Context) (string, string, error) {
			s, e := c.GetStatus(p)
			if e == nil {
				if item != 0 && item != s.ItemID && (s.ItemID != 0 || s.PlayerState != "IDLE") {
					replaced = true
					return "", "", errReplaced
				}
				item = s.ItemID
				if r.Source.Kind == "file" && s.PlayerState != "IDLE" {
					progress.update(p, s.Current, s.Duration, s.SeekableEnd, item != 0 && !s.Live)
				}
			}
			return s.PlayerState, s.IdleReason, e
		}, a.interval, func(p context.Context, pause bool) error {
			actions, ok := c.(interface {
				Pause(context.Context) error
				Play(context.Context) error
			})
			if !ok || r.Source.Kind != "file" || item == 0 || req.Image || p.Err() != nil {
				return errNoControl
			}
			if pause {
				return actions.Pause(p)
			}
			return actions.Play(p)
		}, &progress, nil)
		if replaced {
			return errReplaced
		}
		if err == nil {
			return c.Finish()
		}
		if r.Source.Kind == "file" {
			if item == 0 {
				return err
			}
			check, cancel := context.WithTimeout(context.Background(), 750*time.Millisecond)
			defer cancel()
			latest, e := c.GetStatus(check)
			if e != nil || check.Err() != nil || latest.ItemID != item || latest.PlayerState == "IDLE" {
				return err
			}
		}
		c.Stop()
		return err
	default:
		return errors.New("unsupported remote protocol")
	}
}
