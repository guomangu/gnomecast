// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"

	"howett.net/plist"
)

// Retain legacy URL playback. Add unified control, HAP and video queue.
// Do not advertise FairPlay, PTP, buffered audio or mandatory pairing.
const airplayOpenFeatures uint64 = 0x0003ABBB | 1<<38 | 1<<48 | 1<<49
const airplayOpenFeaturesHex = "0x3ABBB,0x30040"

type airplayReceiver struct {
	parent *castReceiver
	hap    *hapServer

	mu        sync.Mutex
	streamID  string
	startedAt time.Time
	paused    bool
	pausePos  float64
}

func newAirPlayReceiver(parent *castReceiver) *airplayReceiver {
	return &airplayReceiver{parent: parent, hap: newHAPServer(parent)}
}

func (a *airplayReceiver) registerRoutes(mux *http.ServeMux) {
	mux.HandleFunc("/server-info", a.handleServerInfo)
	mux.HandleFunc("/info", a.handleInfo)
	mux.HandleFunc("/play", a.handlePlay)
	mux.HandleFunc("/photo", a.handlePhoto)
	mux.HandleFunc("/scrub", a.handleScrub)
	mux.HandleFunc("/rate", a.handleRate)
	mux.HandleFunc("/stop", a.handleStop)
	mux.HandleFunc("/playback-info", a.handlePlaybackInfo)
	mux.HandleFunc("/reverse", a.handleReverse)
	mux.HandleFunc("/feedback", a.handleNoopOK)
	mux.HandleFunc("/stream.xml", a.handleStreamXML)
	mux.HandleFunc("/stream", a.handleMirrorStream)
	mux.HandleFunc("/fp-setup", a.handleFPSetup)
	mux.HandleFunc("/setProperty", a.handleNoopOK)
	mux.HandleFunc("/getProperty", a.handleNoopOK)
	mux.HandleFunc("/rtsp-options", a.handleRTSPOptions)
	mux.HandleFunc("/rtsp", a.handleRTSPControl)
}

func echoAirPlayHeaders(w http.ResponseWriter, r *http.Request) {
	if sid := r.Header.Get("X-Apple-Session-ID"); sid != "" {
		w.Header().Set("X-Apple-Session-ID", sid)
	}
	w.Header().Set("Server", "AirTunes/220.68")
}

func senderHost(r *http.Request) string {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return r.RemoteAddr
	}
	return host
}

func (a *airplayReceiver) currentPosition() float64 {
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.streamID == "" {
		return 0
	}
	if a.paused {
		return a.pausePos
	}
	if a.startedAt.IsZero() {
		return 0
	}
	return a.pausePos + time.Since(a.startedAt).Seconds()
}

func (a *airplayReceiver) handleRTSPOptions(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	w.Header().Set("Public", "ANNOUNCE, SETUP, RECORD, PAUSE, FLUSH, TEARDOWN, OPTIONS, GET_PARAMETER, SET_PARAMETER, POST, GET")
	w.WriteHeader(http.StatusOK)
}

func (a *airplayReceiver) handleRTSPControl(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	_, _ = io.Copy(io.Discard, io.LimitReader(r.Body, 64*1024))
	switch strings.ToUpper(r.Method) {
	case "TEARDOWN":
		a.mu.Lock()
		sid := a.streamID
		a.streamID = ""
		a.mu.Unlock()
		if sid != "" {
			a.parent.clearIncomingStream(sid, "sender_stopped")
		}
		w.WriteHeader(http.StatusOK)
	case "OPTIONS":
		a.handleRTSPOptions(w, r)
	default:
		w.WriteHeader(http.StatusOK)
	}
}

func (a *airplayReceiver) handleServerInfo(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	body := fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>deviceid</key>
	<string>%s</string>
	<key>features</key>
	<integer>%d</integer>
	<key>model</key>
	<string>AppleTV2,1</string>
	<key>protovers</key>
	<string>1.0</string>
	<key>srcvers</key>
	<string>220.68</string>
</dict>
</plist>
`, a.parent.deviceID, airplayOpenFeatures)
	w.Header().Set("Content-Type", "text/x-apple-plist+xml")
	w.WriteHeader(http.StatusOK)
	_, _ = io.WriteString(w, body)
}

func (a *airplayReceiver) handleInfo(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	info := map[string]any{
		"deviceID":      a.parent.deviceID,
		"pk":            a.hap.publicKey(),
		"macAddress":    a.parent.deviceID,
		"model":         "AppleTV2,1",
		"name":          a.parent.cfg.Name,
		"pi":            a.parent.uuid,
		"sourceVersion": "220.68",
		"features":      airplayOpenFeatures,
		"statusFlags":   uint64(0x4),
		"displays": []map[string]any{
			{
				"width":          1920,
				"height":         1080,
				"widthPhysical":  0,
				"heightPhysical": 0,
				"refreshRate":    60.0,
				"maxFPS":         60,
				"overscanned":    false,
				"features":       14,
				"uuid":           a.parent.uuid,
			},
		},
	}
	data, err := plist.Marshal(info, plist.BinaryFormat)
	if err != nil {
		http.Error(w, "plist error", http.StatusInternalServerError)
		return
	}
	w.Header().Set("Content-Type", "application/x-apple-binary-plist")
	w.WriteHeader(http.StatusOK)
	_, _ = w.Write(data)
}

func (a *airplayReceiver) handlePlay(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	if r.Method != http.MethodPost {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	body, err := io.ReadAll(io.LimitReader(r.Body, 256*1024))
	if err != nil {
		http.Error(w, "read failed", http.StatusBadRequest)
		return
	}
	location, startPos := parseAirPlayPlayBody(body, r.Header.Get("Content-Type"))
	if location == "" {
		http.Error(w, "missing Content-Location", http.StatusBadRequest)
		return
	}

	title := titleFromURL(location, "AirPlay Video")
	ctype := guessMediaContentType(location, "video/mp4")
	live := strings.Contains(strings.ToLower(location), ".m3u8")

	stream := &incomingStream{
		ID:          randomStreamID(),
		Protocol:    "airplay",
		Kind:        "url",
		Title:       title,
		Sender:      senderHost(r),
		SourceURL:   location,
		ContentType: ctype,
		Live:        live,
		CreatedAt:   time.Now(),
	}

	a.mu.Lock()
	prevID := a.streamID
	a.streamID = stream.ID
	a.startedAt = time.Now()
	a.paused = false
	a.pausePos = startPos
	a.mu.Unlock()

	if prevID != "" {
		a.parent.clearIncomingStream(prevID, "replaced")
	}
	a.parent.emitLog("airplay", fmt.Sprintf("Lecture AirPlay depuis %s: %s", senderHost(r), title))
	a.parent.setIncomingStream(stream)
	if startPos > 0 {
		a.parent.controlStream(a.activeID(), "seek", startPos)
	}
	w.WriteHeader(http.StatusOK)
}

func parseAirPlayPlayBody(body []byte, contentType string) (string, float64) {
	// Try binary or XML plist first when Content-Type or magic indicates plist.
	if bytes.HasPrefix(body, []byte("bplist")) || bytes.Contains(body, []byte("<plist")) ||
		strings.Contains(strings.ToLower(contentType), "plist") {
		var payload map[string]any
		if _, err := plist.Unmarshal(body, &payload); err == nil {
			loc := firstNonEmptyString(payload["Content-Location"], payload["url"], payload["URL"])
			if loc == "" {
				if item, ok := payload["item"].(map[string]any); ok {
					loc = firstNonEmptyString(item["Content-Location"], item["url"], item["URL"])
				}
			}
			if loc == "" {
				if items, ok := payload["items"].([]any); ok && len(items) > 0 {
					if first, ok := items[0].(map[string]any); ok {
						loc = firstNonEmptyString(first["Content-Location"], first["url"], first["URL"])
					}
				}
			}
			var pos float64
			switch v := payload["Start-Position"].(type) {
			case float64:
				pos = v
			case float32:
				pos = float64(v)
			case int64:
				pos = float64(v)
			case uint64:
				pos = float64(v)
			}
			if loc != "" {
				return strings.TrimSpace(loc), pos
			}
		}
	}
	// Standard AirPlay 1 text/parameters format: "Content-Location: ...\nStart-Position: 0.0\n"
	var loc string
	var pos float64
	scanner := bufio.NewScanner(bytes.NewReader(body))
	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		k, v, ok := strings.Cut(line, ":")
		if !ok {
			continue
		}
		switch strings.ToLower(strings.TrimSpace(k)) {
		case "content-location":
			loc = strings.TrimSpace(v)
		case "start-position":
			if f, err := strconv.ParseFloat(strings.TrimSpace(v), 64); err == nil {
				pos = f
			}
		}
	}
	return loc, pos
}

func firstNonEmptyString(vals ...any) string {
	for _, v := range vals {
		if s, ok := v.(string); ok && strings.TrimSpace(s) != "" {
			return strings.TrimSpace(s)
		}
	}
	return ""
}

func (a *airplayReceiver) handlePhoto(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	if r.Method != http.MethodPut && r.Method != http.MethodPost {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	const maxPhoto = 32 << 20
	data, err := io.ReadAll(io.LimitReader(r.Body, maxPhoto+1))
	if err != nil || len(data) == 0 || len(data) > maxPhoto {
		http.Error(w, "invalid photo", http.StatusBadRequest)
		return
	}
	ext := ".jpg"
	ctype := http.DetectContentType(data)
	if strings.Contains(ctype, "png") {
		ext = ".png"
	} else if !strings.HasPrefix(ctype, "image/") {
		ctype = "image/jpeg"
	}
	tmp, err := os.CreateTemp("", "gnomecast-airplay-photo-*"+ext)
	if err != nil {
		http.Error(w, "storage error", http.StatusInternalServerError)
		return
	}
	path := tmp.Name()
	_, writeErr := tmp.Write(data)
	closeErr := tmp.Close()
	if writeErr != nil || closeErr != nil {
		_ = os.Remove(path)
		http.Error(w, "write error", http.StatusInternalServerError)
		return
	}
	stream := &incomingStream{
		ID:          randomStreamID(),
		Protocol:    "airplay",
		Kind:        "photo",
		Title:       "AirPlay Photo",
		Sender:      senderHost(r),
		FilePath:    path,
		ContentType: ctype,
		Live:        false,
		CreatedAt:   time.Now(),
		cleanup:     func() { _ = os.Remove(path) },
	}
	a.mu.Lock()
	prevID := a.streamID
	a.streamID = stream.ID
	a.startedAt = time.Now()
	a.paused = false
	a.pausePos = 0
	a.mu.Unlock()
	if prevID != "" {
		a.parent.clearIncomingStream(prevID, "replaced")
	}
	a.parent.emitLog("airplay", fmt.Sprintf("Photo AirPlay reçue depuis %s", senderHost(r)))
	a.parent.setIncomingStream(stream)
	w.WriteHeader(http.StatusOK)
}

func (a *airplayReceiver) handleScrub(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	if r.Method == http.MethodGet {
		_, _, dur := a.parent.streamState(a.activeID())
		pos := a.currentPosition()
		if dur < pos {
			dur = pos
		}
		w.Header().Set("Content-Type", "text/parameters")
		w.WriteHeader(http.StatusOK)
		_, _ = fmt.Fprintf(w, "duration: %.6f\nposition: %.6f\n", dur, pos)
		return
	}
	if posStr := r.URL.Query().Get("position"); posStr != "" {
		if pos, err := strconv.ParseFloat(posStr, 64); err == nil {
			a.mu.Lock()
			a.pausePos = pos
			a.startedAt = time.Now()
			a.mu.Unlock()
			a.parent.controlStream(a.activeID(), "seek", pos)
		}
	}
	w.WriteHeader(http.StatusOK)
}

func (a *airplayReceiver) handleRate(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	valStr := r.URL.Query().Get("value")
	if val, err := strconv.ParseFloat(valStr, 64); err == nil {
		if val == 0 {
			a.mu.Lock()
			if !a.paused {
				a.pausePos += time.Since(a.startedAt).Seconds()
				a.paused = true
			}
			a.mu.Unlock()
			a.parent.controlStream(a.activeID(), "pause", nil)
		} else {
			a.mu.Lock()
			if a.paused {
				a.startedAt = time.Now()
				a.paused = false
			}
			a.mu.Unlock()
			a.parent.controlStream(a.activeID(), "play", nil)
		}
	}
	w.WriteHeader(http.StatusOK)
}

func (a *airplayReceiver) handleStop(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	a.mu.Lock()
	sid := a.streamID
	a.streamID = ""
	a.paused = false
	a.pausePos = 0
	a.mu.Unlock()
	if sid != "" {
		a.parent.clearIncomingStream(sid, "sender_stopped")
	}
	w.WriteHeader(http.StatusOK)
}

func (a *airplayReceiver) handlePlaybackInfo(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	a.mu.Lock()
	hasStream := a.streamID != ""
	paused := a.paused
	a.mu.Unlock()

	_, _, dur := a.parent.streamState(a.activeID())

	pos := a.currentPosition()
	if hasStream && dur < pos {
		dur = pos
	}

	rate := 0.0
	if hasStream && !paused {
		rate = 1.0
	}
	ready := "false"
	if hasStream {
		ready = "true"
	}
	body := fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>duration</key>
	<real>%.6f</real>
	<key>position</key>
	<real>%.6f</real>
	<key>rate</key>
	<real>%.6f</real>
	<key>readyToPlay</key>
	<%s/>
	<key>playbackBufferEmpty</key>
	<false/>
	<key>playbackBufferFull</key>
	<false/>
	<key>playbackLikelyToKeepUp</key>
	<true/>
	<key>loadedTimeRanges</key>
	<array>
		<dict>
			<key>duration</key>
			<real>%.6f</real>
			<key>start</key>
			<real>0.000000</real>
		</dict>
	</array>
	<key>seekableTimeRanges</key>
	<array>
		<dict>
			<key>duration</key>
			<real>%.6f</real>
			<key>start</key>
			<real>0.000000</real>
		</dict>
	</array>
</dict>
</plist>
`, dur, pos, rate, ready, dur, dur)
	w.Header().Set("Content-Type", "text/x-apple-plist+xml")
	w.WriteHeader(http.StatusOK)
	_, _ = io.WriteString(w, body)
}

func (a *airplayReceiver) handleReverse(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	w.Header().Set("Upgrade", "PTTH/1.0")
	w.Header().Set("Connection", "Upgrade")
	w.WriteHeader(http.StatusSwitchingProtocols)
}

func (a *airplayReceiver) handleStreamXML(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	body := `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>height</key>
	<integer>1080</integer>
	<key>width</key>
	<integer>1920</integer>
	<key>overscanned</key>
	<false/>
	<key>refreshRate</key>
	<real>0.016666666666666666</real>
	<key>version</key>
	<string>220.68</string>
</dict>
</plist>
`
	w.Header().Set("Content-Type", "text/x-apple-plist+xml")
	w.WriteHeader(http.StatusOK)
	_, _ = io.WriteString(w, body)
}

// handleMirrorStream accepts AirPlay Screen Mirroring H.264 framed packets
// (128-byte header + AVCC/Annex-B NAL units) and publishes Annex-B H.264 into
// the liveBroadcaster so it can be relayed to Chromecast, Miracast, or DLNA.
func (a *airplayReceiver) handleMirrorStream(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	if r.Method != http.MethodPost {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	hub := newLiveBroadcaster()
	stream := &incomingStream{
		ID:          randomStreamID(),
		Protocol:    "airplay",
		Kind:        "live",
		Title:       "AirPlay Mirroring (" + senderHost(r) + ")",
		Sender:      senderHost(r),
		ContentType: "video/h264",
		Live:        true,
		CreatedAt:   time.Now(),
		liveHub:     hub,
	}
	a.parent.emitLog("airplay", fmt.Sprintf("Recopie vidéo AirPlay depuis %s", senderHost(r)))
	a.parent.setIncomingStream(stream)
	defer a.parent.clearIncomingStream(stream.ID, "disconnected")

	hdr := make([]byte, 128)
	startCode := []byte{0x00, 0x00, 0x00, 0x01}
	for {
		if _, err := io.ReadFull(r.Body, hdr); err != nil {
			return
		}
		payloadSize := binary.LittleEndian.Uint32(hdr[0:4])
		payloadType := binary.LittleEndian.Uint16(hdr[4:6])
		if payloadSize == 0 || payloadSize > 16<<20 {
			continue
		}
		payload := make([]byte, payloadSize)
		if _, err := io.ReadFull(r.Body, payload); err != nil {
			return
		}
		switch payloadType & 0xFF {
		case 0: // Video H.264 AVCC NALUs (4-byte big-endian length prefix)
			var out bytes.Buffer
			off := 0
			for off+4 <= len(payload) {
				nalLen := int(binary.BigEndian.Uint32(payload[off : off+4]))
				off += 4
				if nalLen <= 0 || off+nalLen > len(payload) {
					break
				}
				out.Write(startCode)
				out.Write(payload[off : off+nalLen])
				off += nalLen
			}
			if out.Len() > 0 {
				_, _ = hub.Write(out.Bytes())
			}
		case 1: // Codec configuration (avcC SPS/PPS)
			if spsPps := extractAVCCSPSPPS(payload); len(spsPps) > 0 {
				hub.mu.Lock()
				hub.header = spsPps
				hub.mu.Unlock()
				_, _ = hub.Write(spsPps)
			}
		}
	}
}

func extractAVCCSPSPPS(avcc []byte) []byte {
	if len(avcc) < 7 {
		return nil
	}
	var out bytes.Buffer
	startCode := []byte{0x00, 0x00, 0x00, 0x01}
	numSPS := int(avcc[5] & 0x1F)
	off := 6
	for i := 0; i < numSPS && off+2 <= len(avcc); i++ {
		l := int(binary.BigEndian.Uint16(avcc[off : off+2]))
		off += 2
		if off+l > len(avcc) {
			return out.Bytes()
		}
		out.Write(startCode)
		out.Write(avcc[off : off+l])
		off += l
	}
	if off >= len(avcc) {
		return out.Bytes()
	}
	numPPS := int(avcc[off])
	off++
	for i := 0; i < numPPS && off+2 <= len(avcc); i++ {
		l := int(binary.BigEndian.Uint16(avcc[off : off+2]))
		off += 2
		if off+l > len(avcc) {
			return out.Bytes()
		}
		out.Write(startCode)
		out.Write(avcc[off : off+l])
		off += l
	}
	return out.Bytes()
}

func (a *airplayReceiver) handleFPSetup(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	_, _ = io.Copy(io.Discard, io.LimitReader(r.Body, 4096))
	a.parent.emitLog("airplay", fmt.Sprintf("Client %s a demandé FairPlay DRM (non libre — utilisez AirPlay vidéo non chiffré ou le QR Web)", senderHost(r)))
	w.WriteHeader(http.StatusNotImplemented)
}

func (a *airplayReceiver) handleNoopOK(w http.ResponseWriter, r *http.Request) {
	echoAirPlayHeaders(w, r)
	_, _ = io.Copy(io.Discard, io.LimitReader(r.Body, 4096))
	w.WriteHeader(http.StatusOK)
}

func titleFromURL(rawURL, fallback string) string {
	base := rawURL
	if idx := strings.IndexAny(base, "?#"); idx >= 0 {
		base = base[:idx]
	}
	base = filepath.Base(base)
	if base == "" || base == "." || base == "/" {
		return fallback
	}
	if len(base) > 96 {
		base = base[:96]
	}
	return base
}

func guessMediaContentType(rawURL, fallback string) string {
	low := strings.ToLower(rawURL)
	if idx := strings.IndexAny(low, "?#"); idx >= 0 {
		low = low[:idx]
	}
	switch {
	case strings.HasSuffix(low, ".m3u8"):
		return "application/vnd.apple.mpegurl"
	case strings.HasSuffix(low, ".mp4"), strings.HasSuffix(low, ".m4v"):
		return "video/mp4"
	case strings.HasSuffix(low, ".mkv"):
		return "video/x-matroska"
	case strings.HasSuffix(low, ".webm"):
		return "video/webm"
	case strings.HasSuffix(low, ".ts"):
		return "video/mp2t"
	case strings.HasSuffix(low, ".mp3"):
		return "audio/mpeg"
	case strings.HasSuffix(low, ".flac"):
		return "audio/flac"
	case strings.HasSuffix(low, ".m4a"):
		return "audio/mp4"
	case strings.HasSuffix(low, ".ogg"), strings.HasSuffix(low, ".opus"):
		return "audio/ogg"
	case strings.HasSuffix(low, ".wav"):
		return "audio/wav"
	case strings.HasSuffix(low, ".jpg"), strings.HasSuffix(low, ".jpeg"):
		return "image/jpeg"
	case strings.HasSuffix(low, ".png"):
		return "image/png"
	default:
		return fallback
	}
}

func (a *airplayReceiver) activeID() string { a.mu.Lock(); defer a.mu.Unlock(); return a.streamID }
