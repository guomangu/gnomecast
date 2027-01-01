// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"io"
	"net"
	"net/http"
	"net/netip"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"golang.org/x/net/netutil"
)

var liveSegment = regexp.MustCompile(`^segment_[0-9]{3,18}\.ts$`)

// The directory is private to one HLS session. Serve only the filenames that
// its muxer produces, never an index, staging file or redirected path.
func liveHandler(prefix, peer string, stream io.Reader, dir string, report func(error)) http.HandlerFunc {
	return tracedLiveHandler(prefix, peer, stream, dir, report, nil)
}

func tracedLiveHandler(prefix, peer string, stream io.Reader, dir string, report func(error), trace *transportTrace) http.HandlerFunc {
	return gatedLiveHandler(prefix, peer, stream, dir, report, trace, nil)
}

// Before /play succeeds, a receiver may probe the playlist. Expose no
// media at that point. Once accepted, wait for the encoder's real playlist.
type legacyGate struct {
	accepted atomic.Bool
	ready    chan struct{}
	dir      string
}

func gatedLiveHandler(prefix, peer string, stream io.Reader, dir string, report func(error), trace *transportTrace, gate *legacyGate) http.HandlerFunc {
	var claimed atomic.Bool
	return func(w http.ResponseWriter, r *http.Request) {
		host, _, err := net.SplitHostPort(r.RemoteAddr)
		name, match := strings.CutPrefix(r.URL.EscapedPath(), prefix)
		if err != nil || host != peer {
			http.NotFound(w, r)
			return
		}
		if trace != nil {
			w = &transportWriter{ResponseWriter: w, trace: trace, head: r.Method == http.MethodHead,
				media: stream != nil || liveSegment.MatchString(name)}
		}
		if !match || r.URL.RawQuery != "" || r.URL.ForceQuery {
			http.NotFound(w, r)
			return
		}
		if r.Method != http.MethodGet && r.Method != http.MethodHead {
			w.Header().Set("Allow", "GET, HEAD")
			w.WriteHeader(http.StatusMethodNotAllowed)
			return
		}
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("X-Content-Type-Options", "nosniff")
		if stream != nil {
			if name != "live.ts" {
				http.NotFound(w, r)
				return
			}
			// A TS pipe is not seekable. Ignore Range and never claim a length.
			w.Header().Set("Content-Type", "video/mp2t")
			w.Header().Set("Accept-Ranges", "none")
			w.Header().Set("transferMode.dlna.org", "Streaming")
			w.Header().Set("contentFeatures.dlna.org", "DLNA.ORG_OP=00;DLNA.ORG_CI=1")
			if r.Method == http.MethodHead {
				w.WriteHeader(http.StatusOK)
				return
			}
			if requested := r.Header.Get("Range"); requested != "" && requested != "bytes=0-" {
				w.WriteHeader(http.StatusRequestedRangeNotSatisfiable)
				return
			}
			if !claimed.CompareAndSwap(false, true) {
				w.WriteHeader(http.StatusConflict)
				return
			}
			w.WriteHeader(http.StatusOK)
			rc := http.NewResponseController(w)
			if err := rc.Flush(); err != nil {
				report(err)
				return
			}
			_, err = io.Copy(deadlineWriter{dst: mediaWriter{w}, rc: rc, timeout: 30 * time.Second}, stream)
			if err == nil {
				err = io.EOF
			}
			report(err)
			return
		}
		if name != "playlist.m3u8" && !liveSegment.MatchString(name) {
			http.NotFound(w, r)
			return
		}
		directory := dir
		if gate != nil {
			if !gate.accepted.Load() {
				if name != "playlist.m3u8" {
					http.NotFound(w, r)
					return
				}
				w.Header().Set("Content-Type", "application/vnd.apple.mpegurl")
				w.WriteHeader(http.StatusOK)
				if r.Method == http.MethodGet {
					_, _ = io.WriteString(w, "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n#EXT-X-MEDIA-SEQUENCE:0\n")
				}
				return
			}
			select {
			case <-gate.ready:
				directory = gate.dir
			case <-r.Context().Done():
				return
			}
		}
		path := filepath.Join(directory, name)
		st, err := os.Lstat(path)
		if err != nil || !st.Mode().IsRegular() {
			http.NotFound(w, r)
			return
		}
		f, err := os.Open(path)
		if err != nil {
			http.NotFound(w, r)
			return
		}
		defer f.Close()
		current, err := f.Stat()
		if err != nil || !os.SameFile(st, current) {
			http.NotFound(w, r)
			return
		}
		if name == "playlist.m3u8" {
			w.Header().Set("Content-Type", "application/vnd.apple.mpegurl")
		} else {
			w.Header().Set("Content-Type", "video/mp2t")
		}
		http.ServeContent(mediaWriter{w}, r, name, st.ModTime(), f)
	}
}

type deadlineWriter struct {
	dst     io.Writer
	rc      *http.ResponseController
	timeout time.Duration
}

func (d deadlineWriter) Write(p []byte) (int, error) {
	_ = d.rc.SetWriteDeadline(time.Now().Add(d.timeout))
	return d.dst.Write(p)
}

func liveAddress(addr string) bool {
	ip, err := netip.ParseAddr(addr)
	return err == nil && ip.Is4() && (ip.IsPrivate() || ip.IsLinkLocalUnicast() || addr == "127.0.0.1")
}

// The caller validates the selected network with sourceAddress first and
// owns the underlying screencast session, including the TS reader.
func serveLive(ctx context.Context, local, peer string, stream io.ReadCloser, dir string) (string, func(), <-chan error, error) {
	return serveTracedLive(ctx, local, peer, stream, dir, nil)
}

func serveTracedLive(ctx context.Context, local, peer string, stream io.ReadCloser, dir string, trace *transportTrace) (string, func(), <-chan error, error) {
	return serveGatedLive(ctx, local, peer, stream, dir, trace, nil)
}

func serveGatedLive(ctx context.Context, local, peer string, stream io.ReadCloser, dir string, trace *transportTrace, gate *legacyGate) (string, func(), <-chan error, error) {
	if !liveAddress(local) || !liveAddress(peer) || (local == "127.0.0.1") != (peer == "127.0.0.1") || (stream == nil) == (dir == "" && gate == nil) {
		return "", nil, nil, errRoute
	}
	if err := ctx.Err(); err != nil {
		return "", nil, nil, err
	}
	var token [24]byte
	rand.Read(token[:])
	prefix := "/" + hex.EncodeToString(token[:]) + "/"
	name := "playlist.m3u8"
	if stream != nil {
		name = "live.ts"
	}
	ln, err := net.Listen("tcp4", net.JoinHostPort(local, "0"))
	if err != nil {
		return "", nil, nil, err
	}
	trace.listen(ln.Addr().(*net.TCPAddr).Port)
	done := make(chan error, 1)
	report := func(err error) {
		select {
		case done <- err:
		default:
		}
	}
	server := &http.Server{Handler: gatedLiveHandler(prefix, peer, stream, dir, report, trace, gate), ReadHeaderTimeout: 5 * time.Second, ReadTimeout: 10 * time.Second, WriteTimeout: 30 * time.Second, IdleTimeout: 15 * time.Second, MaxHeaderBytes: 16 << 10}
	var once sync.Once
	closeServer := func() { once.Do(func() { trace.stop(); _ = server.Close(); _ = ln.Close() }) }
	unregister := context.AfterFunc(ctx, closeServer)
	go func() {
		if err := server.Serve(netutil.LimitListener(ln, 8)); err != http.ErrServerClosed {
			report(err)
		}
	}()
	return "http://" + ln.Addr().String() + prefix + name, func() { unregister(); closeServer() }, done, nil
}
