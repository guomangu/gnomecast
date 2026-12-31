package main

import (
	"encoding/json"
	"strings"
	"testing"
)

func TestSourceFill(t *testing.T) {
	for _, tc := range []struct {
		source      string
		valid, fill bool
	}{
		{`{"kind":"desktop","node":42,"audio":false}`, true, false},
		{`{"kind":"desktop","node":42,"fill":true}`, true, true},
		{`{"kind":"desktop","node":42,"fill":false}`, true, false},
		{`{"kind":"file","path":"/clip"}`, true, false},
		{`{"kind":"file","path":"/clip","fill":false}`, false, false},
		{`{"kind":"file","path":"/clip","fill":true}`, false, false},
		{`{"kind":"desktop","node":42,"fill":null}`, false, false},
		{`{"kind":"desktop","node":42,"fill":"true"}`, false, false},
		{`{"kind":"desktop","node":42,"fill":1}`, false, false},
	} {
		line := `{"v":1,"id":"1","op":"start","source":` + tc.source + `}`
		var r request
		if err := json.Unmarshal([]byte(line), &r); (err == nil) != tc.valid || r.Source.Fill != tc.fill {
			t.Errorf("%s: unexpected parser result %v", tc.source, err)
		}
		commands := make(chan request, 1)
		readCommands(t.Context(), strings.NewReader(line+"\n"), commands)
		got := <-commands
		if (got.ID == "1") != tc.valid || got.Source.Fill != tc.fill {
			t.Errorf("%s: unexpected JSONL result", tc.source)
		}
		if tc.valid && got.Source.Kind == "desktop" && got.Source.Node != 42 {
			t.Fatal("lost portal node")
		}
	}
}

func TestSourceWindow(t *testing.T) {
	for _, tc := range []struct {
		source        string
		valid, window bool
	}{
		{`{"kind":"desktop","node":42,"fill":true}`, true, false},
		{`{"kind":"desktop","node":42,"window":true,"fill":false}`, true, true},
		{`{"kind":"desktop","node":42,"window":true,"fill":true}`, true, true},
		{`{"kind":"desktop","node":42,"window":false}`, true, false},
		{`{"kind":"file","path":"/clip","window":false}`, false, false},
		{`{"kind":"file","path":"/clip","window":true}`, false, false},
		{`{"kind":"pattern","window":true}`, false, false},
		{`{"kind":"desktop","node":42,"window":null}`, false, false},
		{`{"kind":"desktop","node":42,"window":"true"}`, false, false},
		{`{"kind":"desktop","node":42,"window":1}`, false, false},
	} {
		line := `{"v":1,"id":"1","op":"start","source":` + tc.source + `}`
		commands := make(chan request, 1)
		readCommands(t.Context(), strings.NewReader(line+"\n"), commands)
		got := <-commands
		if (got.ID == "1") != tc.valid || got.Source.Window != tc.window {
			t.Errorf("%s: unexpected JSONL window result", tc.source)
		}
	}
}

func TestSourceEconomy(t *testing.T) {
	for _, tc := range []struct {
		raw       string
		valid, on bool
	}{
		{`{"kind":"desktop","node":42}`, true, false},
		{`{"kind":"desktop","node":42,"economy":false}`, true, false},
		{`{"kind":"desktop","node":42,"economy":true,"audio":false,"fill":true,"window":true}`, true, true},
		{`{"kind":"desktop","node":42,"economy":null}`, false, false},
		{`{"kind":"desktop","node":42,"economy":1}`, false, false},
		{`{"kind":"desktop","node":42,"economy":"true"}`, false, false},
		{`{"kind":"file","path":"/clip","economy":false}`, false, false},
		{`{"kind":"file","path":"/clip","economy":true}`, false, false},
	} {
		var s sourceSpec
		err := json.Unmarshal([]byte(tc.raw), &s)
		if (err == nil) != tc.valid || s.Economy != tc.on {
			t.Errorf("unexpected decision for %s", tc.raw)
		}
		if tc.on && (!s.Window || !s.Fill || s.Audio == nil || *s.Audio || s.Node != 42) {
			t.Fatal("lost desktop options")
		}
	}
}

func TestDesktopSoftware(t *testing.T) {
	for _, tc := range []struct {
		src          string
		valid, force bool
	}{
		{`{"kind":"desktop","node":42}`, true, false},
		{`{"kind":"desktop","node":42,"software":false}`, true, false},
		{`{"kind":"desktop","node":42,"software":true,"audio":false,"economy":true}`, true, true},
		{`{"kind":"desktop","software":null}`, false, false},
		{`{"kind":"desktop","software":0}`, false, false},
		{`{"kind":"desktop","software":"true"}`, false, false},
		{`{"kind":"file","software":true}`, false, false},
		{`{"kind":"file","software":false}`, false, false},
	} {
		var s sourceSpec
		err := json.Unmarshal([]byte(tc.src), &s)
		if (err == nil) != tc.valid || s.Software != tc.force {
			t.Fatal(tc.src)
		}
		if s.Software && (!s.Economy || s.desktopAudio() || s.Node != 42) {
			t.Fatal("lost desktop options")
		}
	}
}
