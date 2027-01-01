// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"context"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"strings"
	"sync"
	"sync/atomic"
	"time"
	"unicode/utf8"

	"github.com/google/uuid"
	hmdns "github.com/hashicorp/mdns"
)

type receiverRequest struct {
	V              int    `json:"v"`
	ID             string `json:"id"`
	Op             string `json:"op"`
	Interface      string `json:"interface,omitempty"`
	Name           string `json:"name,omitempty"`
	Port           int    `json:"port,omitempty"`
	CastPort       int    `json:"cast_port,omitempty"`
	MiracastPort   int    `json:"miracast_port,omitempty"`
	MICEPort       int    `json:"mice_port,omitempty"`
	EnableAirPlay  *bool  `json:"airplay,omitempty"`
	EnableCast     *bool  `json:"cast,omitempty"`
	EnableDLNA     *bool  `json:"dlna,omitempty"`
	EnableMiracast *bool  `json:"miracast,omitempty"`
	DisableMDNS    bool   `json:"disable_mdns,omitempty"`
	StreamID       string `json:"stream_id,omitempty"`
	RelayID        string `json:"relay_id,omitempty"`
	AVMode         string `json:"av_mode,omitempty"` // "", "av", "video", "audio"
	Route          route  `json:"route,omitempty"`
	Economy        bool   `json:"economy,omitempty"`
	Software       bool   `json:"software,omitempty"`
	PIN            string `json:"pin,omitempty"`
}

type receiverConfig struct {
	Name           string
	Interface      string
	Port           int
	CastPort       int
	MiracastPort   int
	MICEPort       int
	EnableAirPlay  bool
	EnableCast     bool
	EnableDLNA     bool
	EnableMiracast bool
	DisableMDNS    bool
}

// incomingStream represents a normalized media stream received from any cast
// technology (AirPlay, DLNA, Google Cast, Miracast, or Web Companion).
type incomingStream struct {
	ID                       string
	Protocol                 string // "airplay", "dlna", "cast", "miracast", "web"
	Kind                     string // "url", "file", "photo", "live"
	Title                    string
	Sender                   string
	SourceURL                string // Remote URL if Kind == "url"
	FilePath                 string // Local temp file if Kind == "file" or "photo"
	ContentType              string
	Live                     bool
	CreatedAt                time.Time
	playbackState            string
	positionSec, durationSec float64

	vlc                       *vlcSource
	resolveMu                 sync.Mutex
	resolvedURL, resolvedType string
	liveHub                   *liveBroadcaster // Non-nil for live streams (AirPlay mirroring, Miracast RTP/TS, Web live)
	cleanup                   func()
}

// liveBroadcaster fans out a live byte stream (MPEG-TS, H.264, WebM) to one or
// more concurrent HTTP / relay readers without blocking slow consumers.
type liveBroadcaster struct {
	mu      sync.Mutex
	clients map[chan []byte]struct{}
	closed  bool
	mkv     *matroskaReplay
	header  []byte // Optional initial codec/container header
}

func newLiveBroadcaster() *liveBroadcaster {
	return &liveBroadcaster{clients: make(map[chan []byte]struct{})}
}

func (b *liveBroadcaster) Write(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	chunk := make([]byte, len(p))
	copy(chunk, p)
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.closed {
		return 0, io.ErrClosedPipe
	}
	if b.mkv != nil {
		b.mkv.add(chunk)
	}
	for ch := range b.clients {
		select {
		case ch <- chunk:
		default:
			if b.mkv != nil {
				delete(b.clients, ch)
				close(ch)
				continue
			}
			// Drop oldest packet for a slow consumer to stay real-time.
			select {
			case <-ch:
			default:
			}
			select {
			case ch <- chunk:
			default:
			}
		}
	}
	return len(p), nil
}

func (b *liveBroadcaster) Subscribe() (<-chan []byte, func()) {
	ch := make(chan []byte, 64)
	b.mu.Lock()
	if b.closed {
		close(ch)
		b.mu.Unlock()
		return ch, func() {}
	}
	if m := b.mkv; m != nil {
		if m.overflow {
			close(ch)
			b.mu.Unlock()
			return ch, func() {}
		}
		if len(m.init)+len(m.tail) > 0 {
			ch <- append(append(make([]byte, 0, len(m.init)+len(m.tail)), m.init...), m.tail...)
		}
	}
	if len(b.header) > 0 {
		hdr := make([]byte, len(b.header))
		copy(hdr, b.header)
		ch <- hdr
	}
	b.clients[ch] = struct{}{}
	b.mu.Unlock()
	unsub := sync.OnceFunc(func() {
		b.mu.Lock()
		if _, ok := b.clients[ch]; ok {
			delete(b.clients, ch)
			close(ch)
		}
		b.mu.Unlock()
	})
	return ch, unsub
}

func (b *liveBroadcaster) Close() {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.closed {
		return
	}
	b.closed = true
	for ch := range b.clients {
		close(ch)
		delete(b.clients, ch)
	}
}

type activeRelay struct {
	id         string
	streamID   string
	targetName string
	protocol   string
	state      string
	detail     string
	cancel     context.CancelFunc
}

type castReceiver struct {
	cfg      receiverConfig
	uuid     string
	deviceID string // MAC-like hex string for AirPlay/Cast
	iface    *net.Interface
	ip       string
	httpPort int
	castPort int
	wfdPort  int
	micePort int
	webURL   string

	emit func(message)

	ctx    context.Context
	cancel context.CancelFunc
	wg     sync.WaitGroup

	httpListener net.Listener
	httpServer   *http.Server
	mdnsServers  []*hmdns.Server
	castSrv      *castV2Receiver
	wfdSrv       *miracastReceiver
	dlnaSrv      *dlnaReceiver
	airplaySrv   *airplayReceiver

	mu           sync.Mutex
	streams      map[string]*incomingStream
	latestStream string
	relays       map[string]*activeRelay
	relayHLSDirs map[string]string
	relayTSHubs  map[string]*liveBroadcaster
	relaySeq     atomic.Uint64
	pairKeys     *pairCache
	pendingPIN   chan string
	volume       int
	muted        bool
}

func resolveReceiverInterface(name string) (*net.Interface, net.IP, error) {
	ifaces, err := net.Interfaces()
	if err != nil {
		return nil, nil, err
	}
	pickIPv4 := func(ifi net.Interface, allowLoopback bool) net.IP {
		if ifi.Flags&net.FlagUp == 0 {
			return nil
		}
		if !allowLoopback && ifi.Flags&net.FlagLoopback != 0 {
			return nil
		}
		addrs, err := ifi.Addrs()
		if err != nil {
			return nil
		}
		for _, a := range addrs {
			ipNet, ok := a.(*net.IPNet)
			if !ok {
				continue
			}
			v4 := ipNet.IP.To4()
			if v4 == nil {
				continue
			}
			if !allowLoopback && v4.IsLoopback() {
				continue
			}
			return v4
		}
		return nil
	}
	if name != "" {
		for i := range ifaces {
			if ifaces[i].Name == name {
				ip := pickIPv4(ifaces[i], name == "lo")
				if ip == nil {
					return nil, nil, errors.New("interface has no IPv4 address")
				}
				return &ifaces[i], ip, nil
			}
		}
		return nil, nil, errors.New("interface not found")
	}
	// Auto-select: prefer non-loopback private LAN IPv4 (Wi-Fi / Ethernet).
	var fallbackIfi *net.Interface
	var fallbackIP net.IP
	for i := range ifaces {
		if strings.HasPrefix(ifaces[i].Name, "docker") || strings.HasPrefix(ifaces[i].Name, "podman") ||
			strings.HasPrefix(ifaces[i].Name, "virbr") || strings.HasPrefix(ifaces[i].Name, "veth") ||
			strings.HasPrefix(ifaces[i].Name, "br-") {
			continue
		}
		ip := pickIPv4(ifaces[i], false)
		if ip != nil {
			ifi := ifaces[i]
			if ip.IsPrivate() {
				return &ifi, ip, nil
			}
			if fallbackIP == nil {
				fallbackIfi = &ifi
				fallbackIP = ip
			}
		}
	}
	if fallbackIP != nil {
		return fallbackIfi, fallbackIP, nil
	}
	// Fallback to loopback if no LAN interface is up (e.g., offline test environment).
	for i := range ifaces {
		ip := pickIPv4(ifaces[i], true)
		if ip != nil {
			ifi := ifaces[i]
			return &ifi, ip, nil
		}
	}
	return nil, nil, errors.New("no IPv4 interface available")
}

func randomMACString() string {
	var b [6]byte
	_, _ = rand.Read(b[:])
	b[0] = (b[0] | 0x02) & 0xfe // locally administered unicast
	return fmt.Sprintf("%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5])
}

func randomStreamID() string {
	var b [8]byte
	_, _ = rand.Read(b[:])
	return hex.EncodeToString(b[:])
}

func newCastReceiver(parent context.Context, cfg receiverConfig, emit func(message)) (*castReceiver, error) {
	if cfg.Name == "" {
		host, _ := os.Hostname()
		if host != "" && safeText(host) {
			cfg.Name = "Gnomecast (" + host + ")"
		} else {
			cfg.Name = "Gnomecast"
		}
	}
	ifi, ip, err := resolveReceiverInterface(cfg.Interface)
	if err != nil {
		return nil, err
	}
	ctx, cancel := context.WithCancel(parent)
	r := &castReceiver{
		cfg:          cfg,
		uuid:         uuid.NewString(),
		deviceID:     randomMACString(),
		iface:        ifi,
		ip:           ip.String(),
		emit:         emit,
		ctx:          ctx,
		cancel:       cancel,
		streams:      make(map[string]*incomingStream),
		relays:       make(map[string]*activeRelay),
		relayHLSDirs: make(map[string]string),
		relayTSHubs:  make(map[string]*liveBroadcaster),
		pairKeys:     &pairCache{},
		volume:       100,
	}

	// Bind unified HTTP listener on 0.0.0.0 (or loopback in loopback tests) so
	// outbound targets on any local interface (Wi-Fi, Ethernet, Miracast P2P)
	// can always fetch /relay/stream/<id>.<ext>.
	bindIP := "0.0.0.0"
	if ip.IsLoopback() {
		bindIP = r.ip
	}
	listenAddr := net.JoinHostPort(bindIP, fmt.Sprintf("%d", cfg.Port))
	ln, err := net.Listen("tcp4", listenAddr)
	if err != nil && cfg.Port != 0 {
		// If requested port is busy, fall back to an ephemeral port automatically.
		ln, err = net.Listen("tcp4", net.JoinHostPort(bindIP, "0"))
	}
	if err != nil {
		cancel()
		return nil, fmt.Errorf("bind receiver HTTP: %w", err)
	}
	r.httpListener = ln
	r.httpPort = ln.Addr().(*net.TCPAddr).Port
	r.webURL = fmt.Sprintf("http://%s:%d/", r.ip, r.httpPort)

	mux := http.NewServeMux()
	r.registerWebRoutes(mux)
	r.registerRelayRoutes(mux)

	if cfg.EnableAirPlay {
		r.airplaySrv = newAirPlayReceiver(r)
		r.airplaySrv.registerRoutes(mux)
	}
	if cfg.EnableDLNA {
		r.dlnaSrv = newDLNAReceiver(r)
		r.dlnaSrv.registerRoutes(mux)
	}

	r.httpServer = &http.Server{
		Handler:           mux,
		ReadHeaderTimeout: 10 * time.Second,
		IdleTimeout:       60 * time.Second,
	}
	if a := r.airplaySrv; a != nil {
		r.httpServer.ConnContext = a.bind
		r.httpServer.Handler = a.serve(mux)
		r.httpServer.ConnState = func(conn net.Conn, state http.ConnState) {
			if c, ok := conn.(*rtspHTTPConn); ok && state == http.StateClosed && c.session != nil {
				c.session.close()
			}
		}
	}
	r.wg.Add(1)
	go func() {
		defer r.wg.Done()
		_ = r.httpServer.Serve(newRTSPHTTPListener(ln))
	}()

	// Start Google Cast V2 TLS receiver if enabled.
	if cfg.EnableCast {
		castSrv, err := startCastV2Receiver(r, cfg.CastPort)
		if err == nil {
			r.castSrv = castSrv
			r.castPort = castSrv.port
		}
	}

	// Start Miracast / WFD RTSP + MS-MICE receiver if enabled.
	if cfg.EnableMiracast {
		wfdSrv, err := startMiracastReceiver(r, cfg.MiracastPort, cfg.MICEPort)
		if err == nil {
			r.wfdSrv = wfdSrv
			r.wfdPort = wfdSrv.port
			r.micePort = wfdSrv.micePort
		}
	}

	// Start SSDP responder for DLNA (best-effort; loopback or restricted networks may disallow multicast).
	if r.dlnaSrv != nil && !ip.IsLoopback() {
		r.dlnaSrv.startSSDP()
	}

	// Publish mDNS advertisements only when Avahi is not handling mDNS natively.
	if !ip.IsLoopback() && !cfg.DisableMDNS {
		r.startMDNS(ip)
	}

	return r, nil
}

func (r *castReceiver) startMDNS(ip net.IP) {
	hostName := "gnomecast.local."
	if h, err := os.Hostname(); err == nil && h != "" {
		clean := strings.TrimSuffix(h, ".local")
		clean = strings.Map(func(c rune) rune {
			if (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' {
				return c
			}
			return '-'
		}, clean)
		if clean != "" {
			hostName = clean + ".local."
		}
	}
	ips := []net.IP{ip}
	publish := func(instance, service string, port int, txt []string) {
		if port <= 0 {
			return
		}
		svc, err := hmdns.NewMDNSService(instance, service, "local.", hostName, port, ips, txt)
		if err != nil {
			return
		}
		srv, err := hmdns.NewServer(&hmdns.Config{Zone: svc, Iface: r.iface})
		if err != nil {
			return
		}
		r.mdnsServers = append(r.mdnsServers, srv)
	}

	if r.cfg.EnableAirPlay {
		publish(r.cfg.Name, "_airplay._tcp", r.httpPort, []string{
			"deviceid=" + r.deviceID,
			"features=" + airplayOpenFeaturesHex,
			"pk=" + r.airKey(),
			"flags=0x4",
			"gnomecast=1",
			"model=AppleTV2,1",
			"pi=" + r.uuid,
			"srcvers=220.68",
			"vv=2",
		})
		macHex := strings.ReplaceAll(r.deviceID, ":", "")
		publish(macHex+"@"+r.cfg.Name, "_raop._tcp", r.httpPort, []string{
			"am=AppleTV2,1",
			"ch=2",
			"cn=0,1",
			"pk=" + r.airKey(),
			"ft=" + airplayOpenFeaturesHex,
			"da=true",
			"et=0,5",
			"gnomecast=1",
			"md=0,1,2",
			"sr=44100",
			"ss=16",
			"tp=UDP",
			"vn=65537",
			"vs=220.68",
		})
	}
	if r.castSrv != nil && r.castPort > 0 {
		idHex := strings.ReplaceAll(r.uuid, "-", "")
		publish(r.cfg.Name, "_googlecast._tcp", r.castPort, []string{
			"id=" + idHex,
			"cd=" + idHex[:16],
			"ve=05",
			"md=Gnomecast",
			"gnomecast=1",
			"ic=/setup/icon.png",
			"fn=" + r.cfg.Name,
			"ca=4101",
			"st=0",
			"nf=1",
			"rs=",
		})
	}
	if r.wfdSrv != nil {
		dispPort := r.micePort
		if dispPort <= 0 {
			dispPort = r.wfdPort
		}
		if dispPort > 0 {
			publish(r.cfg.Name, "_display._tcp", dispPort, []string{
				"auth=0",
				"gnomecast=1",
				"name=" + r.cfg.Name,
				fmt.Sprintf("port=%d", dispPort),
			})
		}
	}
}

func (r *castReceiver) protocolsList() []string {
	var list []string
	if r.cfg.EnableAirPlay {
		list = append(list, "airplay")
	}
	if r.cfg.EnableDLNA {
		list = append(list, "dlna")
	}
	if r.castSrv != nil {
		list = append(list, "cast")
	}
	if r.wfdSrv != nil {
		list = append(list, "miracast")
	}
	list = append(list, "web")
	return list
}

func streamExtension(stream *incomingStream) string {
	if stream == nil {
		return ".mp4"
	}
	ct := strings.ToLower(stream.ContentType)
	switch {
	case strings.Contains(ct, "mpegurl"):
		return ".m3u8"
	case strings.Contains(ct, "mp2t"):
		return ".ts"
	case strings.Contains(ct, "webm"):
		return ".webm"
	case strings.Contains(ct, "matroska"):
		return ".mkv"
	case strings.Contains(ct, "audio/mpeg"):
		return ".mp3"
	case strings.Contains(ct, "audio/flac"):
		return ".flac"
	case strings.Contains(ct, "audio/mp4"):
		return ".m4a"
	case strings.Contains(ct, "image/jpeg"):
		return ".jpg"
	case strings.Contains(ct, "image/png"):
		return ".png"
	case strings.Contains(ct, "h264"):
		return ".h264"
	default:
		return ".mp4"
	}
}

func (r *castReceiver) emitLog(proto, text string) {
	if r == nil || r.emit == nil || text == "" {
		return
	}
	r.emit(message{
		"v":        1,
		"event":    "receiver_log",
		"protocol": proto,
		"message":  text,
	})
}

func (r *castReceiver) localRelayURL(stream *incomingStream) string {
	if stream == nil {
		return ""
	}
	return fmt.Sprintf("http://127.0.0.1:%d/relay/stream/%s%s", r.httpPort, stream.ID, streamExtension(stream))
}

func (r *castReceiver) setIncomingStream(stream *incomingStream) {
	r.prepareVLC(stream)
	r.mu.Lock()
	r.streams[stream.ID] = stream
	r.latestStream = stream.ID
	stream.playbackState = "PLAYING"
	r.mu.Unlock()

	r.emit(message{
		"v":            1,
		"event":        "incoming_stream",
		"stream_id":    stream.ID,
		"protocol":     stream.Protocol,
		"kind":         stream.Kind,
		"title":        stream.Title,
		"sender":       stream.Sender,
		"media_url":    r.localRelayURL(stream),
		"source_url":   stream.SourceURL,
		"content_type": stream.ContentType,
		"live":         stream.Live,
	})
}

func (r *castReceiver) clearIncomingStream(streamID, reason string) {
	r.mu.Lock()
	if streamID == "" {
		r.mu.Unlock()
		return
	}
	prev, ok := r.streams[streamID]
	if !ok {
		r.mu.Unlock()
		return
	}
	delete(r.streams, streamID)
	if r.latestStream == streamID {
		r.latestStream = ""
		for id := range r.streams {
			r.latestStream = id
			break
		}
	}

	r.mu.Unlock()

	if prev.liveHub != nil {
		prev.liveHub.Close()
	}
	if prev.cleanup != nil {
		prev.cleanup()
	}
	r.stopRelaysForStream(prev.ID)

	r.emit(message{
		"v":         1,
		"event":     "incoming_stopped",
		"stream_id": prev.ID,
		"reason":    reason,
	})
}

func (r *castReceiver) streamState(id string) (string, float64, float64) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if s := r.streams[id]; s != nil {
		return s.playbackState, s.positionSec, s.durationSec
	}
	return "STOPPED", 0, 0
}

func (r *castReceiver) controlStream(sid, action string, value any) {
	r.mu.Lock()
	stream := r.streams[sid]
	if stream == nil && action != "volume" && action != "mute" {
		r.mu.Unlock()
		return
	}
	switch action {
	case "pause":
		stream.playbackState = "PAUSED_PLAYBACK"
	case "play":
		stream.playbackState = "PLAYING"
	case "seek":
		if pos, ok := value.(float64); ok {
			stream.positionSec = pos
		}
	case "volume":
		if vol, ok := value.(int); ok {
			r.volume = vol
		}
	case "mute":
		if m, ok := value.(bool); ok {
			r.muted = m
		}
	}
	r.mu.Unlock()

	msg := message{
		"v":         1,
		"event":     "incoming_control",
		"stream_id": sid,
		"action":    action,
	}
	if value != nil {
		msg["value"] = value
	}
	r.emit(msg)
}

func (r *castReceiver) getStreamByID(id string) *incomingStream {
	r.mu.Lock()
	defer r.mu.Unlock()
	if id == "" {
		id = r.latestStream
	}
	return r.streams[id]
}

func (r *castReceiver) getActiveStream() *incomingStream {
	return r.getStreamByID("")
}

func (r *castReceiver) listStreams() []*incomingStream {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]*incomingStream, 0, len(r.streams))
	for _, s := range r.streams {
		out = append(out, s)
	}
	return out
}

func (r *castReceiver) Close() {
	r.stopRelay("")
	r.cancel()

	for _, srv := range r.mdnsServers {
		_ = srv.Shutdown()
	}
	r.mdnsServers = nil

	if r.dlnaSrv != nil {
		r.dlnaSrv.Close()
	}
	if r.castSrv != nil {
		r.castSrv.Close()
	}
	if r.wfdSrv != nil {
		r.wfdSrv.Close()
	}
	if r.httpServer != nil {
		shutCtx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		_ = r.httpServer.Shutdown(shutCtx)
		cancel()
	}

	r.mu.Lock()
	all := make([]*incomingStream, 0, len(r.streams))
	for _, s := range r.streams {
		all = append(all, s)
	}
	clear(r.streams)
	r.latestStream = ""
	r.mu.Unlock()
	for _, prev := range all {
		if prev.liveHub != nil {
			prev.liveHub.Close()
		}
		if prev.cleanup != nil {
			prev.cleanup()
		}
	}
	r.wg.Wait()
}

func serveReceiverIPC(parent context.Context, in io.Reader, out io.Writer) error {
	ctx, cancel := context.WithCancel(parent)
	defer cancel()

	var writeMu sync.Mutex
	var writeErr error
	send := func(m message) {
		writeMu.Lock()
		defer writeMu.Unlock()
		if writeErr != nil {
			return
		}
		data, err := json.Marshal(m)
		if err != nil {
			return
		}
		if _, err := out.Write(append(data, '\n')); err != nil {
			writeErr = err
			cancel()
		}
	}

	cmds := make(chan receiverRequest, 8)
	go func() {
		defer close(cmds)
		scanner := bufio.NewScanner(in)
		scanner.Buffer(nil, maxLine+2)
		for scanner.Scan() {
			line := scanner.Bytes()
			var req receiverRequest
			if len(line) > maxLine || !utf8.Valid(line) || json.Unmarshal(line, &req) != nil || len(req.ID) > 128 {
				req = receiverRequest{}
			}
			select {
			case cmds <- req:
			case <-ctx.Done():
				return
			}
		}
	}()

	var active *castReceiver
	defer func() {
		if active != nil {
			active.Close()
		}
	}()

	hello := false
	boolDefault := func(p *bool, def bool) bool {
		if p == nil {
			return def
		}
		return *p
	}

	for {
		select {
		case <-ctx.Done():
			return nil
		case req, open := <-cmds:
			if !open {
				return nil
			}
			if req.V != 1 || req.ID == "" || req.Op == "" {
				send(message{"v": 1, "reply": req.ID, "ok": false, "error": "INVALID_REQUEST"})
				continue
			}
			if req.Op == "hello" {
				hello = true
				send(message{"v": 1, "reply": req.ID, "ok": true, "features": []string{"receiver", "relay"}})
				continue
			}
			if !hello {
				send(message{"v": 1, "reply": req.ID, "ok": false, "error": "HELLO_REQUIRED"})
				continue
			}

			switch req.Op {
			case "start_receiver":
				if active != nil {
					active.Close()
					active = nil
				}
				port := req.Port
				if port < 0 || port > 65535 {
					send(message{"v": 1, "reply": req.ID, "ok": false, "error": "INVALID_PORT"})
					continue
				}
				cfg := receiverConfig{
					Name:           req.Name,
					Interface:      req.Interface,
					Port:           port,
					CastPort:       req.CastPort,
					MiracastPort:   req.MiracastPort,
					MICEPort:       req.MICEPort,
					EnableAirPlay:  boolDefault(req.EnableAirPlay, true),
					EnableCast:     boolDefault(req.EnableCast, true),
					EnableDLNA:     boolDefault(req.EnableDLNA, true),
					EnableMiracast: boolDefault(req.EnableMiracast, true),
					DisableMDNS:    req.DisableMDNS,
				}
				srv, err := newCastReceiver(ctx, cfg, send)
				if err != nil {
					send(message{"v": 1, "reply": req.ID, "ok": false, "error": "RECEIVER_START_FAILED", "detail": err.Error()})
					continue
				}
				active = srv
				ifaceName := ""
				if srv.iface != nil {
					ifaceName = srv.iface.Name
				}
				send(message{
					"v":             1,
					"reply":         req.ID,
					"ok":            true,
					"name":          srv.cfg.Name,
					"interface":     ifaceName,
					"ip":            srv.ip,
					"port":          srv.httpPort,
					"cast_port":     srv.castPort,
					"miracast_port": srv.wfdPort,
					"mice_port":     srv.micePort,
					"web_url":       srv.webURL,
					"protocols":     srv.protocolsList(),
				})
				send(message{
					"v":       1,
					"event":   "receiver_ready",
					"air_key": srv.airKey(), "air_device": srv.deviceID, "air_pi": srv.uuid,
					"name":          srv.cfg.Name,
					"interface":     ifaceName,
					"ip":            srv.ip,
					"port":          srv.httpPort,
					"cast_port":     srv.castPort,
					"miracast_port": srv.wfdPort,
					"mice_port":     srv.micePort,
					"web_url":       srv.webURL,
					"protocols":     srv.protocolsList(),
				})

			case "stop_receiver":
				if active != nil {
					active.Close()
					active = nil
				}
				send(message{"v": 1, "reply": req.ID, "ok": true})

			case "receiver_status":
				if active == nil {
					send(message{"v": 1, "reply": req.ID, "ok": true, "running": false})
					continue
				}
				stream := active.getActiveStream()
				ifaceName := ""
				if active.iface != nil {
					ifaceName = active.iface.Name
				}
				resp := message{
					"v":             1,
					"reply":         req.ID,
					"ok":            true,
					"running":       true,
					"name":          active.cfg.Name,
					"interface":     ifaceName,
					"ip":            active.ip,
					"port":          active.httpPort,
					"cast_port":     active.castPort,
					"miracast_port": active.wfdPort,
					"mice_port":     active.micePort,
					"web_url":       active.webURL,
					"protocols":     active.protocolsList(),
				}
				if stream != nil {
					resp["stream_id"] = stream.ID
					resp["stream_protocol"] = stream.Protocol
					resp["stream_title"] = stream.Title
				}
				send(resp)

			case "relay_start":
				if active == nil {
					send(message{"v": 1, "reply": req.ID, "ok": false, "error": "NOT_RUNNING"})
					continue
				}
				if _, err := destination(req.Route); err != nil {
					send(message{"v": 1, "reply": req.ID, "ok": false, "error": "UNSUPPORTED_ROUTE"})
					continue
				}
				relayID, err := active.startRelay(req.RelayID, req.Route, req.StreamID, req.AVMode, req.Economy, req.Software)
				if err != nil {
					send(message{"v": 1, "reply": req.ID, "ok": false, "error": "RELAY_FAILED", "detail": err.Error()})
					continue
				}
				send(message{"v": 1, "reply": req.ID, "ok": true, "relay_id": relayID})

			case "relay_stop":
				if active != nil {
					active.stopRelay(req.RelayID)
				}
				send(message{"v": 1, "reply": req.ID, "ok": true})

			case "stream_stop":
				if active != nil {
					if st := active.getStreamByID(req.StreamID); st != nil {
						active.clearIncomingStream(st.ID, "user_stopped")
					}
				}
				send(message{"v": 1, "reply": req.ID, "ok": true})

			case "pair_reply":
				if active != nil && active.deliverPIN(req.PIN) {
					send(message{"v": 1, "reply": req.ID, "ok": true})
				} else {
					send(message{"v": 1, "reply": req.ID, "ok": false, "error": "UNAVAILABLE"})
				}

			default:
				send(message{"v": 1, "reply": req.ID, "ok": false, "error": "UNKNOWN_OP"})
			}
		}
	}
}

func (r *castReceiver) airKey() string {
	if r.airplaySrv == nil {
		return ""
	}
	return hex.EncodeToString(r.airplaySrv.hap.publicKey())
}
