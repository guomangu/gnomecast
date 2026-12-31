package main

import (
	"context"
	"errors"
	"io"
	"log/slog"
	"net"
	"strconv"
	"strings"
	"sync"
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
	mu      sync.Mutex
	records map[string]string
}

func (p *pairCache) String(k string) string { p.mu.Lock(); defer p.mu.Unlock(); return p.records[k] }
func (p *pairCache) SetString(k, v string) {
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.records == nil {
		p.records = make(map[string]string)
	}
	p.records[k] = v
}
func (p *pairCache) clear() { p.mu.Lock(); defer p.mu.Unlock(); clear(p.records) }

type remoteStatus func(context.Context) (string, string, error)

func monitorRemote(ctx context.Context, playing chan<- struct{}, status remoteStatus, interval time.Duration) error {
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
		var timeout <-chan struct{}
		if playing != nil {
			timeout = start.Done()
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-timeout:
			return start.Err()
		case <-tick.C:
		}
	}
}

func playRemote(ctx context.Context, r request, mediaURL, mime string, playing chan<- struct{}, askPIN func(context.Context) (string, error), keys *pairCache) error {
	rt := r.Route
	host, port, err := net.SplitHostPort(rt.Location)
	n, e := strconv.ParseUint(port, 10, 16)
	ip := net.ParseIP(host)
	if err != nil || e != nil || n == 0 || ip == nil || !ip.IsGlobalUnicast() || rt.Device == "" || rt.Interface == "" {
		return errors.New("invalid receiver route")
	}
	if rt.AudioOnly && !strings.HasPrefix(mime, "audio/") {
		return errors.New("audio receiver requires audio")
	}
	setup, cancel := context.WithTimeout(ctx, 2*time.Minute)
	defer cancel()
	switch rt.Protocol {
	case "cast":
		c, err := castprotocol.NewCastClient("cast://" + rt.Location)
		if err != nil {
			return err
		}
		defer c.ForceClose()
		if err = c.ConnectContext(setup); err != nil {
			return err
		}
		if err = c.LoadMediaContext(setup, castprotocol.LoadRequest{MediaURL: mediaURL, ContentType: mime}); err != nil {
			return err
		}
		shutdown := sync.OnceFunc(func() { c.StopAndClose(time.Second) })
		stop := context.AfterFunc(ctx, shutdown)
		defer stop()
		err = monitorRemote(ctx, playing, func(p context.Context) (string, string, error) {
			abort := context.AfterFunc(p, func() {
				if ctx.Err() == nil {
					c.ForceClose()
				}
			})
			defer abort()
			s, e := c.GetStatus()
			if e != nil {
				return "", "", e
			}
			return s.PlayerState, s.IdleReason, nil
		}, time.Second)
		if err != nil {
			shutdown()
		}
		return err
	case "airplay":
		store := airplaycreds.NewPrefsStore(keys, rt.Interface+"\x00"+rt.Device+"\x00"+rt.Location)
		log := slog.New(slog.DiscardHandler)
		c := airplaycast.New(airplaycast.Config{Addr: rt.Location, DeviceID: rt.Device, AudioOnly: rt.AudioOnly, Store: store, Logger: log, SenderName: "Gnomecast"})
		defer c.ForceClose()
		err = c.Connect(setup)
		if errors.Is(err, airplaycast.ErrPairingRequired) && !errors.Is(err, airplay.ErrPasswordRequired) && askPIN != nil {
			_, err = airplaycast.Pair(setup, airplaycast.PairConfig{Addr: rt.Location, DeviceID: rt.Device, Store: store, PIN: askPIN, Logger: log, SenderName: "Gnomecast"})
			if err == nil {
				err = c.Connect(setup)
			}
		}
		if err != nil {
			return err
		}
		req := airplaycast.LoadRequest{URL: mediaURL, Image: strings.HasPrefix(mime, "image/")}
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
			return err
		}
		err = monitorRemote(ctx, playing, func(p context.Context) (string, string, error) {
			s, e := c.GetStatus(p)
			return s.PlayerState, s.IdleReason, e
		}, time.Second)
		if err == nil {
			return c.Finish()
		}
		c.Stop()
		return err
	default:
		return errors.New("unsupported remote protocol")
	}
}
