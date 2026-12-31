// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"errors"
	"net/http"
	"sync"

	"go2tv.app/screencast/capture"
)

var (
	errHTTPHeadOnly     = errors.New("receiver only checked media headers")
	errHTTPRejected     = errors.New("receiver request rejected")
	errHTTPNoData       = errors.New("media requested without confirmed bytes")
	errHTTPPlaylistOnly = errors.New("receiver only requested the playlist")
	errHTTPInterrupted  = errors.New("media delivery interrupted")
)

type transportPhase struct {
	encoder string
	phase   string
	port    int
}

// One desktop session, three monotonic transitions. HTTP handlers never
// write JSON, wait for the UI or publish anything after the stop barrier.
type transportTrace struct {
	mu                         sync.Mutex
	port                       int
	diagnosis                  error
	requested, sending, closed bool
	events                     chan transportPhase
	firstMedia                 chan struct{}
}

func newTransportTrace() *transportTrace {
	return &transportTrace{events: make(chan transportPhase, 3), firstMedia: make(chan struct{})}
}

func (t *transportTrace) listen(port int) {
	if t == nil {
		return
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	if !t.closed && t.port == 0 {
		t.port = port
		t.events <- transportPhase{phase: "listening", port: port}
	}
}

// Only observations from the expected peer reach this method. No request
// metadata is retained, even when a path or range was rejected.
func (t *transportTrace) observe(head, media, accepted bool) {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.closed || t.port == 0 || t.sending || t.diagnosis == errHTTPNoData {
		return
	}
	switch {
	case !accepted:
		t.diagnosis = errHTTPRejected
	case head:
		if t.diagnosis == nil {
			t.diagnosis = errHTTPHeadOnly
		}
	case media:
		t.diagnosis = errHTTPNoData
	default:
		t.diagnosis = errHTTPPlaylistOnly
	}
}

func (t *transportTrace) httpFailure() error {
	if t == nil {
		return errHTTPUnreachable
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.sending {
		return errHTTPInterrupted
	}
	if t.diagnosis != nil {
		return t.diagnosis
	}
	return errHTTPUnreachable
}

func (t *transportTrace) advance(sent bool) {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.closed || t.port == 0 {
		return
	}
	if !t.requested {
		t.requested = true
		t.events <- transportPhase{phase: "requested", port: t.port}
	}
	if sent && !t.sending {
		t.sending = true
		t.events <- transportPhase{phase: "sending", port: t.port, encoder: capture.DesktopEncoder()}
		close(t.firstMedia)
	}
}

func (t *transportTrace) stop() {
	if t == nil {
		return
	}
	t.mu.Lock()
	t.closed = true
	t.mu.Unlock()
}

type transportWriter struct {
	http.ResponseWriter
	trace                       *transportTrace
	head, media, accepted, sent bool
}

func (w *transportWriter) Unwrap() http.ResponseWriter { return w.ResponseWriter }

func (w *transportWriter) WriteHeader(code int) {
	w.accepted = code == http.StatusOK || code == http.StatusPartialContent
	w.trace.observe(w.head, w.media, w.accepted)
	if w.accepted && !w.head {
		w.trace.advance(false)
	}
	w.ResponseWriter.WriteHeader(code)
}

func (w *transportWriter) Write(data []byte) (int, error) {
	n, err := w.ResponseWriter.Write(data)
	if !w.head && w.media && w.accepted && !w.sent && n > 0 && err == nil {
		// net/http may have only buffered the first chunk. Require a successful flush.
		err = http.NewResponseController(w.ResponseWriter).Flush()
		if err == nil {
			w.sent = true
			w.trace.advance(true)
		}
	}
	return n, err
}
