// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"io"
	"os/exec"
	"sync"
	"syscall"
	"time"

	"go2tv.app/screencast/capture"
	"go2tv.app/screencast/hls"
	"go2tv.app/screencast/ts"
	"golang.org/x/sys/unix"
)

func validDesktop(r request) bool {
	_, err := destination(r.Route)
	return err == nil && (!r.Route.AirPlay1 || r.Route.AirPlay1HLS) && !r.Route.AudioOnly && r.Session != "" && r.Generation > 0 &&
		r.Source.Kind == "desktop" && r.Source.Path == "" && r.Source.Node > 0 && r.Source.Node != ^uint32(0)
}

// Reserve the inherited descriptor before starting the command reader. Never
// reinterpret an fd allocated later by the Go runtime as a portal grant.
func serveDesktopIPC(parent context.Context, in io.Reader, out io.Writer, fd int) error {
	if fd < 3 {
		return errCapture
	}
	peer, err := syscall.Getpeername(fd)
	if err != nil {
		return errCapture
	}
	defer syscall.Close(fd)
	syscall.CloseOnExec(fd)
	kind, err := syscall.GetsockoptInt(fd, syscall.SOL_SOCKET, syscall.SO_TYPE)
	if _, ok := peer.(*syscall.SockaddrUnix); !ok || err != nil || kind != syscall.SOCK_STREAM {
		return errCapture
	}
	return sessionIPC(parent, in, out, fd)
}

func runDesktop(parent context.Context, fd int, r request, playing chan<- struct{}, askPIN func(context.Context) (string, error), keys *pairCache, detail *string, trace *transportTrace) error {
	defer syscall.Shutdown(fd, syscall.SHUT_RDWR)
	dst, err := destination(r.Route)
	if err != nil {
		return err
	}
	local, err := sourceAddress(r.Route, dst)
	if err != nil {
		return err
	}
	ffmpeg, err := exec.LookPath("ffmpeg")
	if err != nil {
		return errAdapt
	}
	if parent.Err() != nil {
		return parent.Err()
	}
	copyFD, err := unix.FcntlInt(uintptr(fd), unix.F_DUPFD_CLOEXEC, 3)
	if err != nil {
		return errCapture
	}
	release, err := capture.BindPortalWithAudio(copyFD, r.Source.Node, r.Source.Fill, r.Source.Window, r.Source.Economy, r.Source.Software, r.Source.AudioDevice)
	if err != nil {
		syscall.Close(copyFD)
		return errCapture
	}
	defer release()
	ctx, cancel := context.WithCancel(parent)
	defer cancel()
	// Interrupt a pending PipeWire negotiation on cancellation. Wait for any
	// callback before returning fd ownership to serveDesktopIPC.
	interrupted := make(chan struct{})
	interrupt := context.AfterFunc(ctx, func() { defer close(interrupted); syscall.Shutdown(fd, syscall.SHUT_RDWR) })
	defer func() {
		if !interrupt() {
			<-interrupted
		}
	}()

	audio := r.Source.desktopAudio()
	if r.Route.AirPlay1 {
		if !r.Route.AirPlay1HLS {
			return errRoute
		}
		gate := &legacyGate{ready: make(chan struct{})}
		mediaURL, stop, failed, err := serveGatedLive(ctx, local, dst.Addr().String(), nil, "", trace, gate)
		if err != nil {
			return err
		}
		finished := make(chan error, 1)
		var session *hls.Session
		defer func() {
			stop()
			if session != nil {
				session.Close()
			}
		}()
		return superviseLive(ctx, 15*time.Second, playing, trace.firstMedia, failed, finished, func() { stop(); cancel() }, nil,
			func(play context.Context, ready chan<- struct{}, _ pinPrompt) error {
				return playAirPlay1Accepted(play, r, mediaURL, ready, time.Second, func() error {
					gate.accepted.Store(true)
					if current, e := sourceAddress(r.Route, dst); e != nil || current != local || play.Err() != nil {
						return errRoute
					}
					session, err = startHLS(ffmpeg, audio)
					if err != nil {
						return errCapture
					}
					if play.Err() != nil {
						return play.Err()
					}
					if current, e := sourceAddress(r.Route, dst); e != nil || current != local {
						return errRoute
					}
					*detail = "video_only"
					if audio && capture.HasMonitor() {
						*detail = "live"
					}
					gate.dir = session.Dir()
					close(gate.ready)
					go func() {
						select {
						case e := <-session.Done():
							finished <- e
						case <-play.Done():
						}
					}()
					return nil
				})
			}, trace)
	}
	var stream io.ReadCloser
	var dir string
	var finished <-chan error
	if r.Route.Protocol == "dlna" {
		session, e := ts.Start(&ts.Options{FFmpegPath: ffmpeg, IncludeAudio: audio, StartupTimeout: 10 * time.Second, LogOutput: io.Discard})
		if e != nil {
			return errCapture
		}
		defer session.Close()
		stream = session.Stream()
		finished = session.Done()
	} else {
		session, e := startHLS(ffmpeg, audio)
		if e != nil {
			return errCapture
		}
		defer session.Close()
		dir = session.Dir()
		finished = session.Done()
	}
	if ctx.Err() != nil {
		return ctx.Err()
	}
	if current, e := sourceAddress(r.Route, dst); e != nil || current != local {
		return errRoute
	}
	*detail = "video_only"
	if audio && capture.HasMonitor() {
		*detail = "live"
	}
	peer := dst.Addr().String()
	mediaURL, closeHTTP, failed, err := serveTracedLive(ctx, local, peer, stream, dir, trace)
	if err != nil {
		return err
	}
	stopHTTP := sync.OnceFunc(closeHTTP)
	defer stopHTTP()
	return superviseLive(ctx, 15*time.Second, playing, trace.firstMedia, failed, finished, stopHTTP, askPIN,
		func(ctx context.Context, ready chan<- struct{}, pin pinPrompt) error {
			if stream != nil {
				return playDLNA(ctx, r, peer, local, mediaURL, "video/mp2t", ready, nil, stopHTTP)
			}
			return playRemote(ctx, r, mediaURL, "application/vnd.apple.mpegurl", ready, pin, keys)
		}, trace)
}

func startHLS(ffmpeg string, audio bool) (*hls.Session, error) {
	var nonce [16]byte
	rand.Read(nonce[:])
	return hls.Start(&hls.Options{FFmpegPath: ffmpeg, IncludeAudio: audio, StartupTimeout: 12 * time.Second, TempDirPrefix: "gnomecast-" + hex.EncodeToString(nonce[:]) + "-", LogOutput: io.Discard})
}

func (s sourceSpec) desktopAudio() bool {
	return s.Kind == "desktop" && s.AudioDevice != "none" && (s.Audio == nil || *s.Audio)
}
