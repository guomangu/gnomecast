package main

import (
	"strings"
	"testing"
)

func TestDesktopAudioJSONL(t *testing.T) {
	for _, tc := range []struct {
		source         string
		valid, enabled bool
	}{
		{`{"kind":"desktop","node":42}`, true, true},
		{`{"kind":"desktop","node":42,"audio":true}`, true, true},
		{`{"kind":"desktop","node":42,"audio":false,"fill":true}`, true, false},
		{`{"kind":"desktop","node":42,"audio":null}`, false, false},
		{`{"kind":"desktop","node":42,"audio":"false"}`, false, false},
		{`{"kind":"desktop","node":42,"audio":0}`, false, false},
		{`{"kind":"desktop","node":42,"audio":{}}`, false, false},
		{`{"kind":"file","path":"/clip"}`, true, false},
		{`{"kind":"file","path":"/clip","audio":false}`, false, false},
		{`{"kind":"file","path":"/clip","audio":true}`, false, false},
		{`{"kind":"file","path":"/clip","audio":null}`, false, false},
	} {
		line := `{"v":1,"op":"start","id":"1","source":` + tc.source + "}\n"
		commands := make(chan request, 1)
		readCommands(t.Context(), strings.NewReader(line), commands)
		got := <-commands
		if (got.ID == "1") != tc.valid || got.Source.desktopAudio() != tc.enabled {
			t.Errorf("unexpected audio decision for %s", tc.source)
		}
	}
}
