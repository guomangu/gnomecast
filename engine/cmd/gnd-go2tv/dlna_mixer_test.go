// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"io"
	"net/http"
	"net/url"
	"strings"
	"testing"
)

type mixerRoundTrip struct {
	writes       int
	ignore       bool
	volume, mute string
}

func (r *mixerRoundTrip) RoundTrip(req *http.Request) (*http.Response, error) {
	action := strings.TrimSuffix(strings.TrimPrefix(req.Header.Get("SOAPAction"), `"`+renderingService+"#"), `"`)
	body, _ := io.ReadAll(req.Body)
	req.Body.Close()
	if !strings.Contains(string(body), "<InstanceID>0</InstanceID><Channel>Master</Channel>") {
		return nil, io.ErrUnexpectedEOF
	}
	var result string
	switch action {
	case "GetVolume":
		result = "<CurrentVolume>" + r.volume + "</CurrentVolume>"
	case "GetMute":
		result = "<CurrentMute>" + r.mute + "</CurrentMute>"
	case "SetVolume":
		r.writes++
		if !r.ignore && strings.Contains(string(body), "<DesiredVolume>73</DesiredVolume>") {
			r.volume = "73"
		}
	case "SetMute":
		r.writes++
		if !r.ignore && strings.Contains(string(body), "<DesiredMute>1</DesiredMute>") {
			r.mute = "1"
		}
	default:
		return nil, io.ErrUnexpectedEOF
	}
	data := "<Envelope><Body><" + action + "Response>" + result + "</" + action + "Response></Body></Envelope>"
	return &http.Response{StatusCode: http.StatusOK, Body: io.NopCloser(strings.NewReader(data))}, nil
}

func TestDLNAMixerOrigin(t *testing.T) {
	origin, _ := url.Parse("http://192.0.2.1:1234/description")
	for _, raw := range []string{"", "http://192.0.2.1/a", "http://192.0.2.2:1234/a", "http://user@192.0.2.1:1234/a", "http://192.0.2.1:1234/a#b", "https://192.0.2.1:1234/a"} {
		if renderingURL(origin, raw) != "" {
			t.Errorf("accepted %s", raw)
		}
	}
	if renderingURL(origin, "http://192.0.2.1:1234/control") == "" {
		t.Fatal("local service rejected")
	}
}

func TestDLNAMixerCommands(t *testing.T) {
	for _, tc := range []struct {
		name        string
		action      string
		first, last string
		writes      int
		ok, changed bool
	}{
		{"volume", "volume", "a", "a", 1, true, false},
		{"mute", "mute", "a", "a", 1, true, false},
		{"ignored", "volume", "a", "a", 1, false, false},
		{"foreign", "volume", "b", "b", 0, false, true},
		{"changed", "mute", "a", "b", 1, false, true},
		{"missing", "mute", "", "", 0, false, false},
		{"range", "volume", "a", "a", 0, false, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			r := &mixerRoundTrip{volume: "40", mute: "0", ignore: tc.name == "ignored"}
			tv := &controlRenderer{states: []string{"PLAYING", "PAUSED_PLAYBACK", "PAUSED_PLAYBACK"}, uris: []string{"a", tc.first, tc.last}}
			m := dlnaMixer{client: &http.Client{Transport: r}, endpoint: "http://192.0.2.1/control", tv: tv, uri: "a"}
			state, replaced := m.initial(t.Context())
			if replaced || r.writes != 0 || !state.CanVolume || !state.CanMute || state.Volume != 0.4 || state.Mute {
				t.Fatal("initial read")
			}
			cmd := fileCommand{Mixer: tc.action, Volume: .73, Mute: true, Pause: true}
			if tc.name == "range" {
				cmd.Volume = 1.01
			}
			_, ok, changed := m.apply(t.Context(), cmd)
			if ok != tc.ok || changed != tc.changed || r.writes != tc.writes {
				t.Fatalf("ok=%v changed=%v writes=%d", ok, changed, r.writes)
			}
		})
	}
}
