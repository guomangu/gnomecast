// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"crypto/cipher"
	"encoding/binary"
	"errors"
	"fmt"
	"math"
	"net"
	"strconv"
	"strings"
	"sync"
	"time"

	"golang.org/x/crypto/chacha20poly1305"
)

type audioParams struct {
	alac      bool
	rate, spf int
	payload   byte
	aead      cipher.AEAD
}

func parseRAOP(sdp string) (audioParams, error) {
	var p audioParams
	var format string
	for _, line := range strings.Split(sdp, "\n") {
		line = strings.TrimSpace(line)
		switch {
		case strings.HasPrefix(line, "a=rtpmap:"):
			f := strings.Fields(strings.TrimPrefix(line, "a=rtpmap:"))
			if len(f) != 2 {
				return p, errors.New("invalid rtpmap")
			}
			pt, err := strconv.ParseUint(f[0], 10, 7)
			if err != nil {
				return p, err
			}
			p.payload = byte(pt)
			switch strings.ToLower(f[1]) {
			case "applelossless", "applelossless/44100/2":
				p.alac = true
				p.rate = 44100
			case "l16/44100/2":
				p.rate = 44100
			case "l16/48000/2":
				p.rate = 48000
			default:
				return p, errors.New("codec RAOP non pris en charge")
			}
		case strings.HasPrefix(line, "a=fmtp:"):
			format = strings.TrimPrefix(line, "a=fmtp:")
		case strings.Contains(strings.ToLower(line), "aeskey:") || strings.HasPrefix(line, "a=aesiv:"):
			return p, errors.New("chiffrement RAOP propriétaire non pris en charge")
		}
	}
	if p.rate == 0 {
		return p, errors.New("missing audio format")
	}
	if p.alac {
		f := strings.Fields(format)
		if len(f) != 12 || f[0] != strconv.Itoa(int(p.payload)) || f[3] != "16" || f[7] != "2" || f[11] != "44100" {
			return p, errors.New("ALAC attendu en stéréo 16 bits 44100 Hz")
		}
		p.spf, _ = strconv.Atoi(f[1])
		if p.spf < 1 || p.spf > 4096 {
			return p, errors.New("invalid frame size")
		}
	}
	return p, nil
}

func apAudioParams(spf, rate, codec, format int, key []byte) (audioParams, error) {
	if rate != 44100 || codec != 2 || format != 0x40000 || spf < 1 || spf > 4096 {
		return audioParams{}, errors.New("format AirPlay 2 attendu : ALAC 44100 Hz stéréo")
	}
	a, err := chacha20poly1305.New(key)
	return audioParams{alac: true, rate: rate, spf: spf, payload: 96, aead: a}, err
}

// A live Matroska track keeps ALAC frames intact, including compressed frames.
// The ALAC cookie describes 16-bit stereo with the negotiated frame size.
func ebml(id string, body []byte) []byte {
	n := len(body)
	b := append([]byte(id), byte(0x20|n>>16), byte(n>>8), byte(n))
	return append(b, body...)
}
func (p audioParams) header() []byte {
	h := []byte{0x1a, 0x45, 0xdf, 0xa3, 0x9b, 0x42, 0x86, 0x81, 1, 0x42, 0xf7, 0x81, 1, 0x42, 0xf2, 0x81, 4, 0x42, 0xf3, 0x81, 8, 0x42, 0x82, 0x88, 'm', 'a', 't', 'r', 'o', 's', 'k', 'a', 0x18, 0x53, 0x80, 0x67, 0x01, 255, 255, 255, 255, 255, 255, 255}
	info := []byte{0x2a, 0xd7, 0xb1, 0x83, 0x0f, 0x42, 0x40}
	info = append(info, ebml("\x4d\x80", []byte("Gnomecast"))...)
	info = append(info, ebml("\x57\x41", []byte("Gnomecast"))...)
	h = append(h, ebml("\x15\x49\xa9\x66", info)...)
	track := []byte{0xd7, 0x81, 1, 0x73, 0xc5, 0x81, 1, 0x83, 0x81, 2, 0x9c, 0x81, 0}
	if p.alac {
		track = append(track, ebml("\x86", []byte("A_ALAC"))...)
		cookie := make([]byte, 24)
		binary.BigEndian.PutUint32(cookie, uint32(p.spf))
		copy(cookie[5:], []byte{16, 40, 10, 14, 2, 0, 255})
		binary.BigEndian.PutUint32(cookie[20:], uint32(p.rate))
		track = append(track, ebml("\x63\xa2", cookie)...)
	} else {
		track = append(track, ebml("\x86", []byte("A_PCM/INT/BIG"))...)
	}
	audio := binary.BigEndian.AppendUint64([]byte{0xb5, 0x88}, math.Float64bits(float64(p.rate)))
	audio = append(audio, 0x9f, 0x81, 2, 0x62, 0x64, 0x81, 16)
	track = append(track, ebml("\xe1", audio)...)
	return append(h, ebml("\x16\x54\xae\x6b", ebml("\xae", track))...)
}
func audioCluster(ms uint64, payload []byte) []byte {
	data := binary.BigEndian.AppendUint64([]byte{0xe7, 0x88}, ms)
	data = append(data, ebml("\xa3", append([]byte{0x81, 0, 0, 0x80}, payload...))...)
	return ebml("\x1f\x43\xb6\x75", data)
}

type audioFrame struct {
	seq     uint16
	ts, id  uint32
	counter uint64
	payload []byte
}
type raopStream struct {
	pending               map[uint16]audioFrame
	expiry                *time.Timer
	feedback              int
	params                audioParams
	data, control, timing *net.UDPConn
	peer                  net.IP
	hub                   *liveBroadcaster
	mu                    sync.Mutex
	running, seen         bool
	last                  uint16
	timestamp             uint32
	elapsed               uint64
	ssrc                  uint32
	nonce                 uint64
	authenticated         bool
}

func (a *raopStream) resetQueue() {
	if a.expiry != nil {
		a.expiry.Stop()
		a.expiry = nil
	}
	clear(a.pending)
}
func (a *raopStream) close() {
	a.mu.Lock()
	a.running = false
	a.resetQueue()
	a.mu.Unlock()
	for _, c := range []*net.UDPConn{a.data, a.control, a.timing} {
		if c != nil {
			c.Close()
		}
	}
	if a.hub != nil {
		a.hub.Close()
	}
}
func (a *raopStream) packet(b []byte) bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	if !a.running || len(b) <= 12 || b[0] != 0x80 || b[1]&127 != a.params.payload {
		return false
	}
	seq := binary.BigEndian.Uint16(b[2:])
	ts := binary.BigEndian.Uint32(b[4:])
	id := binary.BigEndian.Uint32(b[8:])
	if a.seen && (int16(seq-a.last) <= 0 || id != a.ssrc) {
		return false
	}
	if _, exists := a.pending[seq]; exists {
		return false
	}
	var counter uint64
	payload := b[12:]
	if key := a.params.aead; key != nil {
		if len(payload) <= key.Overhead()+8 {
			return false
		}
		var nonce [12]byte
		copy(nonce[4:], payload[len(payload)-8:])
		counter = binary.LittleEndian.Uint64(nonce[4:])
		if a.authenticated && counter <= a.nonce {
			return false
		}
		plain, err := key.Open(nil, nonce[:], payload[:len(payload)-8], b[4:12])
		if err != nil {
			return false
		}
		payload = plain
	}
	if !a.params.alac && len(payload)%4 != 0 {
		return false
	}
	f := audioFrame{seq, ts, id, counter, payload}
	if a.seen && seq != a.last+1 {
		gap := seq - a.last - 1
		if gap <= 16 {
			if a.pending == nil {
				a.pending = make(map[uint16]audioFrame)
			}
			f.payload = bytes.Clone(payload)
			a.pending[seq] = f
			if a.expiry == nil {
				if a.feedback > 0 && a.feedback <= 65535 && a.control != nil {
					req := binary.BigEndian.AppendUint16([]byte{128, 0xd5, 0, 1}, a.last+1)
					req = binary.BigEndian.AppendUint16(req, gap)
					a.control.WriteToUDP(req, &net.UDPAddr{IP: a.peer, Port: a.feedback})
				}
				var timer *time.Timer
				timer = time.AfterFunc(60*time.Millisecond, func() {
					a.mu.Lock()
					defer a.mu.Unlock()
					if a.expiry != timer {
						return
					}
					a.expiry = nil
					// Drop a missing frame after the bounded retransmission window.
					base := a.last
					for i := uint16(1); i <= 17; i++ {
						if next, ok := a.pending[base+i]; ok {
							delete(a.pending, base+i)
							a.deliver(next)
						}
					}
				})
				a.expiry = timer
			}
			return true
		}
		a.resetQueue()
	}
	if !a.deliver(f) {
		return false
	}
	for {
		next, ok := a.pending[a.last+1]
		if !ok {
			break
		}
		delete(a.pending, next.seq)
		if !a.deliver(next) {
			break
		}
	}
	if len(a.pending) == 0 {
		a.resetQueue()
	}
	return true
}
func (a *raopStream) deliver(f audioFrame) bool {
	if a.authenticated && f.counter <= a.nonce {
		return false
	}
	if a.seen {
		delta := f.ts - a.timestamp
		if int32(delta) < 0 {
			return false
		}
		// Resume after a sender stall without scheduling minutes of silence.
		if delta > uint32(a.params.rate*2) {
			delta = uint32(max(a.params.spf, 1))
		}
		a.elapsed += uint64(delta)
	}
	if a.params.aead != nil {
		a.nonce = f.counter
		a.authenticated = true
	}
	a.seen = true
	a.last = f.seq
	a.timestamp = f.ts
	a.ssrc = f.id
	_, err := a.hub.Write(audioCluster(a.elapsed*1000/uint64(a.params.rate), f.payload))
	return err == nil
}
func (a *raopStream) read(c *net.UDPConn, control bool) {
	buf := make([]byte, 32768)
	for {
		n, from, err := c.ReadFromUDP(buf)
		if err != nil {
			return
		}
		if !from.IP.Equal(a.peer) {
			continue
		}
		b := buf[:n]
		if control {
			if n < 16 || b[1]&127 != 0x56 {
				continue
			}
			b = b[4:]
		}
		a.packet(b)
	}
}
func (s *airControlSession) startAudio(p audioParams, timing, feedback int, active bool) (*raopStream, error) {
	if s.local.To4() == nil || s.peer.To4() == nil || s.mediaID != "" {
		return nil, errors.New("session audio indisponible")
	}
	a := &raopStream{peer: s.peer, params: p, feedback: feedback, hub: newLiveBroadcaster(), running: active}
	a.hub.header = p.header()
	for _, dst := range []**net.UDPConn{&a.data, &a.control, &a.timing} {
		c, err := net.ListenUDP("udp4", &net.UDPAddr{IP: s.local})
		if err != nil {
			a.close()
			return nil, err
		}
		*dst = c
	}
	if timing > 0 && timing <= 65535 {
		go probeTime(a.timing, s.peer, timing)
	}
	s.audio = a
	s.mediaID = randomStreamID()
	s.owner.parent.setIncomingStream(&incomingStream{ID: s.mediaID, Sender: s.peer.String(), Protocol: "airplay", Title: "AirPlay Audio", Kind: "live", Live: true, ContentType: "audio/x-matroska", CreatedAt: time.Now(), liveHub: a.hub, cleanup: a.close})
	s.owner.parent.emitLog("airplay", fmt.Sprintf("RAOP %d Hz • UDP audio %d, contrôle %d", p.rate, udpPort(a.data), udpPort(a.control)))
	go a.read(a.data, false)
	go a.read(a.control, true)
	return a, nil
}
func probeTime(c *net.UDPConn, peer net.IP, port int) {
	dest := &net.UDPAddr{IP: peer, Port: port}
	var buf [32]byte
	for attempt := 0; attempt < 5; attempt++ {
		now := time.Now()
		b := []byte{0x80, 0xd2, 0, 7}
		b = append(b, make([]byte, 20)...)
		b = binary.BigEndian.AppendUint32(b, uint32(now.Unix()+2208988800))
		b = binary.BigEndian.AppendUint32(b, uint32(uint64(now.Nanosecond())<<32/1000000000))
		if _, err := c.WriteToUDP(b, dest); err != nil {
			return
		}
		c.SetReadDeadline(now.Add(3 * time.Second))
		n, addr, err := c.ReadFromUDP(buf[:])
		if err != nil && !errors.Is(err, net.ErrClosed) {
			continue
		}
		if err != nil {
			return
		}
		if n == 32 && addr.IP.Equal(peer) && addr.Port == port && buf[1] == 0xd3 && bytes.Equal(buf[8:16], b[24:]) {
			return
		}
	}
}
func udpPort(c *net.UDPConn) int { return c.LocalAddr().(*net.UDPAddr).Port }
func (a *raopStream) transport() string {
	return fmt.Sprintf("RTP/AVP/UDP;unicast;mode=record;server_port=%d;control_port=%d;timing_port=%d", udpPort(a.data), udpPort(a.control), udpPort(a.timing))
}
