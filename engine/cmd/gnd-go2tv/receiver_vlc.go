// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"context"
	"fmt"
	"io"
	"net/http"
	"strings"
	"sync"
)

// VLC's /chromecast/ endpoint is a continuous Matroska stream. Subscribe the
// preview and transcoders to one GET, independent of any reader's lifetime.
type vlcSource struct {
	mu     sync.Mutex
	ctx    context.Context
	client *http.Client
	hub    *liveBroadcaster
}

func (r *castReceiver) prepareVLC(s *incomingStream) {
	if s.Protocol != "cast" || !s.Live || !strings.Contains(strings.ToLower(s.SourceURL), "/chromecast/") ||
		!strings.Contains(strings.ToLower(s.ContentType), "matroska") {
		return
	}
	parent := r.ctx
	if parent == nil {
		parent = context.Background()
	}
	ctx, cancel := context.WithCancel(parent)
	s.vlc = &vlcSource{ctx: ctx, client: http.DefaultClient}
	previous := s.cleanup
	s.cleanup = func() {
		cancel()
		if previous != nil {
			previous()
		}
	}
}

func (v *vlcSource) subscribe(r *castReceiver, s *incomingStream) (<-chan []byte, func()) {
	v.mu.Lock()
	defer v.mu.Unlock()
	if v.hub != nil {
		return v.hub.Subscribe()
	}
	hub := newLiveBroadcaster()
	hub.mkv = &matroskaReplay{}
	v.hub = hub
	ch, leave := hub.Subscribe()
	go func() {
		defer func() {
			v.mu.Lock()
			hub.Close()
			v.hub = nil
			v.mu.Unlock()
		}()
		req, err := http.NewRequestWithContext(v.ctx, http.MethodGet, s.SourceURL, nil)
		if err == nil {
			var resp *http.Response
			resp, err = v.client.Do(req)
			if err == nil {
				defer resp.Body.Close()
				if resp.StatusCode != http.StatusOK {
					err = fmt.Errorf("HTTP %d", resp.StatusCode)
				} else {
					_, err = io.CopyBuffer(hub, struct{ io.Reader }{resp.Body}, make([]byte, 32<<10))
				}
			}
		}
		if err != nil && v.ctx.Err() == nil {
			r.emitLog("relay", fmt.Sprintf("Lecture VLC interrompue : %v", err))
		}
	}()
	return ch, leave
}

// Keep the initialization bytes and a bounded tail starting on a Cluster.
// Checking the last three bytes also finds IDs split across HTTP reads.
type matroskaReplay struct {
	init, tail          []byte
	clustered, overflow bool
	last                int
}

var clusterID = []byte{0x1f, 0x43, 0xb6, 0x75}

func (m *matroskaReplay) add(p []byte) {
	// The most recent Cluster may start with delta frames. Keep its predecessor
	// when possible so a late reader can decode from an earlier key frame.
	const maxTail = 8 << 20
	start := max(0, len(m.tail)-3)
	m.tail = append(m.tail, p...)
	for {
		i := bytes.Index(m.tail[start:], clusterID)
		if i < 0 {
			break
		}
		i += start
		if !m.clustered {
			if m.overflow {
				break
			}
			m.init = bytes.Clone(m.tail[:i])
			m.last = i
			m.clustered = true
		}
		drop := m.last
		if m.overflow || len(m.tail)-drop > maxTail {
			drop = i
		}
		m.tail = append(m.tail[:0], m.tail[drop:]...)
		m.last = i - drop
		m.overflow = false
		start = m.last + len(clusterID)
	}
	if len(m.tail) > maxTail && m.last > 0 {
		m.tail = append(m.tail[:0], m.tail[m.last:]...)
		m.last = 0
	}
	if len(m.tail) > maxTail || (!m.clustered && len(m.tail) > 1<<20) {
		m.overflow = true
		m.tail = append(m.tail[:0], m.tail[len(m.tail)-3:]...)
	}
}
