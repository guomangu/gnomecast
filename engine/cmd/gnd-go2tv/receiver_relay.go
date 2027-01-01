// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

func (r *castReceiver) registerRelayRoutes(mux *http.ServeMux) {
	mux.HandleFunc("/relay/stream/", r.handleRelayStream)
	mux.HandleFunc("/relay/hls/", r.handleRelayHLS)
	mux.HandleFunc("/relay/ts/", r.handleRelayTS)
}

func (r *castReceiver) handleRelayHLS(w http.ResponseWriter, req *http.Request) {
	w.Header().Set("Access-Control-Allow-Origin", "*")
	w.Header().Set("Access-Control-Allow-Methods", "GET, HEAD, OPTIONS")
	w.Header().Set("Access-Control-Allow-Headers", "Range, Content-Type")
	if req.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if req.Method != http.MethodGet && req.Method != http.MethodHead {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	rest := strings.TrimPrefix(req.URL.Path, "/relay/hls/")
	relayID, fileName, ok := strings.Cut(rest, "/")
	if !ok || relayID == "" || (fileName != "playlist.m3u8" && !liveSegment.MatchString(fileName)) {
		http.NotFound(w, req)
		return
	}
	r.mu.Lock()
	dir := r.relayHLSDirs[relayID]
	r.mu.Unlock()
	if dir == "" {
		http.NotFound(w, req)
		return
	}
	full := filepath.Join(dir, fileName)
	f, err := os.Open(full)
	if err != nil {
		http.NotFound(w, req)
		return
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil || !info.Mode().IsRegular() {
		http.NotFound(w, req)
		return
	}
	if fileName == "playlist.m3u8" {
		w.Header().Set("Content-Type", "application/vnd.apple.mpegurl")
	} else {
		w.Header().Set("Content-Type", "video/mp2t")
	}
	w.Header().Set("Cache-Control", "no-store")
	http.ServeContent(w, req, fileName, info.ModTime(), f)
}

func (r *castReceiver) handleRelayTS(w http.ResponseWriter, req *http.Request) {
	w.Header().Set("Access-Control-Allow-Origin", "*")
	w.Header().Set("Access-Control-Allow-Methods", "GET, HEAD, OPTIONS")
	if req.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if req.Method != http.MethodGet && req.Method != http.MethodHead {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	rest := strings.TrimPrefix(req.URL.Path, "/relay/ts/")
	relayID, fileName, ok := strings.Cut(rest, "/")
	if !ok || relayID == "" || fileName != "live.ts" {
		http.NotFound(w, req)
		return
	}
	r.mu.Lock()
	hub := r.relayTSHubs[relayID]
	r.mu.Unlock()
	if hub == nil {
		http.NotFound(w, req)
		return
	}
	w.Header().Set("Content-Type", "video/mp2t")
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("Accept-Ranges", "none")
	w.Header().Set("transferMode.dlna.org", "Streaming")
	w.Header().Set("contentFeatures.dlna.org", "DLNA.ORG_OP=00;DLNA.ORG_CI=1")
	w.WriteHeader(http.StatusOK)
	if req.Method == http.MethodHead {
		return
	}
	flusher, _ := w.(http.Flusher)
	if flusher != nil {
		flusher.Flush()
	}
	ch, unsub := hub.Subscribe()
	defer unsub()
	for {
		select {
		case <-req.Context().Done():
			return
		case chunk, ok := <-ch:
			if !ok {
				return
			}
			if _, werr := w.Write(chunk); werr != nil {
				return
			}
			if flusher != nil {
				flusher.Flush()
			}
		}
	}
}

// rewriteHLSPlaylist rewrites relative segment/variant URIs inside an .m3u8
// playlist to absolute URLs against baseRaw so clients reading via our local
// proxy never hit 404s on relative segment paths.
func rewriteHLSPlaylist(body []byte, baseRaw string) []byte {
	baseURL, err := url.Parse(baseRaw)
	if err != nil {
		return body
	}
	var out bytes.Buffer
	scanner := bufio.NewScanner(bytes.NewReader(body))
	for scanner.Scan() {
		line := scanner.Text()
		trimmed := strings.TrimSpace(line)
		if trimmed == "" {
			out.WriteString(line + "\n")
			continue
		}
		if strings.HasPrefix(trimmed, "#") {
			// Rewrite URI="..." attributes inside EXT-X-MAP / EXT-X-KEY / EXT-X-MEDIA tags.
			if idx := strings.Index(line, `URI="`); idx >= 0 {
				rest := line[idx+5:]
				if end := strings.IndexByte(rest, '"'); end > 0 {
					orig := rest[:end]
					if ref, perr := url.Parse(orig); perr == nil && !ref.IsAbs() {
						abs := baseURL.ResolveReference(ref).String()
						line = line[:idx+5] + abs + rest[end:]
					}
				}
			}
			out.WriteString(line + "\n")
			continue
		}
		if ref, perr := url.Parse(trimmed); perr == nil && !ref.IsAbs() {
			out.WriteString(baseURL.ResolveReference(ref).String() + "\n")
		} else {
			out.WriteString(line + "\n")
		}
	}
	return out.Bytes()
}

func (r *castReceiver) handleRelayStream(w http.ResponseWriter, req *http.Request) {
	id := strings.TrimPrefix(req.URL.Path, "/relay/stream/")
	if dot := strings.IndexByte(id, '.'); dot > 0 {
		id = id[:dot]
	}
	stream := r.getStreamByID(id)
	if stream == nil || stream.ID != id {
		http.NotFound(w, req)
		return
	}
	w.Header().Set("Access-Control-Allow-Origin", "*")
	w.Header().Set("Access-Control-Allow-Methods", "GET, HEAD, OPTIONS")
	w.Header().Set("Access-Control-Allow-Headers", "Range, Content-Type")
	if req.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if req.Method != http.MethodGet && req.Method != http.MethodHead {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}

	// 1. Local file or photo.
	if stream.FilePath != "" {
		f, err := os.Open(stream.FilePath)
		if err != nil {
			http.Error(w, "file unavailable", http.StatusNotFound)
			return
		}
		defer f.Close()
		info, err := f.Stat()
		if err != nil {
			http.Error(w, "stat failed", http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", stream.ContentType)
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("transferMode.dlna.org", "Streaming")
		w.Header().Set("contentFeatures.dlna.org", "DLNA.ORG_OP=01;DLNA.ORG_CI=0")
		http.ServeContent(w, req, info.Name(), info.ModTime(), f)
		return
	}

	// 2. Live incoming stream (AirPlay mirroring, Miracast RTP/TS, Web Live).
	if stream.liveHub != nil || stream.vlc != nil {
		w.Header().Set("Content-Type", stream.ContentType)
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("Accept-Ranges", "none")
		w.WriteHeader(http.StatusOK)
		if req.Method == http.MethodHead {
			return
		}
		flusher, _ := w.(http.Flusher)
		if flusher != nil {
			flusher.Flush()
		}
		var ch <-chan []byte
		var unsub func()
		if stream.vlc != nil {
			ch, unsub = stream.vlc.subscribe(r, stream)
		} else {
			ch, unsub = stream.liveHub.Subscribe()
		}
		defer unsub()
		for {
			select {
			case <-req.Context().Done():
				return
			case chunk, ok := <-ch:
				if !ok {
					return
				}
				if _, err := w.Write(chunk); err != nil {
					return
				}
				if flusher != nil {
					flusher.Flush()
				}
			}
		}
	}

	// 3. Remote URL proxy (AirPlay /play, DLNA SetAVTransportURI, Cast LOAD, DIAL, Web URL).
	if stream.SourceURL != "" {
		upstreamURL, resolvedType, resErr := r.resolvePlayableURL(req.Context(), stream)
		if resErr != nil {
			r.emitLog("relay", resErr.Error())
			http.Error(w, resErr.Error(), http.StatusBadGateway)
			return
		}
		if req.Method == http.MethodHead && stream.Live {
			w.Header().Set("Content-Type", resolvedType)
			w.Header().Set("Cache-Control", "no-store")
			w.Header().Set("Accept-Ranges", "none")
			w.Header().Set("transferMode.dlna.org", "Streaming")
			w.WriteHeader(http.StatusOK)
			return
		}
		proxyReq, err := http.NewRequestWithContext(req.Context(), req.Method, upstreamURL, nil)
		if err != nil {
			http.Error(w, "invalid upstream URL", http.StatusBadGateway)
			return
		}
		if rng := req.Header.Get("Range"); rng != "" && !stream.Live {
			proxyReq.Header.Set("Range", rng)
		}
		if ua := req.Header.Get("User-Agent"); ua != "" {
			proxyReq.Header.Set("User-Agent", ua)
		}
		client := &http.Client{Timeout: 0}
		resp, err := client.Do(proxyReq)
		if err != nil {
			if req.Context().Err() != nil {
				return
			}
			r.emitLog("relay", fmt.Sprintf("Source inaccessible: %v", err))
			http.Error(w, "upstream unreachable", http.StatusBadGateway)
			return
		}
		defer resp.Body.Close()

		ct := resp.Header.Get("Content-Type")
		if ct == "" {
			ct = resolvedType
		}
		isHLS := strings.Contains(strings.ToLower(ct), "mpegurl") || strings.Contains(strings.ToLower(upstreamURL), ".m3u8")

		if isHLS && req.Method == http.MethodGet && resp.StatusCode == http.StatusOK {
			raw, rerr := io.ReadAll(io.LimitReader(resp.Body, 4<<20))
			if rerr != nil {
				http.Error(w, "playlist read error", http.StatusBadGateway)
				return
			}
			rewritten := rewriteHLSPlaylist(raw, resp.Request.URL.String())
			w.Header().Set("Content-Type", "application/vnd.apple.mpegurl")
			w.Header().Set("Content-Length", fmt.Sprintf("%d", len(rewritten)))
			w.Header().Set("Cache-Control", "no-store")
			w.WriteHeader(http.StatusOK)
			_, _ = w.Write(rewritten)
			return
		}

		for _, hdr := range []string{"Content-Type", "Content-Length", "Content-Range", "Accept-Ranges"} {
			if v := resp.Header.Get(hdr); v != "" {
				w.Header().Set(hdr, v)
			}
		}
		if w.Header().Get("Content-Type") == "" {
			w.Header().Set("Content-Type", resolvedType)
		}
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("transferMode.dlna.org", "Streaming")
		w.Header().Set("contentFeatures.dlna.org", "DLNA.ORG_OP=01;DLNA.ORG_CI=0")
		w.WriteHeader(resp.StatusCode)
		if req.Method == http.MethodHead {
			return
		}
		flusher, _ := w.(http.Flusher)
		if flusher != nil {
			flusher.Flush()
		}
		buf := make([]byte, 32*1024)
		for {
			n, rerr := resp.Body.Read(buf)
			if n > 0 {
				if _, werr := w.Write(buf[:n]); werr != nil {
					return
				}
				if flusher != nil {
					flusher.Flush()
				}
			}
			if rerr != nil {
				return
			}
		}
	}

	http.NotFound(w, req)
}

func (r *castReceiver) emitRelayState(relayID, streamID, state, targetName, proto, detail string) {
	r.mu.Lock()
	if ar, ok := r.relays[relayID]; ok {
		ar.state = state
		ar.detail = detail
		if state == "idle" || state == "error" {
			delete(r.relays, relayID)
		}
	}
	r.mu.Unlock()

	r.emit(message{
		"v":           1,
		"event":       "relay_state",
		"relay_id":    relayID,
		"stream_id":   streamID,
		"state":       state,
		"target_name": targetName,
		"protocol":    proto,
		"detail":      detail,
	})
}

func (r *castReceiver) stopRelay(relayID string) {
	r.mu.Lock()
	var toStop []*activeRelay
	if relayID != "" {
		if ar, ok := r.relays[relayID]; ok {
			toStop = append(toStop, ar)
			delete(r.relays, relayID)
		}
	} else {
		for _, ar := range r.relays {
			toStop = append(toStop, ar)
		}
		clear(r.relays)
	}
	r.mu.Unlock()

	for _, ar := range toStop {
		if ar.cancel != nil {
			ar.cancel()
		}
		r.emitRelayState(ar.id, ar.streamID, "idle", ar.targetName, ar.protocol, "")
	}
}

func (r *castReceiver) stopRelaysForStream(streamID string) {
	r.mu.Lock()
	var toStop []*activeRelay
	for id, ar := range r.relays {
		if ar.streamID == streamID {
			toStop = append(toStop, ar)
			delete(r.relays, id)
		}
	}
	r.mu.Unlock()

	for _, ar := range toStop {
		if ar.cancel != nil {
			ar.cancel()
		}
		r.emitRelayState(ar.id, ar.streamID, "idle", ar.targetName, ar.protocol, "")
	}
}

func (r *castReceiver) deliverPIN(pin string) bool {
	r.mu.Lock()
	ch := r.pendingPIN
	r.mu.Unlock()
	if ch == nil {
		return false
	}
	select {
	case ch <- pin:
		return true
	default:
		return false
	}
}

func (r *castReceiver) askRelayPIN(ctx context.Context) (string, error) {
	ch := make(chan string, 1)
	r.mu.Lock()
	r.pendingPIN = ch
	r.mu.Unlock()
	defer func() {
		r.mu.Lock()
		if r.pendingPIN == ch {
			r.pendingPIN = nil
		}
		r.mu.Unlock()
	}()
	r.emit(message{"v": 1, "event": "relay_pairing_required"})
	select {
	case pin := <-ch:
		return pin, nil
	case <-ctx.Done():
		return "", ctx.Err()
	case <-time.After(90 * time.Second):
		return "", errors.New("pairing timeout")
	}
}

// isWebVideoPage detects URLs that are HTML video pages (e.g. YouTube DIAL)
// rather than direct media files/streams.
func isWebVideoPage(rawURL string) bool {
	low := strings.ToLower(rawURL)
	return strings.Contains(low, "youtube.com/watch") ||
		strings.Contains(low, "music.youtube.com/watch") ||
		strings.Contains(low, "youtu.be/") ||
		strings.Contains(low, "youtube.com/shorts/")
}

// resolvePlayableURL resolves HTML video page URLs (such as YouTube DIAL) into
// a direct playable media URL using yt-dlp if available on the host, caching
// the result per stream so concurrent preview & relays share a single lookup.
func (r *castReceiver) resolvePlayableURL(ctx context.Context, stream *incomingStream) (string, string, error) {
	stream.resolveMu.Lock()
	defer stream.resolveMu.Unlock()

	if stream.resolvedURL != "" {
		return stream.resolvedURL, stream.resolvedType, nil
	}
	src, ctype := stream.SourceURL, stream.ContentType

	if src == "" {
		return "", "", errors.New("flux sans URL média directe")
	}
	if !isWebVideoPage(src) {
		return src, ctype, nil
	}
	ytdlp, err := exec.LookPath("yt-dlp")
	if err != nil {
		return "", "", errors.New("yt-dlp requis pour lire une URL YouTube DIAL (installez yt-dlp)")
	}
	resCtx, cancel := context.WithTimeout(ctx, 20*time.Second)
	defer cancel()

	formatSpec := "best[ext=mp4][acodec!=none][vcodec!=none]/best[acodec!=none][vcodec!=none]/bestaudio[ext=m4a]/bestaudio/best"
	if strings.HasPrefix(strings.ToLower(ctype), "audio/") {
		formatSpec = "bestaudio[ext=m4a]/bestaudio/best[ext=mp4]/best"
	}
	cmd := exec.CommandContext(resCtx, ytdlp, "--no-playlist", "--no-warnings",
		"--print", "title", "--print", "url", "-f", formatSpec, src)
	out, err := cmd.Output()
	if err != nil {
		return "", "", errors.New("impossible d'extraire le flux YouTube via yt-dlp")
	}
	lines := strings.Split(strings.TrimSpace(string(out)), "\n")
	var resolvedTitle, direct string
	for _, l := range lines {
		l = strings.TrimSpace(l)
		if strings.HasPrefix(l, "http://") || strings.HasPrefix(l, "https://") {
			direct = l
		} else if resolvedTitle == "" && l != "" {
			resolvedTitle = l
		}
	}
	if direct == "" {
		return "", "", errors.New("URL directe YouTube introuvable")
	}
	directType := guessMediaContentType(direct, ctype)
	if directType == "" {
		directType = "video/mp4"
	}
	stream.resolvedURL, stream.resolvedType = direct, directType
	if resolvedTitle != "" {
		r.emitLog("dial", fmt.Sprintf("YouTube résolu: %s", resolvedTitle))
	}
	return direct, directType, nil
}

func needsLiveTranscode(targetProto, contentType string, live bool) bool {
	ct := strings.ToLower(contentType)
	if live {
		return true
	}
	if strings.Contains(ct, "octet-stream") || strings.Contains(ct, "h264") || strings.Contains(ct, "flv") {
		return true
	}
	if targetProto == "dlna" {
		// Most DLNA TVs cannot play HLS (.m3u8), WebM, Matroska, or Ogg/Opus reliably.
		return strings.Contains(ct, "mpegurl") || strings.Contains(ct, "webm") ||
			strings.Contains(ct, "matroska") || strings.Contains(ct, "ogg")
	}
	if targetProto == "airplay" {
		// AirPlay video targets expect MP4/HLS H.264+AAC (not Matroska/WebM/MPEG-TS/Ogg).
		return strings.Contains(ct, "mp2t") || strings.Contains(ct, "webm") ||
			strings.Contains(ct, "matroska") || strings.Contains(ct, "ogg")
	}
	// Google Cast cannot play raw MPEG-TS or raw H.264 directly.
	return strings.Contains(ct, "mp2t") || strings.Contains(ct, "h264")
}

func (r *castReceiver) startRelay(relayID string, target route, streamID, avMode string, economy, software bool) (string, error) {
	stream := r.getStreamByID(streamID)
	if stream == nil {
		return "", errors.New("no active incoming stream")
	}
	if target.AudioOnly && avMode == "video" {
		return "", errors.New("cible audio incompatible avec le mode vidéo seule")
	}
	dst, err := destination(target)
	if err != nil {
		return "", err
	}
	local, err := sourceAddress(target, dst)
	if err != nil {
		return "", err
	}

	if relayID == "" {
		seq := r.relaySeq.Add(1)
		relayID = fmt.Sprintf("rel-%d-%s", seq, stream.ID)
	}
	r.stopRelay(relayID)

	relayCtx, cancel := context.WithCancel(r.ctx)
	ar := &activeRelay{
		id:         relayID,
		streamID:   stream.ID,
		targetName: target.Name,
		protocol:   target.Protocol,
		state:      "connecting",
		detail:     stream.Title,
		cancel:     cancel,
	}
	r.mu.Lock()
	if r.streams[stream.ID] != stream {
		r.mu.Unlock()
		cancel()
		return "", errors.New("flux arrêté avant le démarrage du relais")
	}
	r.relays[relayID] = ar
	r.mu.Unlock()

	r.emitRelayState(relayID, stream.ID, "connecting", target.Name, target.Protocol, stream.Title)
	r.emitLog("relay", fmt.Sprintf("Relais %s → %s (%s)", stream.Title, target.Name, target.Protocol))

	r.wg.Add(1)
	go func() {
		defer r.wg.Done()
		defer cancel()

		playing := make(chan struct{})
		donePlaying := make(chan struct{})
		go func() {
			defer close(donePlaying)
			select {
			case <-playing:
				r.emitLog("relay", fmt.Sprintf("Lecture confirmée par %s (%s)", target.Name, target.Protocol))
				r.emitRelayState(relayID, stream.ID, "relaying", target.Name, target.Protocol, stream.Title)
			case <-relayCtx.Done():
			}
		}()

		var relayErr error
		switch {
		case target.Protocol == "airplay" && target.AudioOnly:
			// The speaker client reads PCM from Source.Path, not the HLS URL.
			input := r.localRelayURL(stream)
			req := request{Route: target, Source: sourceSpec{Kind: "file", Path: input}}
			if stream.Live {
				req.Source.Kind = "desktop"
			}
			relayErr = playRemote(relayCtx, req, input, "audio/pcm", playing, r.askRelayPIN, r.pairKeys)
		case stream.FilePath != "":
			if (target.AudioOnly && !strings.HasPrefix(stream.ContentType, "audio/")) || avMode == "video" || avMode == "audio" || needsLiveTranscode(target.Protocol, stream.ContentType, false) {
				relayErr = r.relayLiveStream(relayCtx, relayID, stream, target, local, dst.Addr().String(), avMode, economy, playing)
				break
			}
			proxyURL := fmt.Sprintf("http://%s:%d/relay/stream/%s%s", local, r.httpPort, stream.ID, streamExtension(stream))
			req := request{Route: target, Source: sourceSpec{Kind: "file"}}
			if target.Protocol == "dlna" {
				relayErr = playDLNA(relayCtx, req, dst.Addr().String(), local, proxyURL, stream.ContentType, playing, nil, func() {})
			} else if target.AirPlay1 {
				relayErr = playAirPlay1(relayCtx, req, proxyURL, playing, time.Second)
			} else {
				relayErr = playRemote(relayCtx, req, proxyURL, stream.ContentType, playing, r.askRelayPIN, r.pairKeys)
			}

		case stream.liveHub != nil:
			relayErr = r.relayLiveStream(relayCtx, relayID, stream, target, local, dst.Addr().String(), avMode, economy, playing)

		default:
			_, resolvedType, resErr := r.resolvePlayableURL(relayCtx, stream)
			if resErr != nil {
				relayErr = resErr
				break
			}
			if (target.AudioOnly && !strings.HasPrefix(resolvedType, "audio/")) || avMode == "video" || avMode == "audio" || needsLiveTranscode(target.Protocol, resolvedType, stream.Live) {
				relayErr = r.relayLiveStream(relayCtx, relayID, stream, target, local, dst.Addr().String(), avMode, economy, playing)
				break
			}
			proxyURL := fmt.Sprintf("http://%s:%d/relay/stream/%s%s", local, r.httpPort, stream.ID, streamExtension(stream))
			req := request{Route: target, Source: sourceSpec{Kind: "file"}}
			if target.Protocol == "dlna" {
				relayErr = playDLNA(relayCtx, req, dst.Addr().String(), local, proxyURL, resolvedType, playing, nil, func() {})
			} else if target.AirPlay1 {
				relayErr = playAirPlay1(relayCtx, req, proxyURL, playing, time.Second)
			} else {
				relayErr = playRemote(relayCtx, req, proxyURL, resolvedType, playing, r.askRelayPIN, r.pairKeys)
			}
		}

		canceled := relayCtx.Err() != nil
		cancel()
		<-donePlaying
		if canceled {
			return
		}
		if relayErr != nil {
			r.emitLog("relay", fmt.Sprintf("Erreur relais vers %s: %v", target.Name, relayErr))
			r.emitRelayState(relayID, stream.ID, "error", target.Name, target.Protocol, relayErr.Error())
		} else {
			r.emitRelayState(relayID, stream.ID, "idle", target.Name, target.Protocol, "")
		}
	}()
	return relayID, nil
}

// pickRelayVideoEncoder detects an available H.264 encoder in the host FFmpeg
// (Fedora ffmpeg-free ships libopenh264 rather than libx264).
func pickRelayVideoEncoder(ffmpegPath string) []string {
	out, err := exec.Command(ffmpegPath, "-hide_banner", "-encoders").Output()
	if err == nil {
		text := string(out)
		if strings.Contains(text, " libx264 ") {
			return []string{"-c:v", "libx264", "-preset", "ultrafast", "-tune", "zerolatency", "-pix_fmt", "yuv420p"}
		}
		if strings.Contains(text, " libopenh264 ") {
			return []string{"-c:v", "libopenh264", "-b:v", "4000k", "-pix_fmt", "yuv420p"}
		}
	}
	return []string{"-c:v", "mpeg2video", "-b:v", "6000k", "-pix_fmt", "yuv420p"}
}

type boundedBuffer struct {
	mu  sync.Mutex
	buf bytes.Buffer
	max int
}

func (b *boundedBuffer) Write(p []byte) (int, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	size := len(p)
	if b.buf.Len()+len(p) > b.max {
		excess := b.buf.Len() + len(p) - b.max
		if excess >= b.buf.Len() {
			b.buf.Reset()
		} else {
			b.buf.Next(excess)
		}
	}
	if len(p) > b.max {
		p = p[len(p)-b.max:]
	}
	_, err := b.buf.Write(p)
	return size, err
}

func (b *boundedBuffer) String() string {
	b.mu.Lock()
	defer b.mu.Unlock()
	return strings.TrimSpace(b.buf.String())
}

// Keep the track selection local to this output. A sibling may use another mode.
func relayArgs(input string, stream *incomingStream, mode string, economy bool, encoder []string, hlsDir string) []string {
	scale := "scale=trunc(iw/2)*2:trunc(ih/2)*2"
	if economy {
		scale = "scale=-2:min(720\\,trunc(ih/2)*2)"
	}
	args := []string{"-hide_banner", "-loglevel", "error", "-fflags", "+genpts+discardcorrupt"}
	if !stream.Live {
		args = append(args, "-re")
	}
	args = append(args, "-i", input, "-sn", "-dn")
	switch {
	case mode == "audio":
		args = append(args, "-vn", "-c:a", "aac", "-b:a", "192k")
	case hlsDir == "" && mode != "video" && stream.ContentType == "video/mp2t" && !economy:
		args = append(args, "-c", "copy")
	default:
		args = append(args, "-vf", scale)
		args = append(args, encoder...)
		args = append(args, "-g", "30")
		if mode == "video" {
			args = append(args, "-an")
		} else {
			args = append(args, "-c:a", "aac", "-b:a", "128k")
		}
	}
	if hlsDir == "" {
		return append(args, "-f", "mpegts", "pipe:1")
	}
	return append(args, "-f", "hls", "-hls_time", "1", "-hls_list_size", "6",
		"-hls_flags", "delete_segments+independent_segments",
		"-hls_segment_filename", filepath.Join(hlsDir, "segment_%03d.ts"), filepath.Join(hlsDir, "playlist.m3u8"))
}

// relayLiveStream adapts an incoming stream into live MPEG-TS (for DLNA) or
// live HLS (for Google Cast / AirPlay) served directly on the receiver's
// already-open HTTP port (no random blocked ephemeral ports!).
func (r *castReceiver) relayLiveStream(ctx context.Context, relayID string, stream *incomingStream, target route, local, peer, avMode string, economy bool, playing chan<- struct{}) error {
	ffmpegPath, err := exec.LookPath("ffmpeg")
	if err != nil {
		return errors.New("ffmpeg unavailable for live relay")
	}
	if target.AirPlay1 && !target.AirPlay1HLS {
		return errors.New("la cible AirPlay 1 ne déclare pas la prise en charge du direct HLS")
	}
	ctx, stop := context.WithCancelCause(ctx)
	defer stop(nil)
	inputURL := r.localRelayURL(stream)
	req := request{
		Route:  target,
		Source: sourceSpec{Kind: "desktop"},
	}

	stream.resolveMu.Lock()
	ctype := stream.resolvedType
	stream.resolveMu.Unlock()
	if ctype == "" {
		ctype = stream.ContentType
	}
	isAudioSource := strings.HasPrefix(strings.ToLower(ctype), "audio/")
	effectiveMode := avMode
	if isAudioSource || target.AudioOnly {
		effectiveMode = "audio"
	}

	r.emitLog("relay", fmt.Sprintf("Transcodage FFmpeg vers %s (%s, %s)", target.Name, target.Protocol, effectiveMode))
	var vencArgs []string
	if effectiveMode != "audio" {
		vencArgs = pickRelayVideoEncoder(ffmpegPath)
	}
	stderrBuf := &boundedBuffer{max: 2048}
	if target.Protocol == "dlna" {
		args := relayArgs(inputURL, stream, effectiveMode, economy, vencArgs, "")
		cmd := exec.CommandContext(ctx, ffmpegPath, args...)
		cmd.Stderr = stderrBuf
		stdout, err := cmd.StdoutPipe()
		if err != nil {
			return err
		}
		if err := cmd.Start(); err != nil {
			return err
		}

		hub := newLiveBroadcaster()
		ffmpegDone := make(chan struct{})
		go func() {
			defer hub.Close()
			buf := make([]byte, 32*1024)
			for {
				n, rerr := stdout.Read(buf)
				if n > 0 {
					_, _ = hub.Write(buf[:n])
				}
				if rerr != nil {
					break
				}
			}
			if err := cmd.Wait(); err != nil {
				stop(fmt.Errorf("transcodage FFmpeg échoué : %w %s", err, stderrBuf.String()))
			}
			close(ffmpegDone)
		}()
		defer func() {
			_ = cmd.Process.Kill()
			hub.Close()
			<-ffmpegDone
		}()

		r.mu.Lock()
		r.relayTSHubs[relayID] = hub
		r.mu.Unlock()
		defer func() {
			r.mu.Lock()
			if r.relayTSHubs[relayID] == hub {
				delete(r.relayTSHubs, relayID)
			}
			r.mu.Unlock()
		}()

		mediaURL := fmt.Sprintf("http://%s:%d/relay/ts/%s/live.ts", local, r.httpPort, relayID)
		playErr := playDLNA(ctx, req, peer, local, mediaURL, "video/mp2t", playing, nil, func() {})
		if ctx.Err() != nil {
			return context.Cause(ctx)
		}
		if playErr != nil {
			if msg := stderrBuf.String(); msg != "" {
				return fmt.Errorf("%w (ffmpeg: %s)", playErr, msg)
			}
		}
		return playErr
	}

	// Google Cast & AirPlay: live HLS segmenter served on our open HTTP port!
	hlsDir, err := os.MkdirTemp("", "gnomecast-relay-hls-*")
	if err != nil {
		return err
	}
	defer os.RemoveAll(hlsDir)

	playlist := filepath.Join(hlsDir, "playlist.m3u8")
	args := relayArgs(inputURL, stream, effectiveMode, economy, vencArgs, hlsDir)
	cmd := exec.CommandContext(ctx, ffmpegPath, args...)
	cmd.Stderr = stderrBuf
	if err := cmd.Start(); err != nil {
		return err
	}
	ffmpegDone := make(chan struct{})
	go func() {
		if err := cmd.Wait(); err != nil {
			stop(fmt.Errorf("transcodage FFmpeg échoué : %w %s", err, stderrBuf.String()))
		}
		close(ffmpegDone)
	}()
	defer func() {
		_ = cmd.Process.Kill()
		<-ffmpegDone
	}()

	// Wait for the first HLS playlist to appear, or fail fast if FFmpeg exits early.
	ready := false
	deadline := time.Now().Add(10 * time.Second)
	for !ready && time.Now().Before(deadline) {
		if info, serr := os.Stat(playlist); serr == nil && info.Size() > 0 {
			ready = true
			break
		}
		select {
		case <-ctx.Done():
			return context.Cause(ctx)
		case <-ffmpegDone:
			if ctx.Err() != nil {
				return context.Cause(ctx)
			}
			if info, err := os.Stat(playlist); err != nil || info.Size() == 0 {
				return errors.New("FFmpeg terminé sans playlist HLS")
			}
			ready = true
		case <-time.After(150 * time.Millisecond):
		}
	}
	if !ready {
		msg := stderrBuf.String()
		if msg != "" {
			return fmt.Errorf("flux source illisible par FFmpeg: %s", msg)
		}
		return errors.New("délai dépassé : aucune donnée reçue de la source")
	}

	r.mu.Lock()
	r.relayHLSDirs[relayID] = hlsDir
	r.mu.Unlock()
	defer func() {
		r.mu.Lock()
		if r.relayHLSDirs[relayID] == hlsDir {
			delete(r.relayHLSDirs, relayID)
		}
		r.mu.Unlock()
	}()

	r.emitLog("relay", fmt.Sprintf("Playlist HLS prête pour %s", target.Name))
	mediaURL := fmt.Sprintf("http://%s:%d/relay/hls/%s/playlist.m3u8", local, r.httpPort, relayID)
	mime := "application/vnd.apple.mpegurl"
	if effectiveMode == "audio" {
		mime = "audio/mpegurl"
	}
	err = playRemote(ctx, req, mediaURL, mime, playing, r.askRelayPIN, r.pairKeys)
	if ctx.Err() != nil {
		return context.Cause(ctx)
	}
	return err
}
