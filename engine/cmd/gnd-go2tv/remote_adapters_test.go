package main

import (
	"context"
	"errors"
	"go2tv.app/go2tv/v3/airplaycast"
	"go2tv.app/go2tv/v3/airplaycreds"
	"go2tv.app/go2tv/v3/castprotocol"
	"testing"
	"time"
)

type fakeRemote struct {
	subtitle                                             string
	connected, stopped, finished, closed, paired, loaded bool
	live                                                 bool
	polls                                                int
	cancel                                               context.CancelFunc
}

func (f *fakeRemote) ForceClose() error { f.closed = true; return nil }
func (f *fakeRemote) next() (string, string) {
	f.polls++
	if f.polls == 1 {
		return "PLAYING", ""
	}
	if f.cancel != nil {
		f.cancel()
	}
	return "IDLE", "FINISHED"
}

const testRemoteURL = "http://127.0.0.1:9000/token"

type castDouble struct{ *fakeRemote }

func (c castDouble) ConnectContext(context.Context) error { c.connected = true; return nil }
func (c castDouble) LoadMediaContext(_ context.Context, r castprotocol.LoadRequest) error {
	c.loaded = r.SubtitleURL == c.subtitle && c.connected && r.MediaURL == testRemoteURL && r.Live == c.live && ((!c.live && r.ContentType == "video/mp4") || (c.live && r.ContentType == "application/vnd.apple.mpegurl"))
	return nil
}
func (c castDouble) GetStatus() (*castprotocol.CastStatus, error) {
	state, reason := c.next()
	return &castprotocol.CastStatus{PlayerState: state, IdleReason: reason}, nil
}
func (c castDouble) StopAndClose(time.Duration) { c.stopped = true }

type airDouble struct{ *fakeRemote }

func (c airDouble) Connect(context.Context) error {
	if !c.paired {
		return airplaycast.ErrPairingRequired
	}
	c.connected = true
	return nil
}
func (c airDouble) Load(_ context.Context, r airplaycast.LoadRequest) error {
	c.loaded = c.connected && r.URL == testRemoteURL && !r.Image && r.Live == c.live
	return nil
}
func (c airDouble) GetStatus(context.Context) (airplaycast.Status, error) {
	state, reason := c.next()
	return airplaycast.Status{PlayerState: state, IdleReason: reason}, nil
}
func (c airDouble) Finish() error { c.finished = true; return nil }
func (c airDouble) Stop() error   { c.stopped = true; return nil }

func TestRemoteAdapters(t *testing.T) {
	for _, protocol := range []string{"cast", "airplay"} {
		for _, mode := range []string{"finish", "cancel", "desktop"} {
			t.Run(protocol+"/"+mode, func(t *testing.T) {
				ctx, cancel := context.WithCancel(context.Background())
				defer cancel()
				f := &fakeRemote{live: mode == "desktop"}
				interrupted := mode == "cancel"
				if interrupted {
					f.cancel = cancel
				}
				r := request{Route: route{Protocol: protocol, Device: "unit", Interface: "dummy0", Location: "169.254.1.2:9001"}}
				if protocol == "cast" && mode == "finish" {
					r.SubtitleURL = testRemoteURL + ".vtt"
					f.subtitle = r.SubtitleURL
				}
				adapters := remoteAdapters{
					interval: time.Millisecond,
					cast: func(addr string) (castSession, error) {
						if addr != "cast://"+r.Route.Location {
							t.Fatal("cast destination")
						}
						return castDouble{f}, nil
					},
					air: func(cfg airplaycast.Config) airSession {
						if cfg.Addr != r.Route.Location || cfg.DeviceID != r.Route.Device || cfg.Store == nil {
							t.Fatal("airplay destination")
						}
						return airDouble{f}
					},
					pair: func(ctx context.Context, cfg airplaycast.PairConfig) (airplaycreds.Record, error) {
						pin, err := cfg.PIN(ctx)
						if pin != "1234" || err != nil || cfg.Store == nil || cfg.Addr != r.Route.Location {
							t.Fatal("pairing")
						}
						f.paired = true
						return airplaycreds.Record{}, nil
					},
				}
				playing := make(chan struct{})
				mime := "video/mp4"
				if f.live {
					r.Source.Kind = "desktop"
					mime = "application/vnd.apple.mpegurl"
				}
				err := adapters.play(ctx, r, testRemoteURL, mime, playing, func(context.Context) (string, error) { return "1234", nil }, &pairCache{})
				if interrupted && !errors.Is(err, context.Canceled) || !interrupted && err != nil {
					t.Fatal("result", err)
				}
				select {
				case <-playing:
				default:
					t.Fatal("missing playback confirmation")
				}
				if !f.closed || !f.loaded || f.polls != 2 || f.stopped != interrupted || f.finished != (protocol == "airplay" && !interrupted) || f.paired != (protocol == "airplay") {
					t.Fatalf("unexpected lifecycle %+v", f)
				}
			})
		}
	}
}

type replacedCast struct{ castDouble }

func (c replacedCast) GetStatus() (*castprotocol.CastStatus, error) {
	c.polls++
	return &castprotocol.CastStatus{MediaSessionID: c.polls, PlayerState: "PLAYING"}, nil
}

type replacedAir struct{ airDouble }

func (c replacedAir) GetStatus(context.Context) (airplaycast.Status, error) {
	c.polls++
	return airplaycast.Status{ItemID: uint64(c.polls), PlayerState: "PLAYING"}, nil
}

func TestReplacementLeavesNewMediaAlone(t *testing.T) {
	for _, protocol := range []string{"cast", "airplay"} {
		f := &fakeRemote{paired: true}
		r := request{Route: route{Protocol: protocol, Device: "test", Interface: "dummy0", Location: "169.254.1.2:9001"}, Source: sourceSpec{Kind: "file"}}
		a := remoteAdapters{interval: time.Millisecond, cast: func(string) (castSession, error) { return replacedCast{castDouble{f}}, nil }, air: func(airplaycast.Config) airSession { return replacedAir{airDouble{f}} }}
		ctx, cancel := context.WithTimeout(t.Context(), time.Second)
		err := a.play(ctx, r, testRemoteURL, "video/mp4", make(chan struct{}), nil, &pairCache{})
		cancel()
		if !errors.Is(err, errReplaced) || f.stopped || f.finished || !f.closed {
			t.Fatal(protocol, err, f)
		}
	}
}

type cancelCast struct {
	castDouble
	latest int
}

func (c cancelCast) GetStatus() (*castprotocol.CastStatus, error) {
	c.polls++
	switch c.polls {
	case 1:
		return &castprotocol.CastStatus{MediaSessionID: 17, PlayerState: "PLAYING"}, nil
	case 2:
		// Cancellation during an old poll. Its result is not a fresh identity check.
		c.cancel()
		return &castprotocol.CastStatus{MediaSessionID: 17, PlayerState: "PAUSED"}, nil
	default:
		if c.latest < 0 {
			return nil, errors.New("unavailable")
		}
		return &castprotocol.CastStatus{MediaSessionID: c.latest, PlayerState: "PAUSED"}, nil
	}
}

func TestCastFileStopRechecksSession(t *testing.T) {
	for _, latest := range []int{17, 18, 0, -1} {
		ctx, cancel := context.WithTimeout(t.Context(), 2*time.Second)
		f := &fakeRemote{cancel: cancel}
		r := request{Route: route{Protocol: "cast", Device: "test", Interface: "dummy0", Location: "169.254.1.2:9001"}, Source: sourceSpec{Kind: "file"}}
		a := remoteAdapters{interval: time.Millisecond, cast: func(string) (castSession, error) { return cancelCast{castDouble{f}, latest}, nil }}
		err := a.play(ctx, r, testRemoteURL, "video/mp4", make(chan struct{}), nil, &pairCache{})
		cancel()
		if !errors.Is(err, context.Canceled) || f.polls != 3 || f.stopped != (latest == 17) || !f.closed {
			t.Fatal(latest, err, f)
		}
	}
}
