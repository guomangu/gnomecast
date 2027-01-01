// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"fmt"
	"io"
	"math"
	"net"
	"net/http"
	"net/url"
	"strconv"
	"strings"
	"time"

	"howett.net/plist"
)

type airEvents struct {
	listener *net.TCPListener
	timing   *net.UDPConn
	queue    chan []byte
	done     chan struct{}
	stopped  chan struct{}
}

func (e *airEvents) close() {
	close(e.done)
	e.listener.Close()
	e.timing.Close()
	<-e.stopped
}
func (e *airEvents) run(peer net.IP, secret []byte) {
	defer close(e.stopped)
	defer e.listener.Close()
	e.listener.SetDeadline(time.Now().Add(12 * time.Second))
	for {
		c, err := e.listener.AcceptTCP()
		if err != nil {
			return
		}
		if !peer.Equal(c.RemoteAddr().(*net.TCPAddr).IP) {
			c.Close()
			continue
		}
		e.listener.Close()
		defer c.Close()
		enc, err := newHAPEventConn(c, secret)
		if err != nil {
			return
		}
		br := bufio.NewReader(enc)
		for seq := 1; ; seq++ {
			select {
			case <-e.done:
				return
			case b := <-e.queue:
				c.SetDeadline(time.Now().Add(3 * time.Second))
				if _, err := fmt.Fprintf(enc, "POST /event HTTP/1.1\r\nHost: localhost\r\nCSeq: %d\r\nContent-Type: application/x-apple-binary-plist\r\nContent-Length: %d\r\n\r\n", seq, len(b)); err != nil {
					return
				}
				if _, err := enc.Write(b); err != nil {
					return
				}
				// ACKs may be RTSP or HTTP. Only an empty acknowledgement is expected.
				for i := 0; ; i++ {
					line, err := br.ReadSlice('\n')
					if err != nil || i > 64 {
						return
					}
					if len(line) <= 2 {
						break
					}
				}
			}
		}
	}
}
func (s *airControlSession) openEvents(timing int) error {
	if s.local.To4() == nil || s.peer.To4() == nil {
		return fmt.Errorf("IPv4 requise")
	}
	ln, err := net.ListenTCP("tcp4", &net.TCPAddr{IP: s.local})
	if err != nil {
		return err
	}
	c, err := net.ListenUDP("udp4", &net.UDPAddr{IP: s.local})
	if err != nil {
		ln.Close()
		return err
	}
	e := &airEvents{listener: ln, timing: c, queue: make(chan []byte, 16), done: make(chan struct{}), stopped: make(chan struct{})}
	s.events = e
	go e.run(s.peer, s.secret)
	if timing > 0 && timing <= 65535 {
		go probeTime(c, s.peer, timing)
	}
	return nil
}
func (s *airControlSession) event(m map[string]any) {
	if s.events == nil {
		return
	}
	raw, err := plist.Marshal(m, plist.BinaryFormat)
	if err != nil {
		return
	}
	b, err := plist.Marshal(map[string]any{"type": "sendCommand", "params": map[string]any{"data": raw}}, plist.BinaryFormat)
	if err != nil {
		return
	}
	select {
	case s.events.queue <- b:
	default:
		s.owner.parent.emitLog("airplay", "Canal d’événements saturé")
	}
}
func airNumber(v any) float64 {
	switch x := v.(type) {
	case uint64:
		return float64(x)
	case int64:
		return float64(x)
	case float64:
		if !math.IsNaN(x) && !math.IsInf(x, 0) {
			return x
		}
	case int:
		return float64(x)
	}
	return 0
}
func (s *airControlSession) info() map[string]any {
	position := s.position
	rate := 0
	if s.state == "playing" {
		position += time.Since(s.started).Seconds()
		rate = 1
	}
	return map[string]any{"playbackState": s.state, "rate": rate, "position": map[string]any{"value": int64(position * 1000), "timescale": 1000, "flags": 1, "epoch": 0}, "item": map[string]any{"uuid": s.itemID}}
}
func (s *airControlSession) notifyControl(action string, v any) {
	if s.mediaID == "" {
		return
	}
	s.owner.parent.controlStream(s.mediaID, action, v)
}
func (s *airControlSession) command(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	if r.Method != "POST" || len(s.secret) == 0 || !s.video {
		w.WriteHeader(403)
		return
	}
	if id := r.Header.Get("X-Apple-StreamID"); id != "" && id != "1" {
		w.WriteHeader(454)
		return
	}
	b, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 256<<10))
	var m map[string]any
	if _, e := plist.Unmarshal(b, &m); err != nil || e != nil {
		w.WriteHeader(400)
		return
	}
	if params, ok := m["params"].(map[string]any); ok {
		if inner, ok := params["data"].([]byte); ok {
			m = nil
			if _, err := plist.Unmarshal(inner, &m); err != nil {
				w.WriteHeader(400)
				return
			}
		}
	}
	item, _ := m["item"].(map[string]any)
	id, _ := item["uuid"].(string)
	kind, _ := m["type"].(string)
	if id != "" && kind != "insertPlayQueueItem" && id != s.itemID {
		w.WriteHeader(409)
		return
	}
	switch kind {
	case "insertPlayQueueItem":
		raw, _ := item["Content-Location"].(string)
		u, err := url.Parse(raw)
		if err != nil || u.Hostname() == "" || u.User != nil || (u.Scheme != "http" && u.Scheme != "https") || id == "" {
			w.WriteHeader(400)
			return
		}
		if s.itemID != id || s.mediaID == "" {
			if s.mediaID != "" {
				s.owner.parent.clearIncomingStream(s.mediaID, "replaced")
			}
			s.mediaID = randomStreamID()
			s.itemID = id
			s.started = time.Now()
			s.position = 0
			s.state = "playing"
			live := strings.HasSuffix(strings.ToLower(u.Path), ".m3u8")
			s.owner.parent.setIncomingStream(&incomingStream{ID: s.mediaID, Kind: "url", Protocol: "airplay", Sender: senderHost(r), Title: titleFromURL(raw, "AirPlay 2"), ContentType: guessMediaContentType(raw, "video/mp4"), SourceURL: raw, Live: live, CreatedAt: time.Now()})
			s.owner.parent.emitLog("airplay", "URL vidéo AirPlay 2 reçue")
		}
	case "removePlayQueueItem":
		if s.mediaID != "" {
			s.owner.parent.clearIncomingStream(s.mediaID, "sender_stopped")
			s.mediaID = ""
		}
		s.state = "stopped"
	case "setRate":
		if s.mediaID == "" {
			w.WriteHeader(455)
			return
		}
		if airNumber(m["rate"]) == 0 {
			if s.state == "playing" {
				s.position += time.Since(s.started).Seconds()
			}
			s.state = "paused"
			s.notifyControl("pause", nil)
		} else if s.state != "playing" {
			s.state = "playing"
			s.started = time.Now()
			s.notifyControl("play", nil)
		}
	case "seek":
		cm, _ := m["time"].(map[string]any)
		scale := airNumber(cm["timescale"])
		if scale <= 0 || s.mediaID == "" {
			w.WriteHeader(400)
			return
		}
		pos := airNumber(cm["value"]) / scale
		if pos < 0 || pos > 864000 {
			w.WriteHeader(400)
			return
		}
		s.position = pos
		s.started = time.Now()
		s.notifyControl("seek", pos)
	case "setProperty", "playbackInfo":
	default:
		w.WriteHeader(501)
		return
	}
	if msg, ok := m["messageID"]; ok {
		s.event(map[string]any{"kind": "response", "messageID": msg, "info": s.info()})
	}
	if kind != "playbackInfo" && kind != "setProperty" {
		s.event(map[string]any{"type": "playbackState", "name": s.state, "params": s.info()})
	}
	w.WriteHeader(200)
}
func sendPlist(w http.ResponseWriter, v map[string]any) {
	b, err := plist.Marshal(v, plist.BinaryFormat)
	if err != nil {
		w.WriteHeader(500)
		return
	}
	w.Header().Set("Content-Type", "application/x-apple-binary-plist")
	w.Header().Set("Content-Length", strconv.Itoa(len(b)))
	w.Write(b)
}
func (s *airControlSession) setup(w http.ResponseWriter, b []byte) {
	if len(s.secret) == 0 {
		w.WriteHeader(470)
		return
	}
	var d map[string]any
	if _, err := plist.Unmarshal(b, &d); err != nil {
		w.WriteHeader(400)
		return
	}
	if _, ok := d["streams"]; !ok {
		if mode, _ := d["timingProtocol"].(string); mode != "" && mode != "NTP" && mode != "None" {
			w.WriteHeader(461)
			return
		}
		if s.events == nil {
			if err := s.openEvents(int(airNumber(d["timingPort"]))); err != nil {
				s.owner.parent.emitLog("airplay", err.Error())
				w.WriteHeader(500)
				return
			}
		}
		sendPlist(w, map[string]any{"eventPort": s.events.listener.Addr().(*net.TCPAddr).Port, "timingPort": udpPort(s.events.timing)})
		return
	}
	streams, _ := d["streams"].([]any)
	if len(streams) != 1 || s.events == nil {
		w.WriteHeader(455)
		return
	}
	st, _ := streams[0].(map[string]any)
	typ := int(airNumber(st["type"]))
	reply := map[string]any{"type": typ, "streamID": 1}
	switch typ {
	case 130:
		if s.audio != nil {
			w.WriteHeader(455)
			return
		}
		s.video = true
		s.state = "stopped"
	case 96:
		if s.video || s.audio != nil {
			w.WriteHeader(455)
			return
		}
		key, _ := st["shk"].([]byte)
		p, err := apAudioParams(int(airNumber(st["spf"])), int(airNumber(st["sr"])), int(airNumber(st["ct"])), int(airNumber(st["audioFormat"])), key)
		if err != nil {
			s.owner.parent.emitLog("airplay", err.Error())
			w.WriteHeader(461)
			return
		}
		a, err := s.startAudio(p, 0, int(airNumber(st["controlPort"])), true)
		if err != nil {
			s.owner.parent.emitLog("airplay", err.Error())
			w.WriteHeader(500)
			return
		}
		reply["dataPort"] = udpPort(a.data)
		reply["controlPort"] = udpPort(a.control)
	default:
		s.owner.parent.emitLog("airplay", fmt.Sprintf("Type de flux non pris en charge : %d", typ))
		w.WriteHeader(461)
		return
	}
	sendPlist(w, map[string]any{"streams": []any{reply}})
}
func (s *airControlSession) control(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	b, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 256<<10))
	if err != nil {
		w.WriteHeader(413)
		return
	}
	switch r.Method {
	case "ANNOUNCE":
		if s.audio != nil || len(s.secret) != 0 {
			w.WriteHeader(455)
			return
		}
		p, err := parseRAOP(string(b))
		s.announced = nil
		if err != nil {
			s.owner.parent.emitLog("airplay", err.Error())
			w.WriteHeader(415)
			return
		}
		s.announced = &p
	case "SETUP":
		transport := r.Header.Get("Transport")
		if transport == "" {
			s.setup(w, b)
			return
		}
		if s.announced == nil || !strings.HasPrefix(transport, "RTP/AVP/UDP") {
			w.WriteHeader(461)
			return
		}
		timing, feedback := 0, 0
		for _, val := range strings.Split(transport, ";") {
			if x, ok := strings.CutPrefix(strings.TrimSpace(val), "control_port="); ok {
				feedback, _ = strconv.Atoi(x)
			}
			if x, ok := strings.CutPrefix(strings.TrimSpace(val), "timing_port="); ok {
				timing, _ = strconv.Atoi(x)
			}
		}
		a, err := s.startAudio(*s.announced, timing, feedback, false)
		if err != nil {
			s.owner.parent.emitLog("airplay", err.Error())
			w.WriteHeader(500)
			return
		}
		w.Header().Set("Transport", a.transport())
		w.Header().Set("Session", "1")
	case "RECORD", "FLUSH", "PAUSE":
		if a := s.audio; a != nil {
			a.mu.Lock()
			if r.Method == "FLUSH" {
				a.resetQueue()
				a.seen = false
			} else {
				a.running = r.Method == "RECORD"
				if !a.running {
					a.resetQueue()
				}
			}
			a.mu.Unlock()
			w.Header().Set("Audio-Latency", "11025")
		}
	case "TEARDOWN":
		s.close()
		s.video = false
		s.announced = nil
	case "GET_PARAMETER":
		if strings.Contains(string(b), "volume") {
			s.owner.parent.mu.Lock()
			v := s.owner.parent.volume
			s.owner.parent.mu.Unlock()
			w.Header().Set("Content-Type", "text/parameters")
			fmt.Fprintf(w, "volume: %.6f\r\n", float64(v)*0.30-30)
			return
		}
	case "SET_PARAMETER":
		if strings.HasPrefix(r.Header.Get("Content-Type"), "text/parameters") {
			for _, line := range strings.Split(string(b), "\n") {
				if str, ok := strings.CutPrefix(line, "volume:"); ok {
					db, err := strconv.ParseFloat(strings.TrimSpace(str), 64)
					if err == nil && !math.IsNaN(db) && db <= 0 {
						s.notifyControl("volume", max(0, int(math.Round((db+30)/0.30))))
					}
				}
			}
		}
	}
	w.Header().Set("Content-Length", "0")
	w.WriteHeader(200)
}
