package main

import (
	"bytes"
	"context"
	"encoding/json"
	"strings"
	"testing"
)

func TestMessages(t *testing.T) {
	input := []string{
		`{"v":2,"id":"1","op":"hello"}`,
		`{"v":1,"id":"2","op":"status"}`,
		`{"v":1,"id":"3","op":"hello","future":true}`,
		`{"v":1,"id":"4","op":"stop"}`,
		`{"v":1,"id":"5","op":"cancel"}`,
		`{"v":1,"id":"6","op":"start","session":"s","generation":1,"source":{"kind":"file","path":"/tmp/x"},"route":{"protocol":"dlna","location":"http://192.0.2.1:80/x"}}`,
		`{"v":1,"id":"7","op":"discover","interface":"invalid/test"}`,
		`{"v":1,"id":"8","op":"pair_reply"}`,
		`{"v":1,"id":"9","op":"status"}`,
		strings.Repeat("x", maxLine+2),
	}
	var out bytes.Buffer
	if err := serveIPC(context.Background(), strings.NewReader(strings.Join(input, "\n")+"\n"), &out); err != nil {
		t.Fatal(err)
	}
	d := json.NewDecoder(&out)
	for i, want := range []string{"IPC_MISMATCH", "HELLO_REQUIRED", "", "", "", "UNSUPPORTED_ROUTE", "INTERFACE_UNAVAILABLE", "UNAVAILABLE", "", "INVALID_REQUEST"} {
		var got struct {
			OK           bool
			Error, State string
			Features     []string
		}
		if err := d.Decode(&got); err != nil {
			t.Fatal(err)
		}
		if got.Error != want || got.OK != (want == "") {
			t.Fatalf("reply %d: %+v", i, got)
		}
		if i == 2 && strings.Join(got.Features, ",") != "files,discover" {
			t.Fatal(got)
		}
		if i == 8 && got.State != "idle" {
			t.Fatal(got)
		}
	}
}

func TestEOFWithActiveRequest(t *testing.T) {
	const start = `{"v":1,"id":"1","op":"hello"}
{"v":1,"id":"2","op":"start","session":"s","generation":1,"route":{"protocol":"dlna","location":"http://127.0.0.1:1/x"},"source":{"kind":"file","path":"/nonexistent/gnd-fixture"}}
`
	var out bytes.Buffer
	if err := serveIPC(context.Background(), strings.NewReader(start), &out); err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(out.String(), `"state":"connecting"`) {
		t.Fatal(out.String())
	}
}
