// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"net/http"
	"sync"

	"go2tv.app/screencast/capture"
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
	trace                 *transportTrace
	media, accepted, sent bool
}

func (w *transportWriter) Unwrap() http.ResponseWriter { return w.ResponseWriter }

func (w *transportWriter) WriteHeader(code int) {
	w.accepted = code == http.StatusOK || code == http.StatusPartialContent
	if w.accepted {
		w.trace.advance(false)
	}
	w.ResponseWriter.WriteHeader(code)
}

func (w *transportWriter) Write(data []byte) (int, error) {
	n, err := w.ResponseWriter.Write(data)
	if w.media && w.accepted && !w.sent && n > 0 && err == nil {
		// net/http may have only buffered the first chunk. Require a successful flush.
		err = http.NewResponseController(w.ResponseWriter).Flush()
		if err == nil {
			w.sent = true
			w.trace.advance(true)
		}
	}
	return n, err
}
