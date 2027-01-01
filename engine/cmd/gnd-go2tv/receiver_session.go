// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"context"
	"errors"
	"io"
	"net"
	"net/http"
	"sync"
	"time"
)

type hapKey struct{}
type airKey struct{}

func withHAPSession(r *http.Request, s *hapSession) *http.Request {
	return r.WithContext(context.WithValue(r.Context(), hapKey{}, s))
}
func hapSessionFor(r *http.Request) *hapSession {
	s, _ := r.Context().Value(hapKey{}).(*hapSession)
	return s
}

// One control connection owns its pairing, event channel, clocks and media.
// Hold the HTTP server's speculative read during the plaintext -> HAP switch.
type airControlSession struct {
	pairing         hapSession
	secret          []byte
	owner           *airplayReceiver
	local, peer     net.IP
	mediaID, itemID string
	state           string
	started         time.Time
	position        float64
	audio           *raopStream
	announced       *audioParams
	video           bool
	events          *airEvents
}

func (s *airControlSession) close() {
	if s.audio != nil {
		s.audio.close()
		s.audio = nil
	}
	if s.events != nil {
		s.events.close()
		s.events = nil
	}
	if s.mediaID != "" {
		s.owner.parent.clearIncomingStream(s.mediaID, "sender_stopped")
		s.mediaID = ""
	}
	s.itemID = ""
	s.state = "stopped"
}

type pendingSwitch struct {
	mu   sync.Mutex
	gate chan struct{}
}

func (p *pendingSwitch) begin() { p.mu.Lock(); p.gate = make(chan struct{}); p.mu.Unlock() }
func (p *pendingSwitch) pending() bool {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.gate != nil
}
func (p *pendingSwitch) finish() {
	p.mu.Lock()
	if p.gate != nil {
		close(p.gate)
		p.gate = nil
	}
	p.mu.Unlock()
}
func (p *pendingSwitch) wait() error {
	p.mu.Lock()
	g := p.gate
	p.mu.Unlock()
	if g == nil {
		return nil
	}
	select {
	case <-g:
		return nil
	case <-time.After(15 * time.Second):
		return errors.New("pairing timeout")
	}
}

type bufferedAirConn struct {
	net.Conn
	reader io.Reader
}

func (b bufferedAirConn) Read(p []byte) (int, error) { return b.reader.Read(p) }

func (a *airplayReceiver) bind(ctx context.Context, conn net.Conn) context.Context {
	c, ok := conn.(*rtspHTTPConn)
	if !ok {
		return ctx
	}
	s := &airControlSession{owner: a}
	if addr, ok := conn.LocalAddr().(*net.TCPAddr); ok {
		s.local = addr.IP
	}
	if addr, ok := conn.RemoteAddr().(*net.TCPAddr); ok {
		s.peer = addr.IP
	}
	c.session = s
	s.pairing.activate = func(secret []byte) error {
		if len(s.secret) != 0 {
			return errors.New("HAP already active")
		}
		secured, err := newHAPConn(bufferedAirConn{c.Conn, c.br}, secret)
		if err != nil {
			return err
		}
		s.secret = append([]byte(nil), secret...)
		c.br = bufio.NewReaderSize(secured, 8192)
		c.output = secured
		return nil
	}
	return context.WithValue(ctx, airKey{}, c)
}
func (a *airplayReceiver) serve(mux http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		c, ok := r.Context().Value(airKey{}).(*rtspHTTPConn)
		if !ok {
			mux.ServeHTTP(w, r)
			return
		}
		s := c.session
		switch r.URL.Path {
		case "/pair-setup", "/pair-verify", "/pair-pin-start":
			if r.URL.Path != "/pair-pin-start" {
				if !c.switching.pending() {
					w.WriteHeader(400)
					return
				}
				defer c.switching.finish()
			}
			if r.RequestURI != r.URL.Path || r.Method != "POST" || len(s.secret) != 0 || r.ContentLength < 0 || r.ContentLength > 16384 {
				http.Error(w, "invalid pairing request", 400)
				return
			}
			echoAirPlayHeaders(w, r)
			a.hap.handle(w, withHAPSession(r, &s.pairing))
			return
		case "/command":
			s.command(w, r)
			return
		}
		switch r.Method {
		case "ANNOUNCE", "SETUP", "RECORD", "PAUSE", "FLUSH", "TEARDOWN", "GET_PARAMETER", "SET_PARAMETER":
			s.control(w, r)
			return
		}
		mux.ServeHTTP(w, r)
	})
}
