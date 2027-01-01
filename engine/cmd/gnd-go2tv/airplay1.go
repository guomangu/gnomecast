// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"crypto/rand"
	"encoding/xml"
	"errors"
	"fmt"
	"io"
	"math"
	"net"
	"net/http"
	"net/netip"
	"net/url"
	"strconv"
	"strings"
	"time"
)

// Legacy video control is selected only by the advertised route. It never
// handles AirPlay 2 credentials or retries an authentication challenge.
var errLegacyControl = errors.New("AirPlay video control failed")

type legacyVideo struct {
	live                      bool
	progress                  *remoteProgress
	client                    *http.Client
	endpoint, id              string
	scrub, started, rateKnown bool
	previous                  float64
}

func (v *legacyVideo) call(ctx context.Context, method, path, body string) ([]byte, int, error) {
	req, err := http.NewRequestWithContext(ctx, method, v.endpoint+path, strings.NewReader(body))
	if err != nil {
		return nil, 0, errLegacyControl
	}
	req.Header.Set("X-Apple-Session-ID", v.id)
	req.Header.Set("User-Agent", "MediaControl/1.0")
	if body != "" {
		req.Header.Set("Content-Type", "text/parameters")
	}
	res, err := v.client.Do(req)
	if err != nil {
		if ctx.Err() != nil {
			return nil, 0, ctx.Err()
		}
		if v.live && path == "/play" {
			return nil, 0, liveCommandError(ctx, err)
		}
		return nil, 0, errLegacyControl
	}
	defer res.Body.Close()
	if id := res.Header.Get("X-Apple-Session-ID"); id != "" && !strings.EqualFold(id, v.id) {
		return nil, res.StatusCode, errReplaced
	}
	switch res.StatusCode {
	case 401, 403, 407, 470:
		return nil, res.StatusCode, errPair
	}
	if res.StatusCode < 200 || res.StatusCode >= 300 {
		return nil, res.StatusCode, errLegacyControl
	}
	const limit = 64 << 10
	data, err := io.ReadAll(io.LimitReader(res.Body, limit+1))
	if err != nil && v.live && path == "/play" {
		return nil, res.StatusCode, liveCommandError(ctx, err)
	}
	if err != nil || len(data) > limit {
		return nil, res.StatusCode, errLegacyControl
	}
	return data, res.StatusCode, nil
}

func legacyNumbers(data []byte, scrub bool) (map[string]float64, error) {
	values := map[string]float64{}
	add := func(key, value string) error {
		if key != "rate" && key != "duration" && key != "position" {
			return nil
		}
		n, err := strconv.ParseFloat(strings.TrimSpace(value), 64)
		if _, duplicate := values[key]; duplicate || err != nil || math.IsNaN(n) || math.IsInf(n, 0) || n < 0 {
			return errLegacyControl
		}
		values[key] = n
		return nil
	}
	if scrub {
		for _, line := range strings.Split(string(data), "\n") {
			k, v, ok := strings.Cut(line, ":")
			if ok && add(strings.TrimSpace(k), v) != nil {
				return nil, errLegacyControl
			}
		}
		if _, ok := values["position"]; !ok {
			return nil, errLegacyControl
		}
		return values, nil
	}
	// Only read root-level entries. Nested seekable ranges contain their own
	// position and duration, which do not describe the current playback.
	var plist struct {
		XMLName xml.Name `xml:"plist"`
		Dict    *struct {
			Items []struct {
				XMLName xml.Name
				Value   string `xml:",chardata"`
			} `xml:",any"`
		} `xml:"dict"`
	}
	if xml.Unmarshal(data, &plist) != nil || plist.Dict == nil || len(plist.Dict.Items)%2 != 0 {
		return nil, errLegacyControl
	}
	items := plist.Dict.Items
	for i := 0; i < len(items); i += 2 {
		if items[i].XMLName.Local != "key" || add(items[i].Value, items[i+1].Value) != nil {
			return nil, errLegacyControl
		}
	}
	return values, nil
}

func (v *legacyVideo) status(ctx context.Context) (string, string, error) {
	var data []byte
	var err error
	if !v.scrub {
		var code int
		data, code, err = v.call(ctx, http.MethodGet, "/playback-info", "")
		v.scrub = code == 404 || code == 405 || code == 501
	}
	if v.scrub {
		data, _, err = v.call(ctx, http.MethodGet, "/scrub", "")
	}
	if err != nil {
		return "", "", err
	}
	fields, err := legacyNumbers(data, v.scrub)
	if err != nil {
		return "", "", err
	}
	pos, hasPos := fields["position"]
	rate, hasRate := fields["rate"]
	v.rateKnown = hasRate && !v.scrub
	if v.progress != nil {
		position := pos
		if !hasPos {
			position = -1
		}
		v.progress.update(ctx, position, fields["duration"], fields["duration"], hasPos && v.rateKnown)
	}
	advancing := hasPos && v.previous >= 0 && pos > v.previous
	if hasPos {
		v.previous = pos
	}
	if v.started && len(fields) == 0 {
		return "", "", errUnconfirmedEnd
	}
	if v.started && fields["duration"] > 0 && pos >= fields["duration"] && rate == 0 {
		return "IDLE", "FINISHED", nil
	}
	if rate > 0 || (!hasRate && advancing) {
		v.started = true
		return "PLAYING", "", nil
	}
	if v.started && v.rateKnown && rate == 0 {
		return "PAUSED", "", nil
	}
	return "BUFFERING", "", nil
}

func playAirPlay1(ctx context.Context, r request, mediaURL string, playing chan<- struct{}, interval time.Duration) error {
	return playAirPlay1Accepted(ctx, r, mediaURL, playing, interval, nil)
}

func playAirPlay1Accepted(ctx context.Context, r request, mediaURL string, playing chan<- struct{}, interval time.Duration, accepted func() error) (result error) {
	rt := r.Route
	if rt.Protocol != "airplay" || !rt.AirPlay1 || rt.AudioOnly ||
		(r.Source.Kind == "desktop" && !rt.AirPlay1HLS) ||
		(r.Source.Kind != "file" && r.Source.Kind != "desktop") {
		return errRoute
	}
	dst, err := destination(rt)
	if err != nil {
		return err
	}
	local, err := sourceAddress(rt, dst)
	if err != nil {
		return err
	}
	u, err := url.Parse(mediaURL)
	if err != nil || u.Scheme != "http" || u.User != nil || u.Path == "" || u.RawQuery != "" || u.Fragment != "" || u.ForceQuery {
		return errRoute
	}
	src, err := netip.ParseAddrPort(u.Host)
	if err != nil || src.Port() == 0 || src.Addr().String() != local {
		return errRoute
	}
	dialer := net.Dialer{LocalAddr: &net.TCPAddr{IP: net.ParseIP(local)}, Timeout: 3 * time.Second}
	transport := &http.Transport{DialContext: dialer.DialContext, DisableCompression: true, MaxResponseHeaderBytes: 16384, IdleConnTimeout: 10 * time.Second}
	defer transport.CloseIdleConnections()
	var b [16]byte
	rand.Read(b[:])
	b[6] = b[6]&15 | 64
	b[8] = b[8]&63 | 128
	v := legacyVideo{live: r.Source.Kind == "desktop",
		endpoint: "http://" + dst.String(), previous: -1,
		id:     fmt.Sprintf("%x-%x-%x-%x-%x", b[:4], b[4:6], b[6:8], b[8:10], b[10:]),
		client: &http.Client{Transport: transport, Timeout: 5 * time.Second, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }},
	}
	body := "Content-Location: " + mediaURL + "\r\nStart-Position: 0.000000\r\n"
	if _, code, err := v.call(ctx, http.MethodPost, "/play", body); err != nil {
		if !v.live || errors.Is(err, errPair) || errors.Is(err, errPlayTimeout) {
			return err
		}
		if code == 408 || code == 504 {
			return errPlayTimeout
		}
		if code >= 300 {
			return errPlayRejected
		}
		return playCommandError(ctx, r, err)
	}
	markLiveAccepted(ctx)
	polling := false
	defer func() {
		if errors.Is(result, errReplaced) || polling && errors.Is(result, errPair) {
			return
		}
		stop, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer cancel()
		_, _, err := v.call(stop, http.MethodPost, "/stop", "")
		if err != nil {
			result = errors.Join(result, err)
		}
	}()
	if ctx.Err() != nil {
		return ctx.Err()
	}
	if accepted != nil {
		if err := accepted(); err != nil {
			return err
		}
	}
	polling = true
	if interval <= 0 {
		interval = time.Second
	}
	if r.Source.Kind != "file" {
		return monitorRemote(ctx, playing, v.status, interval)
	}
	if wantsProgress(ctx) {
		v.progress = &remoteProgress{seek: v.seek}
	}
	return monitorWithProgress(ctx, playing, v.status, interval, v.setPaused, v.progress, nil)
}

func (v *legacyVideo) seek(ctx context.Context, positionMS int64, paused bool) error {
	if !v.started || !v.rateKnown || positionMS < 0 || ctx.Err() != nil {
		return errNoControl
	}
	_, _, err := v.call(ctx, http.MethodPost, fmt.Sprintf("/scrub?position=%d.%03d", positionMS/1000, positionMS%1000), "")
	return err
}

func (v *legacyVideo) setPaused(ctx context.Context, pause bool) error {
	if !v.started || !v.rateKnown || ctx.Err() != nil {
		return errNoControl
	}
	rate := "1.000000"
	if pause {
		rate = "0.000000"
	}
	_, _, err := v.call(ctx, http.MethodPost, "/rate?value="+rate, "")
	return err
}
