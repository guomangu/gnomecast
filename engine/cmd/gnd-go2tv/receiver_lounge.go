// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"strconv"
	"strings"
	"sync"
	"time"
)

// youtubeLoungeSession implements the YouTube / YouTube Music DIAL + Lounge
// Receiver protocol so the real YouTube & YouTube Music mobile apps can pair
// via DIAL (POST /apps/YouTube with pairingCode=...) and send video/track
// playback commands (setPlaylist, play, pause, seekTo, stopVideo, setVolume)
// over YouTube's BrowserChannel (bc/bind).
type youtubeLoungeSession struct {
	parent  *castReceiver
	appName string
	baseURL string // defaults to "https://www.youtube.com"
	client  *http.Client

	mu           sync.Mutex
	screenID     string
	loungeToken  string
	sid          string
	gsessionID   string
	lastAID      int64
	rid          int64
	running      bool
	senderIP     string
	streamID     string
	currentVid   string
	currentState int // 1=playing, 2=paused, 3=buffering, 0=ended
	ctx          context.Context
	cancel       context.CancelFunc
	loopStarted  bool
}

func newYouTubeLoungeSession(parent *castReceiver, appName, baseURL string) *youtubeLoungeSession {
	if baseURL == "" {
		baseURL = "https://www.youtube.com"
	}
	return &youtubeLoungeSession{
		parent:  parent,
		appName: appName,
		baseURL: strings.TrimRight(baseURL, "/"),
		client: &http.Client{
			Timeout: 0, // long-poll requests manage their own context deadlines
		},
		rid: 1,
	}
}

func (y *youtubeLoungeSession) statusInfo() (running bool, screenID string) {
	y.mu.Lock()
	defer y.mu.Unlock()
	return y.running, y.screenID
}

func (y *youtubeLoungeSession) stop() {
	y.mu.Lock()
	cancel := y.cancel
	sid := y.streamID
	y.running = false
	y.loopStarted = false
	y.streamID = ""
	y.currentVid = ""
	y.ctx = nil
	y.sid, y.gsessionID, y.loungeToken = "", "", ""
	y.lastAID = 0
	y.cancel = nil
	y.mu.Unlock()

	if cancel != nil {
		cancel()
	}
	if sid != "" {
		y.parent.clearIncomingStream(sid, "sender_stopped")
	}
}

// launch handles a DIAL POST /apps/YouTube or /apps/YouTubeMusic payload.
// Supports both direct v=<videoId> launches and modern pairingCode=<uuid>
// Lounge pairing launches.
func (y *youtubeLoungeSession) launch(rawPayload, senderIP string) error {
	params, _ := url.ParseQuery(strings.TrimSpace(rawPayload))
	vid := strings.TrimSpace(params.Get("v"))
	pairingCode := strings.TrimSpace(params.Get("pairingCode"))

	y.mu.Lock()
	y.senderIP = senderIP
	y.running = true
	if y.ctx == nil {
		y.ctx, y.cancel = context.WithCancel(y.parent.ctx)
	}
	sessionCtx := y.ctx
	y.mu.Unlock()

	if vid != "" {
		y.activateVideo(vid, senderIP)
	}

	if pairingCode != "" {
		cleanCode := strings.ReplaceAll(pairingCode, "-", "")
		y.parent.emitLog("dial", fmt.Sprintf("%s appairage Lounge demandé depuis %s", y.appName, senderIP))
		if err := y.ensureScreenAndRegister(sessionCtx, cleanCode); err != nil {
			y.mu.Lock()
			if y.ctx == sessionCtx && !y.loopStarted && y.streamID == "" {
				y.running = false
				y.loungeToken = ""
			}
			y.mu.Unlock()
			y.parent.emitLog("dial", y.appName+" : échec de l’appairage Lounge")
			return err
		}
		y.mu.Lock()
		if y.ctx != sessionCtx || sessionCtx.Err() != nil {
			y.mu.Unlock()
			return context.Canceled
		}
		startLoop := !y.loopStarted
		if startLoop {
			y.loopStarted = true
		}
		y.mu.Unlock()
		if startLoop {
			y.parent.wg.Add(1)
			go func() {
				defer y.parent.wg.Done()
				y.runBindLoop(sessionCtx)
			}()
		}
	}
	return nil
}

func (y *youtubeLoungeSession) ensureScreenAndRegister(ctx context.Context, pairingCode string) error {
	y.mu.Lock()
	screenID := y.screenID
	token := y.loungeToken
	y.mu.Unlock()

	if screenID == "" {
		id, err := y.generateScreenID(ctx)
		if err != nil {
			return err
		}
		screenID = id
		y.mu.Lock()
		y.screenID = screenID
		y.mu.Unlock()
	}

	if token == "" {
		tok, err := y.fetchLoungeToken(ctx, screenID)
		if err != nil {
			return err
		}
		token = tok
		y.mu.Lock()
		y.loungeToken = token
		y.mu.Unlock()
	}

	if pairingCode != "" {
		if err := y.registerPairingCode(ctx, screenID, token, pairingCode); err != nil {
			return err
		}
		y.parent.emitLog("dial", fmt.Sprintf("%s appairé au téléphone (Lounge prêt)", y.appName))
	}
	return nil
}

func (y *youtubeLoungeSession) postForm(ctx context.Context, endpoint string, form url.Values) ([]byte, int, error) {
	reqCtx, cancel := context.WithTimeout(ctx, 12*time.Second)
	defer cancel()
	req, err := http.NewRequestWithContext(reqCtx, http.MethodPost, endpoint, strings.NewReader(form.Encode()))
	if err != nil {
		return nil, 0, err
	}
	req.Header.Set("Content-Type", "application/x-www-form-urlencoded")
	req.Header.Set("Origin", "https://www.youtube.com")
	req.Header.Set("User-Agent", "Mozilla/5.0 (X11; Linux x86_64) Gnomecast/1.0")
	resp, err := y.client.Do(req)
	if err != nil {
		return nil, 0, err
	}
	defer resp.Body.Close()
	data, err := io.ReadAll(io.LimitReader(resp.Body, 256*1024))
	return data, resp.StatusCode, err
}

func (y *youtubeLoungeSession) generateScreenID(ctx context.Context) (string, error) {
	data, code, err := y.postForm(ctx, y.baseURL+"/api/lounge/pairing/generate_screen_id", url.Values{})
	if err != nil {
		return "", fmt.Errorf("generate_screen_id: %w", err)
	}
	if code < 200 || code >= 300 {
		return "", fmt.Errorf("generate_screen_id HTTP %d", code)
	}
	id := strings.TrimSpace(string(data))
	if id == "" {
		return "", errors.New("empty screen_id")
	}
	return id, nil
}

func (y *youtubeLoungeSession) fetchLoungeToken(ctx context.Context, screenID string) (string, error) {
	form := url.Values{"screen_ids": {screenID}}
	data, code, err := y.postForm(ctx, y.baseURL+"/api/lounge/pairing/get_lounge_token_batch", form)
	if err != nil {
		return "", fmt.Errorf("get_lounge_token_batch: %w", err)
	}
	if code < 200 || code >= 300 {
		return "", fmt.Errorf("get_lounge_token_batch HTTP %d", code)
	}
	var resp struct {
		Screens []struct {
			ScreenID    string `json:"screenId"`
			LoungeToken string `json:"loungeToken"`
		} `json:"screens"`
	}
	if err := json.Unmarshal(data, &resp); err != nil || len(resp.Screens) == 0 || resp.Screens[0].LoungeToken == "" {
		return "", errors.New("invalid lounge token response")
	}
	return resp.Screens[0].LoungeToken, nil
}

func (y *youtubeLoungeSession) registerPairingCode(ctx context.Context, screenID, token, pairingCode string) error {
	form := url.Values{
		"access_type":  {"permanent"},
		"app":          {"youtube-desktop"},
		"lounge_token": {token},
		"pairing_code": {pairingCode},
		"screen_id":    {screenID},
		"screen_name":  {y.parent.cfg.Name},
	}
	_, code, err := y.postForm(ctx, y.baseURL+"/api/lounge/pairing/register_pairing_code", form)
	if err != nil {
		return fmt.Errorf("register_pairing_code: %w", err)
	}
	if code < 200 || code >= 300 {
		return fmt.Errorf("register_pairing_code HTTP %d", code)
	}
	return nil
}

func (y *youtubeLoungeSession) bindQueryBase(token string) url.Values {
	return url.Values{
		"device":        {"LOUNGE_SCREEN"},
		"id":            {y.parent.uuid},
		"name":          {y.parent.cfg.Name},
		"app":           {"youtube-desktop"},
		"theme":         {"cl"},
		"capabilities":  {"dsp,mic,pas"},
		"mdx-version":   {"2"},
		"loungeIdToken": {token},
		"VER":           {"8"},
		"v":             {"2"},
		"CVER":          {"1"},
		"t":             {"1"},
	}
}

func (y *youtubeLoungeSession) runBindLoop(ctx context.Context) {
	defer func() {
		y.mu.Lock()
		y.loopStarted = false
		y.mu.Unlock()
	}()

	for ctx.Err() == nil {
		y.mu.Lock()
		token := y.loungeToken
		sid := y.sid
		gsid := y.gsessionID
		y.mu.Unlock()

		if token == "" {
			return
		}
		if sid == "" || gsid == "" {
			y.mu.Lock()
			y.lastAID = 0
			y.mu.Unlock()
			if err := y.openSession(ctx, token); err != nil {
				select {
				case <-ctx.Done():
					return
				case <-time.After(3 * time.Second):
					continue
				}
			}
		}

		started := time.Now()
		if err := y.pollChannel(ctx); err != nil {
			// Reset SID on hard errors so next iteration re-binds cleanly.
			y.mu.Lock()
			y.sid = ""
			y.gsessionID = ""
			y.mu.Unlock()
			select {
			case <-ctx.Done():
				return
			case <-time.After(2 * time.Second):
			}
		} else if time.Since(started) < 250*time.Millisecond {
			select {
			case <-ctx.Done():
				return
			case <-time.After(250 * time.Millisecond):
			}
		}
	}
}

func (y *youtubeLoungeSession) openSession(ctx context.Context, token string) error {
	y.mu.Lock()
	rid := y.rid
	y.rid++
	y.mu.Unlock()

	q := y.bindQueryBase(token)
	q.Set("RID", strconv.FormatInt(rid, 10))
	q.Set("zx", randomStreamID()[:8])
	endpoint := y.baseURL + "/api/lounge/bc/bind?" + q.Encode()

	data, code, err := y.postForm(ctx, endpoint, url.Values{"count": {"0"}})
	if err != nil {
		return err
	}
	if code < 200 || code >= 300 {
		return fmt.Errorf("bind open HTTP %d", code)
	}
	y.parseBCFrames(strings.NewReader(string(data)))
	y.mu.Lock()
	ok := y.sid != ""
	y.mu.Unlock()
	if !ok {
		return errors.New("bind open missing SID")
	}
	return nil
}

func (y *youtubeLoungeSession) pollChannel(ctx context.Context) error {
	y.mu.Lock()
	token := y.loungeToken
	sid := y.sid
	gsid := y.gsessionID
	aid := y.lastAID
	y.mu.Unlock()

	q := y.bindQueryBase(token)
	q.Set("RID", "rpc")
	q.Set("SID", sid)
	q.Set("gsessionid", gsid)
	q.Set("CI", "0")
	q.Set("AID", strconv.FormatInt(aid, 10))
	q.Set("TYPE", "xmlhttp")
	q.Set("zx", randomStreamID()[:8])

	pollCtx, cancel := context.WithTimeout(ctx, 90*time.Second)
	defer cancel()
	req, err := http.NewRequestWithContext(pollCtx, http.MethodGet, y.baseURL+"/api/lounge/bc/bind?"+q.Encode(), nil)
	if err != nil {
		return err
	}
	req.Header.Set("Origin", "https://www.youtube.com")
	req.Header.Set("User-Agent", "Mozilla/5.0 (X11; Linux x86_64) Gnomecast/1.0")
	resp, err := y.client.Do(req)
	if err != nil {
		return err
	}
	defer resp.Body.Close()
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return fmt.Errorf("bind poll HTTP %d", resp.StatusCode)
	}
	y.parseBCFrames(resp.Body)
	return nil
}

// parseBCFrames parses Google BrowserChannel length-prefixed JSON arrays:
//
//	<len>\n
//	[[aid, ["event", {...}]], ...]\n
func (y *youtubeLoungeSession) parseBCFrames(r io.Reader) {
	br := bufio.NewReader(r)
	for {
		line, err := br.ReadString('\n')
		if err != nil && len(line) == 0 {
			return
		}
		line = strings.TrimSpace(line)
		if line == "" {
			if err != nil {
				return
			}
			continue
		}
		// BrowserChannel frames start with a decimal byte length line.
		if n, perr := strconv.Atoi(line); perr == nil && n > 0 && n <= 2*1024*1024 {
			buf := make([]byte, n)
			if _, rerr := io.ReadFull(br, buf); rerr != nil {
				return
			}
			y.handleBCJSON(buf)
			continue
		}
		// Fallback: handle direct JSON array line.
		if strings.HasPrefix(line, "[") {
			y.handleBCJSON([]byte(line))
		}
		if err != nil {
			return
		}
	}
}

func (y *youtubeLoungeSession) handleBCJSON(raw []byte) {
	var outer [][]json.RawMessage
	if err := json.Unmarshal(raw, &outer); err != nil {
		return
	}
	for _, entry := range outer {
		if len(entry) < 2 {
			continue
		}
		var aid int64
		if err := json.Unmarshal(entry[0], &aid); err == nil && aid > 0 {
			y.mu.Lock()
			if aid <= y.lastAID {
				y.mu.Unlock()
				continue
			}
			y.lastAID = aid
			y.mu.Unlock()
		}
		var evt []json.RawMessage
		if err := json.Unmarshal(entry[1], &evt); err != nil || len(evt) == 0 {
			continue
		}
		var name string
		if err := json.Unmarshal(evt[0], &name); err != nil {
			continue
		}

		switch name {
		case "c":
			if len(evt) >= 2 {
				var sid string
				if json.Unmarshal(evt[1], &sid) == nil && sid != "" {
					y.mu.Lock()
					y.sid = sid
					y.mu.Unlock()
				}
			}
		case "S":
			if len(evt) >= 2 {
				var gsid string
				if json.Unmarshal(evt[1], &gsid) == nil && gsid != "" {
					y.mu.Lock()
					y.gsessionID = gsid
					y.mu.Unlock()
				}
			}
		case "setPlaylist", "addVideo":
			if len(evt) >= 2 {
				var args map[string]any
				if json.Unmarshal(evt[1], &args) == nil {
					vid, _ := args["videoId"].(string)
					if vid == "" {
						if vids, _ := args["videoIds"].(string); vids != "" {
							vid = strings.Split(vids, ",")[0]
						}
					}
					vid = strings.TrimSpace(vid)
					if vid != "" {
						y.mu.Lock()
						sender := y.senderIP
						y.mu.Unlock()
						y.activateVideo(vid, sender)
					}
				}
			}
		case "play":
			y.parent.controlStream(y.activeID(), "play", nil)
			y.sendLoungeState(1)
		case "pause":
			y.parent.controlStream(y.activeID(), "pause", nil)
			y.sendLoungeState(2)
		case "seekTo":
			if len(evt) >= 2 {
				var args map[string]any
				if json.Unmarshal(evt[1], &args) == nil {
					if ns, ok := args["newTime"].(string); ok {
						if sec, err := strconv.ParseFloat(ns, 64); err == nil {
							y.parent.controlStream(y.activeID(), "seek", sec)
						}
					} else if nf, ok := args["newTime"].(float64); ok {
						y.parent.controlStream(y.activeID(), "seek", nf)
					}
				}
			}
		case "stopVideo":
			y.mu.Lock()
			sid := y.streamID
			y.streamID = ""
			y.currentVid = ""
			y.mu.Unlock()
			if sid != "" {
				y.parent.clearIncomingStream(sid, "sender_stopped")
			}
			y.sendLoungeState(0)
		case "setVolume":
			if len(evt) >= 2 {
				var args map[string]any
				if json.Unmarshal(evt[1], &args) == nil {
					if vs, ok := args["volume"].(string); ok {
						if v, err := strconv.Atoi(vs); err == nil {
							y.parent.controlStream(y.activeID(), "volume", v)
						}
					} else if vf, ok := args["volume"].(float64); ok {
						y.parent.controlStream(y.activeID(), "volume", int(vf))
					}
				}
			}
		case "getNowPlaying":
			y.sendNowPlaying()
		}
	}
}

func (y *youtubeLoungeSession) activateVideo(videoID, senderIP string) {
	watchURL := "https://www.youtube.com/watch?v=" + videoID
	title := y.appName + " (" + videoID + ")"
	ctype := "video/mp4"
	if y.appName == "YouTubeMusic" {
		ctype = "audio/mp4"
	}

	stream := &incomingStream{
		ID:          randomStreamID(),
		Protocol:    "dial",
		Kind:        "url",
		Title:       title,
		Sender:      senderIP,
		SourceURL:   watchURL,
		ContentType: ctype,
		Live:        false,
		CreatedAt:   time.Now(),
	}

	y.mu.Lock()
	if !y.running || y.ctx == nil || y.ctx.Err() != nil {
		y.mu.Unlock()
		return
	}
	if y.currentVid == videoID && y.streamID != "" {
		y.mu.Unlock()
		y.sendNowPlaying()
		return
	}
	prevID := y.streamID
	y.streamID = stream.ID
	y.currentVid = videoID
	y.currentState = 1
	y.mu.Unlock()

	if prevID != "" {
		y.parent.clearIncomingStream(prevID, "replaced")
	}
	y.parent.emitLog("dial", fmt.Sprintf("%s vidéo reçue: %s", y.appName, videoID))
	y.parent.setIncomingStream(stream)
	if y.activeID() != stream.ID {
		y.parent.clearIncomingStream(stream.ID, "replaced")
		return
	}
	y.sendNowPlaying()
	y.sendLoungeState(1)
}

func (y *youtubeLoungeSession) sendLoungeCommand(sc string, extra map[string]string) {
	y.mu.Lock()
	token := y.loungeToken
	sid := y.sid
	gsid := y.gsessionID
	ctx := y.ctx
	rid := y.rid
	y.rid++
	y.mu.Unlock()

	if ctx == nil || token == "" || sid == "" || gsid == "" {
		return
	}
	q := y.bindQueryBase(token)
	q.Set("SID", sid)
	q.Set("gsessionid", gsid)
	q.Set("RID", strconv.FormatInt(rid, 10))
	q.Set("zx", randomStreamID()[:8])

	form := url.Values{
		"count":    {"1"},
		"ofs":      {"0"},
		"req0__sc": {sc},
	}
	for k, v := range extra {
		form.Set("req0_"+k, v)
	}
	go func() {
		_, _, _ = y.postForm(ctx, y.baseURL+"/api/lounge/bc/bind?"+q.Encode(), form)
	}()
}

func (y *youtubeLoungeSession) sendNowPlaying() {
	y.mu.Lock()
	vid := y.currentVid
	st := y.currentState
	y.mu.Unlock()
	if vid == "" {
		return
	}
	y.sendLoungeCommand("nowPlaying", map[string]string{
		"videoId":     vid,
		"currentTime": "0",
		"state":       strconv.Itoa(st),
	})
}

func (y *youtubeLoungeSession) sendLoungeState(state int) {
	y.mu.Lock()
	y.currentState = state
	y.mu.Unlock()
	y.sendLoungeCommand("onStateChange", map[string]string{
		"currentTime": "0",
		"state":       strconv.Itoa(state),
	})
}

func (y *youtubeLoungeSession) activeID() string { y.mu.Lock(); defer y.mu.Unlock(); return y.streamID }
