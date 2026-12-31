// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"encoding/xml"
	"io"
	"math"
	"net/http"
	"net/url"
	"strconv"
	"strings"
	"time"
)

func renderingURL(origin *url.URL, raw string) string {
	u, err := url.Parse(raw)
	if err != nil || u.Scheme != "http" || u.Scheme != origin.Scheme || u.Host != origin.Host || u.User != nil || u.Fragment != "" || u.Opaque != "" {
		return ""
	}
	return u.String()
}

type dlnaMixer struct {
	client   *http.Client
	endpoint string
	tv       dlnaTransport
	uri      string
}

const renderingService = "urn:schemas-upnp-org:service:RenderingControl:1"

// The action and payload are exclusively constructed from local constants and integers.
func (m *dlnaMixer) call(ctx context.Context, action, payload string) (string, bool) {
	if m.endpoint == "" || ctx.Err() != nil {
		return "", false
	}
	body := `<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" s:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body><u:` + action + ` xmlns:u="` + renderingService + `"><InstanceID>0</InstanceID><Channel>Master</Channel>` + payload + `</u:` + action + `></s:Body></s:Envelope>`
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, m.endpoint, strings.NewReader(body))
	if err != nil {
		return "", false
	}
	req.Header.Set("Content-Type", `text/xml; charset="utf-8"`)
	req.Header.Set("SOAPAction", `"`+renderingService+"#"+action+`"`)
	resp, err := m.client.Do(req)
	if err != nil {
		return "", false
	}
	defer resp.Body.Close()
	const limit = 32768
	data, err := io.ReadAll(io.LimitReader(resp.Body, limit+1))
	if err != nil || len(data) > limit || resp.StatusCode != http.StatusOK {
		return "", false
	}
	var envelope struct {
		XMLName xml.Name `xml:"Envelope"`
		Body    struct {
			Replies []struct {
				XMLName xml.Name
				Volume  string `xml:"CurrentVolume"`
				Mute    string `xml:"CurrentMute"`
			} `xml:",any"`
		} `xml:"Body"`
	}
	if xml.Unmarshal(data, &envelope) != nil || len(envelope.Body.Replies) != 1 {
		return "", false
	}
	reply := envelope.Body.Replies[0]
	if reply.XMLName.Local != action+"Response" {
		return "", false
	}
	if action == "GetMute" {
		return strings.TrimSpace(reply.Mute), true
	}
	return strings.TrimSpace(reply.Volume), true
}

func (m *dlnaMixer) read(ctx context.Context) mixerState {
	state := mixerState{Volume: -1}
	if raw, ok := m.call(ctx, "GetVolume", ""); ok {
		if v, err := strconv.ParseUint(raw, 10, 8); err == nil && v <= 100 {
			state.Volume, state.CanVolume = float64(v)/100, true
		}
	}
	if raw, ok := m.call(ctx, "GetMute", ""); ok {
		switch strings.ToLower(raw) {
		case "true", "1":
			state.Mute, state.CanMute = true, true
		case "false", "0":
			state.CanMute = true
		}
	}
	return state
}

func (m *dlnaMixer) owns(ctx context.Context, paused bool) (ok, changed bool) {
	status, err := m.tv.GetTransportInfoContext(ctx)
	expected := "PLAYING"
	if paused {
		expected = "PAUSED_PLAYBACK"
	}
	if err != nil || len(status) == 0 || status[0] != expected || ctx.Err() != nil {
		return false, false
	}
	pos, err := m.tv.GetPositionInfoContext(ctx)
	if err != nil || pos.TrackURI == "" || ctx.Err() != nil {
		return false, false
	}
	return pos.TrackURI == m.uri, pos.TrackURI != m.uri
}

func (m *dlnaMixer) initial(parent context.Context) (mixerState, bool) {
	ctx, cancel := context.WithTimeout(parent, 1500*time.Millisecond)
	defer cancel()
	if m.endpoint == "" {
		return mixerState{Volume: -1}, false
	}
	if ok, changed := m.owns(ctx, false); !ok {
		return mixerState{Volume: -1}, changed
	}
	return m.read(ctx), false
}

func (m *dlnaMixer) apply(parent context.Context, cmd fileCommand) (mixerState, bool, bool) {
	ctx, cancel := context.WithTimeout(parent, 4*time.Second)
	defer cancel()
	unknown := mixerState{Volume: -1}
	if m.endpoint == "" || ctx.Err() != nil {
		return unknown, false, false
	}
	current := m.read(ctx)
	var action, payload string
	switch cmd.Mixer {
	case "volume":
		if !current.CanVolume || math.IsNaN(cmd.Volume) || cmd.Volume < 0 || cmd.Volume > 1 {
			return unknown, false, false
		}
		action = "SetVolume"
		payload = "<DesiredVolume>" + strconv.Itoa(int(math.Round(cmd.Volume*100))) + "</DesiredVolume>"
	case "mute":
		if !current.CanMute {
			return unknown, false, false
		}
		action = "SetMute"
		value := "0"
		if cmd.Mute {
			value = "1"
		}
		payload = "<DesiredMute>" + value + "</DesiredMute>"
	default:
		return unknown, false, false
	}
	if ok, changed := m.owns(ctx, cmd.Pause); !ok {
		return unknown, false, changed
	}
	if _, ok := m.call(ctx, action, payload); !ok {
		return unknown, false, false
	}
	result := m.read(ctx)
	if ok, changed := m.owns(ctx, cmd.Pause); !ok {
		return unknown, false, changed
	}
	if cmd.Mixer == "volume" {
		return result, result.CanVolume && math.Abs(result.Volume-cmd.Volume) <= 0.011, false
	}
	return result, result.CanMute && result.Mute == cmd.Mute, false
}
