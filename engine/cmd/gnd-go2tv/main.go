// Command gnd-go2tv exercises the Go2TV DLNA transport and private JSONL session protocol.
package main

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"flag"
	"fmt"
	"io"
	"mime"
	"net"
	"net/http"
	"net/url"
	"os"
	"os/signal"
	"path/filepath"
	"strings"
	"syscall"
	"time"

	"go2tv.app/go2tv/v3/soapcalls"
	"golang.org/x/net/netutil"
)

func main() {
	desktop := flag.Bool("ipc-desktop", false, "single portal-authorized desktop session on fd 3")
	receiver := flag.Bool("ipc-receiver", false, "universal cast receiver and relay session")
	ipc := flag.Bool("ipc", false, "JSONL session protocol")
	device := flag.String("device", "", "loopback renderer description URL")
	file := flag.String("file", "", "local media file")
	flag.Parse()
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	var err error
	if *desktop {
		err = serveDesktopIPC(ctx, os.Stdin, os.Stdout, 3)
	} else if *receiver {
		err = serveReceiverIPC(ctx, os.Stdin, os.Stdout)
	} else if *ipc {
		err = serveIPC(ctx, os.Stdin, os.Stdout)
	} else {
		r := request{Route: route{Protocol: "dlna", Location: *device, Interface: "lo"}}
		r.Source.Path = *file
		if dst, e := destination(r.Route); e != nil || !dst.Addr().IsLoopback() {
			err = errRoute
		} else {
			err = run(ctx, r, nil, nil, nil, nil)
		}
	}
	cancel()
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func dlnaHTTPClient(local string) *http.Client {
	return &http.Client{
		Transport:     &http.Transport{DialContext: (&net.Dialer{LocalAddr: &net.TCPAddr{IP: net.ParseIP(local)}}).DialContext, DisableKeepAlives: true, MaxResponseHeaderBytes: 16384},
		CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse },
	}
}

func controlURL(ctx context.Context, device, peer, local string) (string, string, error) {
	u, err := url.Parse(device)
	if err != nil || u.Scheme != "http" || u.Hostname() != peer || u.User != nil {
		return "", "", errRoute
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, device, nil)
	if err != nil {
		return "", "", errors.New("invalid description URL")
	}
	client := dlnaHTTPClient(local)
	resp, err := client.Do(req)
	if err != nil {
		return "", "", errors.New("description unavailable")
	}
	defer resp.Body.Close()
	const limit = 1 << 20
	data, err := io.ReadAll(io.LimitReader(resp.Body, limit+1))
	if resp.StatusCode != 200 || err != nil || len(data) > limit {
		return "", "", errors.New("invalid description response")
	}
	renderer, err := soapcalls.ParseDMRFromXML(data, u)
	if err != nil {
		return "", "", errors.New("missing AVTransport service")
	}
	endpoint, err := url.Parse(renderer.AvtransportControlURL)
	if err != nil || endpoint.Scheme != u.Scheme || endpoint.Host != u.Host || endpoint.User != nil {
		return "", "", errors.New("invalid control origin")
	}
	return endpoint.String(), renderingURL(u, renderer.RenderingControlURL), nil
}

// Refresh the deadline while a large transfer makes progress.
type mediaWriter struct{ http.ResponseWriter }

func (w mediaWriter) Write(data []byte) (int, error) {
	_ = http.NewResponseController(w.ResponseWriter).SetWriteDeadline(time.Now().Add(2 * time.Minute))
	return w.ResponseWriter.Write(data)
}

func mediaHandler(file *os.File, info os.FileInfo, path, mediaType, peer string) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		host, _, err := net.SplitHostPort(r.RemoteAddr)
		if err != nil || host != peer || r.URL.EscapedPath() != path || r.URL.RawQuery != "" {
			http.NotFound(w, r)
			return
		}
		if r.Method != "GET" && r.Method != "HEAD" {
			w.Header().Set("Allow", "GET, HEAD")
			w.WriteHeader(http.StatusMethodNotAllowed)
			return
		}
		w.Header().Set("Content-Type", mediaType)
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("X-Content-Type-Options", "nosniff")
		http.ServeContent(mediaWriter{w}, r, "", info.ModTime(), io.NewSectionReader(file, 0, info.Size()))
	}
}

func run(ctx context.Context, r request, playing chan<- struct{}, askPIN func(context.Context) (string, error), keys *pairCache, preparing chan<- bool) (result error) {

	dst, err := destination(r.Route)
	if err != nil {
		return err
	}
	peer := dst.Addr().String()
	local, err := sourceAddress(r.Route, dst)
	if err != nil {
		return err
	}
	if preparing != nil {
		select {
		case preparing <- true:
		case <-ctx.Done():
			return ctx.Err()
		}
	}
	var captions []byte
	if r.Route.Protocol == "cast" && !r.Route.AudioOnly && r.Source.Subtitle != nil {
		captions = castWebVTT(ctx, r.Source)
		if captions != nil {
			r.Source.Subtitle = nil
		}
	}
	filename, cleanup, err := prepareFile(ctx, r)
	if err != nil {
		return errors.Join(errAdapt, err)
	}
	defer cleanup()
	if preparing != nil {
		select {
		case preparing <- false:
		case <-ctx.Done():
			return ctx.Err()
		}
		// A long remux may outlive the original network connection.
		if current, e := sourceAddress(r.Route, dst); e != nil || current != local {
			return errRoute
		}
	}
	r.Source.Path = filename
	file, err := os.OpenFile(filename, os.O_RDONLY|syscall.O_NONBLOCK, 0)
	if err != nil {
		return errors.New("cannot open media")
	}
	defer file.Close()
	info, err := file.Stat()
	if err != nil || !info.Mode().IsRegular() {
		return errors.New("expected a regular file")
	}

	mediaType := mime.TypeByExtension(filepath.Ext(filename))
	if filepath.Ext(filename) == ".m4a" {
		mediaType = "audio/mp4"
	}
	if mediaType == "" {
		mediaType = "application/octet-stream"
	}
	if r.Route.AudioOnly && !strings.HasPrefix(mediaType, "audio/") {
		return errRoute
	}
	var token [24]byte
	rand.Read(token[:])
	path := "/" + hex.EncodeToString(token[:])
	listener, err := net.Listen("tcp4", net.JoinHostPort(local, "0"))
	if err != nil {
		return errors.New("cannot bind media socket")
	}
	defer listener.Close()
	handler := mediaHandler(file, info, path, mediaType, peer)
	if captions != nil {
		rand.Read(token[:])
		subPath := "/" + hex.EncodeToString(token[:]) + ".vtt"
		r.SubtitleURL = "http://" + listener.Addr().String() + subPath
		handler = castHandler(handler, path, subPath, peer, captions)
	}
	server := http.Server{
		Handler:     handler,
		ReadTimeout: 5 * time.Second, WriteTimeout: 2 * time.Minute,
		IdleTimeout: 10 * time.Second, MaxHeaderBytes: 8192,
	}
	done := make(chan error, 1)
	go func() { done <- server.Serve(netutil.LimitListener(listener, 16)) }()
	defer server.Close()
	mediaURL := "http://" + listener.Addr().String() + path
	if r.Route.Protocol != "dlna" {
		return playRemote(ctx, r, mediaURL, mediaType, playing, askPIN, keys)
	}
	return playDLNA(ctx, r, peer, local, mediaURL, mediaType, playing, done, func() { server.Close() })
}

func playDLNA(ctx context.Context, r request, peer, local, mediaURL, mediaType string, playing chan<- struct{}, done <-chan error, closeHTTP func()) (result error) {
	startup := ctx
	if r.Source.Kind != "desktop" {
		var cancel context.CancelFunc
		startup, cancel = context.WithTimeout(ctx, 10*time.Second)
		defer cancel()
	}
	control, rendering, err := controlURL(startup, r.Route.Location, peer, local)
	if err != nil {
		return playCommandError(ctx, r, err)
	}
	tv := soapcalls.TVPayload{
		ControlURL: control, PinnedIP: peer,
		MediaURL:  mediaURL,
		MediaType: mediaType, Seekable: r.Source.Kind != "desktop", LogOutput: io.Discard,
	}
	receiverStopped, replaced := false, false
	if err := tv.SetAVTransportURIContext(startup); err != nil {
		if r.Source.Kind == "desktop" {
			return playCommandError(ctx, r, err)
		}
		return errors.New("SetAVTransportURI failed")
	}
	defer func() {
		closeHTTP()
		if receiverStopped || replaced {
			return
		}
		stop, release := context.WithTimeout(context.Background(), 3*time.Second)
		defer release()
		if r.Source.Kind == "file" {
			// Bound the ownership check so a slow receiver cannot starve Stop.
			check, end := context.WithTimeout(stop, 500*time.Millisecond)
			position, err := tv.GetPositionInfoContext(check)
			end()
			if err == nil && position.TrackURI != "" && position.TrackURI != mediaURL {
				return
			}
		}
		if tv.PlayPauseStopSoapCallContext(stop, "Stop") != nil {
			result = errors.Join(result, errors.New("Stop failed"))
		}
	}()
	if err := tv.PlayPauseStopSoapCallContext(startup, "Play"); err != nil {
		if r.Source.Kind == "desktop" {
			return playCommandError(ctx, r, err)
		}
		return errors.New("Play failed")
	}
	markLiveAccepted(ctx)
	if playing != nil {
		for {
			state, err := tv.GetTransportInfoContext(startup)
			if err == nil && len(state) > 0 && state[0] == "PLAYING" {
				close(playing)
				break
			}
			select {
			case <-startup.Done():
				if ctx.Err() != nil {
					return nil
				}
				return errors.New("playback not confirmed")
			case <-time.After(500 * time.Millisecond):
			}
		}
	}
	var poll <-chan time.Time
	if playing != nil {
		ticker := time.NewTicker(time.Second)
		defer ticker.Stop()
		poll = ticker.C
	}
	var controls <-chan fileCommand
	if playing != nil && r.Source.Kind == "file" {
		controls = fileControls(ctx)
	}
	progress := controls != nil && wantsProgress(ctx)
	var actionClient *http.Client
	if progress {
		actionClient = dlnaHTTPClient(local)
	}
	var mixer *dlnaMixer
	if controls != nil && wantsMixer(ctx) {
		mixer = &dlnaMixer{client: dlnaHTTPClient(local), endpoint: rendering, tv: &tv, uri: mediaURL}
		var initial mixerState
		initial, replaced = mixer.initial(ctx)
		if ctx.Err() == nil {
			reportMixer(ctx, initial)
		}
	}
	var actionState string
	var actionExpiry time.Time
	var seekable bool
	failures := 0
	for {
		if ctx.Err() != nil {
			return nil
		}
		select {
		case <-ctx.Done():
			return nil
		case <-done:
			return errors.New("media server stopped unexpectedly")
		case cmd, open := <-controls:
			if !open {
				controls = nil
				continue
			}
			if ctx.Err() != nil || replaced {
				cmd.Finish(false)
				continue
			}
			if cmd.Mixer != "" {
				if mixer == nil {
					cmd.Finish(false)
					continue
				}
				state, ok, changed := mixer.apply(ctx, cmd)
				replaced = changed
				if ok && ctx.Err() == nil {
					cmd.FinishMixer(state)
				} else {
					cmd.Finish(false)
				}
				continue
			}
			if cmd.Seek {
				if !progress {
					cmd.Finish(false)
					continue
				}
				seek, cancel := context.WithTimeout(ctx, 4*time.Second)
				pos, total := int64(-1), int64(-1)
				if dlnaAllowsSeek(seek, actionClient, control) {
					pos, total, replaced = seekDLNA(seek, &tv, mediaURL, cmd.PositionMS, cmd.Pause)
				}
				if pos >= 0 && seek.Err() == nil {
					cmd.FinishSeek(pos, total)
				} else {
					cmd.Finish(false)
				}
				cancel()
				actionState = ""
				continue
			}
			ok, changed := controlDLNA(ctx, &tv, mediaURL, cmd.Pause)
			replaced = changed
			cmd.Finish(ok && ctx.Err() == nil)
		case <-poll:
			check, release := context.WithTimeout(ctx, 2*time.Second)
			status, e := tv.GetTransportInfoContext(check)
			release()
			if ctx.Err() != nil {
				return nil
			}
			if e != nil || len(status) == 0 {
				failures++
				if failures >= 3 {
					return errors.New("receiver lost")
				}
				continue
			}
			failures = 0
			if progress && !replaced && (status[0] == "PLAYING" || status[0] == "PAUSED_PLAYBACK") {
				query, cancel := context.WithTimeout(ctx, 900*time.Millisecond)
				pos, total, changed := dlnaPosition(query, &tv, mediaURL)
				replaced = changed
				if pos >= 0 && total > 0 && (actionState != status[0] || time.Now().After(actionExpiry)) {
					seekable = dlnaAllowsSeek(query, actionClient, control)
					actionState, actionExpiry = status[0], time.Now().Add(10*time.Second)
				}
				cancel()
				if ctx.Err() == nil {
					reportProgress(ctx, pos, total, seekable && pos >= 0 && total > 0)
				}
			}
			if status[0] == "STOPPED" || status[0] == "NO_MEDIA_PRESENT" {
				receiverStopped = true
				if r.Source.Kind != "file" {
					return nil
				}
				// STOPPED alone cannot distinguish a remote stop from natural EOS.
				if replaced || status[0] == "NO_MEDIA_PRESENT" {
					return errUnconfirmedEnd
				}
				final, release := context.WithTimeout(ctx, 2*time.Second)
				position, e := tv.GetPositionInfoContext(final)
				release()
				if e != nil || !atTrackEnd(position.TrackDuration, position.RelTime, position.TrackURI, mediaURL) {
					return errUnconfirmedEnd
				}
				return nil
			}
		}
	}
}

type dlnaTransport interface {
	GetTransportInfoContext(context.Context) ([]string, error)
	GetPositionInfoContext(context.Context) (soapcalls.PositionInfo, error)
	PlayPauseStopSoapCallContext(context.Context, string) error
}

// controlDLNA never sends Play to a stopped track. A different URI means that
// another controller owns this renderer, including its eventual Stop command.
func controlDLNA(parent context.Context, tv dlnaTransport, mediaURL string, pause bool) (confirmed, replaced bool) {
	ctx, cancel := context.WithTimeout(parent, 4*time.Second)
	defer cancel()
	action, from, target := "Play", "PAUSED_PLAYBACK", "PLAYING"
	if pause {
		action, from, target = "Pause", target, from
	}
	sent := false
	for ctx.Err() == nil {
		state, err := tv.GetTransportInfoContext(ctx)
		if err != nil || len(state) == 0 || ctx.Err() != nil {
			return false, false
		}
		position, err := tv.GetPositionInfoContext(ctx)
		if err != nil || position.TrackURI == "" || ctx.Err() != nil {
			return false, false
		}
		if position.TrackURI != mediaURL {
			return false, true
		}
		if state[0] == target {
			return true, false
		}
		if !sent {
			if state[0] != from || tv.PlayPauseStopSoapCallContext(ctx, action) != nil {
				return false, false
			}
			sent = true
			continue
		}
		if state[0] != from && state[0] != "TRANSITIONING" {
			return false, false
		}
		select {
		case <-ctx.Done():
			return false, false
		case <-time.After(200 * time.Millisecond):
		}
	}
	return false, false
}
