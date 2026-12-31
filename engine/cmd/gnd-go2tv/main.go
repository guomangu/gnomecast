// Command gnd-go2tv exercises the Go2TV DLNA transport against a local fixture.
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
	"syscall"
	"time"

	"go2tv.app/go2tv/v3/soapcalls"
)

func main() {
	ipc := flag.Bool("ipc", false, "JSONL session protocol")
	device := flag.String("device", "", "loopback renderer description URL")
	file := flag.String("file", "", "local media file")
	flag.Parse()
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	var err error
	if *ipc {
		err = serveIPC(ctx, os.Stdin, os.Stdout)
	} else {
		err = run(ctx, *device, *file, nil)
	}
	cancel()
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func controlURL(ctx context.Context, device string) (string, error) {
	u, err := url.Parse(device)
	if err != nil || u.Scheme != "http" || u.Hostname() != "127.0.0.1" || u.Port() == "" || u.User != nil {
		return "", errors.New("expected http://127.0.0.1:PORT/description.xml")
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, device, nil)
	if err != nil {
		return "", errors.New("invalid description URL")
	}
	client := http.Client{
		Transport:     &http.Transport{DisableKeepAlives: true, MaxResponseHeaderBytes: 16384},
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

func mediaHandler(file *os.File, info os.FileInfo, path, mediaType string) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if r.URL.EscapedPath() != path || r.URL.RawQuery != "" {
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
		http.ServeContent(w, r, "", info.ModTime(), io.NewSectionReader(file, 0, info.Size()))
	}
}

func run(ctx context.Context, device, filename string, playing chan<- struct{}) (result error) {
	file, err := os.OpenFile(filename, os.O_RDONLY|syscall.O_NONBLOCK, 0)
	if err != nil {
		return errors.New("cannot open media")
	}
	defer file.Close()
	info, err := file.Stat()
	if err != nil || !info.Mode().IsRegular() {
		return errors.New("expected a regular file")
	}
	startup, cancel := context.WithTimeout(ctx, 10*time.Second)
	defer cancel()
	control, err := controlURL(startup, device)
	if err != nil {
		return err
	}
	mediaType := mime.TypeByExtension(filepath.Ext(filename))
	if mediaType == "" {
		mediaType = "application/octet-stream"
	}
	var token [24]byte
	rand.Read(token[:])
	path := "/" + hex.EncodeToString(token[:])
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		return errors.New("cannot bind media socket")
	}
	defer listener.Close()
	server := http.Server{
		Handler:     mediaHandler(file, info, path, mediaType),
		ReadTimeout: 5 * time.Second, WriteTimeout: 2 * time.Minute,
		IdleTimeout: 10 * time.Second, MaxHeaderBytes: 8192,
	}
	done := make(chan error, 1)
	go func() { done <- server.Serve(listener) }()
	tv := soapcalls.TVPayload{
		ControlURL: control, PinnedIP: "127.0.0.1",
		MediaURL:  "http://" + listener.Addr().String() + path,
		MediaType: mediaType, Seekable: true, LogOutput: io.Discard,
	}
	defer server.Close()
	if tv.SetAVTransportURIContext(startup) != nil {
		return errors.New("SetAVTransportURI failed")
	}
	defer func() {
		server.Close()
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
	select {
	case <-ctx.Done():
		return nil
	case <-done:
		return errors.New("media server stopped unexpectedly")
	}
}
