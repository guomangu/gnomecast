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
