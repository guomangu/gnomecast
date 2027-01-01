// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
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
	src := r.relayTSPipes[relayID]
	r.mu.Unlock()
	if src == nil {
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
	buf := make([]byte, 32*1024)
	for {
		n, err := src.Read(buf)
		if n > 0 {
			if _, werr := w.Write(buf[:n]); werr != nil {
				return
			}
			if flusher != nil {
				flusher.Flush()
			}
		}
		if err != nil {
			return
		}
	}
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
	if stream.liveHub != nil {
		w.Header().Set("Content-Type", stream.ContentType)
		w.Header().Set("Cache-Control", "no-store")
		w.WriteHeader(http.StatusOK)
		if req.Method == http.MethodHead {
			return
		}
		flusher, _ := w.(http.Flusher)
		if flusher != nil {
			flusher.Flush()
		}
		ch, unsub := stream.liveHub.Subscribe()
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
			http.Error(w, resErr.Error(), http.StatusBadGateway)
			return
		}
		proxyReq, err := http.NewRequestWithContext(req.Context(), req.Method, upstreamURL, nil)
		if err != nil {
			http.Error(w, "invalid upstream URL", http.StatusBadGateway)
			return
		}
		if rng := req.Header.Get("Range"); rng != "" {
			proxyReq.Header.Set("Range", rng)
		}
		if ua := req.Header.Get("User-Agent"); ua != "" {
			proxyReq.Header.Set("User-Agent", ua)
		}
		client := &http.Client{Timeout: 0}
		resp, err := client.Do(proxyReq)
		if err != nil {
			http.Error(w, "upstream unreachable", http.StatusBadGateway)
			return
		}
		defer resp.Body.Close()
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
		if req.Method != http.MethodHead {
			_, _ = io.Copy(w, resp.Body)
		}
		return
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
// a direct playable media URL using yt-dlp if available on the host.
func (r *castReceiver) resolvePlayableURL(ctx context.Context, stream *incomingStream) (string, string, error) {
	r.mu.Lock()
	src := stream.SourceURL
	ctype := stream.ContentType
	r.mu.Unlock()

	if src == "" {
		return "", "", errors.New("flux sans URL média directe (pour YouTube, lancez une vidéo avec AirPlay, DLNA ou le QR code)")
	}
	if !isWebVideoPage(src) {
		return src, ctype, nil
	}
	ytdlp, err := exec.LookPath("yt-dlp")
	if err != nil {
		return "", "", errors.New("yt-dlp requis pour relayer une URL YouTube DIAL (installez yt-dlp ou utilisez AirPlay/DLNA/QR)")
	}
	resCtx, cancel := context.WithTimeout(ctx, 15*time.Second)
	defer cancel()
	cmd := exec.CommandContext(resCtx, ytdlp, "--no-playlist", "-g",
		"-f", "best[ext=mp4][acodec!=none][vcodec!=none]/best[ext=mp4]/best", src)
	out, err := cmd.Output()
	if err != nil {
		return "", "", errors.New("impossible d'extraire le flux YouTube via yt-dlp")
	}
	direct := strings.TrimSpace(strings.SplitN(string(out), "\n", 2)[0])
	if !strings.HasPrefix(direct, "http://") && !strings.HasPrefix(direct, "https://") {
		return "", "", errors.New("URL directe YouTube invalide")
	}
	directType := guessMediaContentType(direct, "video/mp4")
	r.mu.Lock()
	stream.SourceURL = direct
	stream.ContentType = directType
	r.mu.Unlock()
	return direct, directType, nil
}

func needsLiveTranscode(targetProto, contentType string, live bool) bool {
	ct := strings.ToLower(contentType)
	if live {
		return true
	}
	if targetProto == "dlna" {
		// Most DLNA TVs cannot play HLS (.m3u8) or WebM directly.
		return strings.Contains(ct, "mpegurl") || strings.Contains(ct, "webm") || strings.Contains(ct, "h264")
	}
	// Google Cast & AirPlay cannot play raw MPEG-TS or raw H.264 directly.
	return strings.Contains(ct, "mp2t") || strings.Contains(ct, "h264")
}

func (r *castReceiver) startRelay(relayID string, target route, streamID, avMode string, economy, software bool) (string, error) {
	stream := r.getStreamByID(streamID)
	if stream == nil {
		return "", errors.New("no active incoming stream")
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
	// Replace only an existing relay with the exact same relayID; other relays keep running!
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
	r.relays[relayID] = ar
	r.mu.Unlock()

	r.emitRelayState(relayID, stream.ID, "connecting", target.Name, target.Protocol, stream.Title)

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
				r.emitRelayState(relayID, stream.ID, "relaying", target.Name, target.Protocol, stream.Title)
			case <-relayCtx.Done():
			}
		}()

		var relayErr error
		switch {
		case stream.FilePath != "":
			if avMode == "video" || avMode == "audio" || needsLiveTranscode(target.Protocol, stream.ContentType, false) {
				relayErr = r.relayLiveStream(relayCtx, relayID, stream, target, local, dst.Addr().String(), avMode, economy, playing)
				break
			}
			// Serve local file directly over our already-open receiver HTTP port!
			proxyURL := fmt.Sprintf("http://%s:%d/relay/stream/%s%s", local, r.httpPort, stream.ID, streamExtension(stream))
			req := request{
				Route: target,
				Source: sourceSpec{
					Kind: "file",
				},
			}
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
			if avMode == "video" || avMode == "audio" || needsLiveTranscode(target.Protocol, resolvedType, stream.Live) {
				relayErr = r.relayLiveStream(relayCtx, relayID, stream, target, local, dst.Addr().String(), avMode, economy, playing)
				break
			}
			proxyURL := fmt.Sprintf("http://%s:%d/relay/stream/%s%s", local, r.httpPort, stream.ID, streamExtension(stream))
			req := request{
				Route: target,
				Source: sourceSpec{
					Kind: "file",
				},
			}
			if target.Protocol == "dlna" {
				relayErr = playDLNA(relayCtx, req, dst.Addr().String(), local, proxyURL, resolvedType, playing, nil, func() {})
			} else if target.AirPlay1 {
				relayErr = playAirPlay1(relayCtx, req, proxyURL, playing, time.Second)
			} else {
				relayErr = playRemote(relayCtx, req, proxyURL, resolvedType, playing, r.askRelayPIN, r.pairKeys)
			}
		}

		if relayCtx.Err() != nil {
			r.emitRelayState(relayID, stream.ID, "idle", target.Name, target.Protocol, "")
			return
		}
		if relayErr != nil {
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

// relayLiveStream adapts an incoming stream into live MPEG-TS (for DLNA) or
// live HLS (for Google Cast / AirPlay) served directly on the receiver's
// already-open HTTP port (no random blocked ephemeral ports!).
func (r *castReceiver) relayLiveStream(ctx context.Context, relayID string, stream *incomingStream, target route, local, peer, avMode string, economy bool, playing chan<- struct{}) error {
	ffmpegPath, err := exec.LookPath("ffmpeg")
	if err != nil {
		return errors.New("ffmpeg unavailable for live relay")
	}
	inputURL := r.localRelayURL(stream)
	req := request{
		Route:  target,
		Source: sourceSpec{Kind: "desktop"},
	}

	scaleArgs := []string{}
	if economy && avMode != "audio" {
		scaleArgs = []string{"-vf", "scale=-2:min(720\\,ih)"}
	}
	vencArgs := pickRelayVideoEncoder(ffmpegPath)

	if target.Protocol == "dlna" {
		args := []string{"-hide_banner", "-loglevel", "error", "-fflags", "+genpts+discardcorrupt", "-i", inputURL}
		if avMode == "audio" {
			args = append(args, "-vn", "-c:a", "aac", "-b:a", "192k", "-f", "mpegts", "pipe:1")
		} else if avMode == "video" {
			args = append(args, scaleArgs...)
			args = append(args, "-an")
			args = append(args, vencArgs...)
			args = append(args, "-f", "mpegts", "pipe:1")
		} else if stream.ContentType == "video/mp2t" && !economy {
			args = append(args, "-c", "copy", "-f", "mpegts", "pipe:1")
		} else {
			args = append(args, scaleArgs...)
			args = append(args, vencArgs...)
			args = append(args, "-c:a", "aac", "-b:a", "128k", "-f", "mpegts", "pipe:1")
		}
		cmd := exec.CommandContext(ctx, ffmpegPath, args...)
		stdout, err := cmd.StdoutPipe()
		if err != nil {
			return err
		}
		if err := cmd.Start(); err != nil {
			return err
		}
		defer func() { _ = cmd.Process.Kill(); _ = cmd.Wait() }()

		r.mu.Lock()
		r.relayTSPipes[relayID] = stdout
		r.mu.Unlock()
		defer func() {
			r.mu.Lock()
			delete(r.relayTSPipes, relayID)
			r.mu.Unlock()
		}()

		mediaURL := fmt.Sprintf("http://%s:%d/relay/ts/%s/live.ts", local, r.httpPort, relayID)
		return playDLNA(ctx, req, peer, local, mediaURL, "video/mp2t", playing, nil, func() {})
	}

	// Google Cast & AirPlay: live HLS segmenter served on our open HTTP port!
	hlsDir, err := os.MkdirTemp("", "gnomecast-relay-hls-*")
	if err != nil {
		return err
	}
	defer os.RemoveAll(hlsDir)

	playlist := filepath.Join(hlsDir, "playlist.m3u8")
	segPattern := filepath.Join(hlsDir, "segment_%03d.ts")
	args := []string{"-hide_banner", "-loglevel", "error", "-fflags", "+genpts+discardcorrupt", "-i", inputURL}
	if avMode == "audio" {
		args = append(args, "-vn", "-c:a", "aac", "-b:a", "192k")
	} else if avMode == "video" {
		args = append(args, scaleArgs...)
		args = append(args, "-an")
		args = append(args, vencArgs...)
		args = append(args, "-g", "30")
	} else {
		args = append(args, scaleArgs...)
		args = append(args, vencArgs...)
		args = append(args, "-g", "30", "-c:a", "aac", "-b:a", "128k")
	}
	args = append(args,
		"-f", "hls", "-hls_time", "1", "-hls_list_size", "6",
		"-hls_flags", "delete_segments+independent_segments",
		"-hls_segment_filename", segPattern,
		playlist,
	)
	cmd := exec.CommandContext(ctx, ffmpegPath, args...)
	if err := cmd.Start(); err != nil {
		return err
	}
	defer func() { _ = cmd.Process.Kill(); _ = cmd.Wait() }()

	// Wait briefly for the first HLS playlist to appear.
	deadline := time.Now().Add(8 * time.Second)
	for time.Now().Before(deadline) {
		if _, err := os.Stat(playlist); err == nil {
			break
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(150 * time.Millisecond):
		}
	}

	r.mu.Lock()
	r.relayHLSDirs[relayID] = hlsDir
	r.mu.Unlock()
	defer func() {
		r.mu.Lock()
		delete(r.relayHLSDirs, relayID)
		r.mu.Unlock()
	}()

	mediaURL := fmt.Sprintf("http://%s:%d/relay/hls/%s/playlist.m3u8", local, r.httpPort, relayID)
	if target.AirPlay1 {
		return playAirPlay1(ctx, req, mediaURL, playing, time.Second)
	}
	return playRemote(ctx, req, mediaURL, "application/vnd.apple.mpegurl", playing, r.askRelayPIN, r.pairKeys)
}
