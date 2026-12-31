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
	ipc := flag.Bool("ipc", false, "JSONL session protocol")
	device := flag.String("device", "", "loopback renderer description URL")
	file := flag.String("file", "", "local media file")
	flag.Parse()
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	var err error
	if *desktop {
		err = serveDesktopIPC(ctx, os.Stdin, os.Stdout, 3)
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

func controlURL(ctx context.Context, device, peer, local string) (string, error) {
	u, err := url.Parse(device)
	if err != nil || u.Scheme != "http" || u.Hostname() != peer || u.User != nil {
		return "", errRoute
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, device, nil)
	if err != nil {
		return "", errors.New("invalid description URL")
	}
	client := http.Client{
		Transport:     &http.Transport{DialContext: (&net.Dialer{LocalAddr: &net.TCPAddr{IP: net.ParseIP(local)}}).DialContext, DisableKeepAlives: true, MaxResponseHeaderBytes: 16384},
		CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse },
	}
	resp, err := client.Do(req)
	if err != nil {
		return "", errors.New("description unavailable")
	}
	defer resp.Body.Close()
	const limit = 1 << 20
	data, err := io.ReadAll(io.LimitReader(resp.Body, limit+1))
	if resp.StatusCode != 200 || err != nil || len(data) > limit {
		return "", errors.New("invalid description response")
	}
	renderer, err := soapcalls.ParseDMRFromXML(data, u)
	if err != nil {
		return "", errors.New("missing AVTransport service")
	}
	endpoint, err := url.Parse(renderer.AvtransportControlURL)
	if err != nil || endpoint.Scheme != u.Scheme || endpoint.Host != u.Host || endpoint.User != nil {
		return "", errors.New("invalid control origin")
	}
	return endpoint.String(), nil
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
	control, err := controlURL(startup, r.Route.Location, peer, local)
	if err != nil {
		return err
	}
	tv := soapcalls.TVPayload{
		ControlURL: control, PinnedIP: peer,
		MediaURL:  mediaURL,
		MediaType: mediaType, Seekable: r.Source.Kind != "desktop", LogOutput: io.Discard,
	}
	receiverStopped := false
	if tv.SetAVTransportURIContext(startup) != nil {
		return errors.New("SetAVTransportURI failed")
	}
	defer func() {
		closeHTTP()
		if receiverStopped {
			return
		}
		stop, release := context.WithTimeout(context.Background(), 3*time.Second)
		defer release()
		if tv.PlayPauseStopSoapCallContext(stop, "Stop") != nil {
			result = errors.Join(result, errors.New("Stop failed"))
		}
	}()
	if tv.PlayPauseStopSoapCallContext(startup, "Play") != nil {
		return errors.New("Play failed")
	}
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
	failures := 0
	for {
		select {
		case <-ctx.Done():
			return nil
		case <-done:
			return errors.New("media server stopped unexpectedly")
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
			if status[0] == "STOPPED" || status[0] == "NO_MEDIA_PRESENT" {
				receiverStopped = true
				if r.Source.Kind != "file" {
					return nil
				}
				// STOPPED alone cannot distinguish a remote stop from natural EOS.
				if status[0] == "NO_MEDIA_PRESENT" {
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
