// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"strings"
	"syscall"
	"testing"
)

func TestDesktopDescriptor(t *testing.T) {
	for _, kind := range []int{syscall.SOCK_STREAM, syscall.SOCK_DGRAM} {
		fds, err := syscall.Socketpair(syscall.AF_UNIX, kind|syscall.SOCK_CLOEXEC, 0)
		if err != nil {
			t.Fatal(err)
		}
		defer syscall.Close(fds[1])
		var out bytes.Buffer
		const frames = `{"v":1,"op":"hello","id":"1"}
{"v":1,"op":"discover","id":"2"}
{"v":1,"op":"start","id":"3","session":"s","generation":1,"source":{"kind":"file","path":"/tmp/a"},"route":{"protocol":"dlna","location":"http://127.0.0.1:1/d"}}
{"v":1,"op":"start","id":"4","session":"s","generation":1,"source":{"kind":"desktop","node":0},"route":{"protocol":"dlna","location":"http://127.0.0.1:1/d"}}
{"v":1,"op":"stop","id":"5"}
`
		err = serveDesktopIPC(t.Context(), strings.NewReader(frames), &out, fds[0])
		if _, e := syscall.Getpeername(fds[0]); !errors.Is(e, syscall.EBADF) {
			t.Fatalf("socket remained open %v", e)
		}
		if kind == syscall.SOCK_DGRAM {
			if !errors.Is(err, errCapture) || out.Len() != 0 {
				t.Fatal("accepted datagram portal")
			}
			continue
		}
		if err != nil {
			t.Fatal(err)
		}
		d := json.NewDecoder(&out)
		for i, want := range []string{"", "UNAVAILABLE", "UNSUPPORTED_ROUTE", "UNSUPPORTED_ROUTE", ""} {
			var got struct {
				Features []string
				Error    string
				OK       bool
			}
			if e := d.Decode(&got); e != nil || got.Error != want || got.OK != (want == "") {
				t.Fatal(i, got, e)
			}
			if i == 0 && strings.Join(got.Features, ",") != "desktop" {
				t.Fatal(got)
			}
		}
	}
}

func TestDesktopSource(t *testing.T) {
	r := request{Session: "s", Generation: 1, Route: route{Protocol: "airplay", Device: "unit", Interface: "lo", Location: "127.0.0.1:7000"}}
	r.Source.Kind = "desktop"
	r.Source.Node = 42
	if !validDesktop(r) || validStart(r) {
		t.Fatal("source isolation")
	}
	r.Route.AudioOnly = true
	if validDesktop(r) {
		t.Fatal("accepted speaker")
	}
	r.Route.AudioOnly = false
	r.Source.Node = ^uint32(0)
	if validDesktop(r) {
		t.Fatal("invalid node")
	}
	r.Source.Node = 42
	r.Source.Path = "/invalid"
	if validDesktop(r) {
		t.Fatal("ambiguous source")
	}
}

func TestLegacyDesktopRequiresAdvertisedHLS(t *testing.T) {
	r := request{Session: "s", Generation: 1, Route: route{Protocol: "airplay", Device: "test", Location: "127.0.0.1:7000", Interface: "lo", AirPlay1: true}}
	r.Source.Kind = "desktop"
	r.Source.Node = 42
	if validDesktop(r) {
		t.Fatal("accepted legacy route without HLS")
	}
	r.Route.AirPlay1HLS = true
	if !validDesktop(r) {
		t.Fatal("refused advertised HLS")
	}
	r.Route.AirPlay1 = false
	if validDesktop(r) {
		t.Fatal("accepted unclassified HLS")
	}
	r.Route.AirPlay1 = true
	r.Route.Protocol = "cast"
	if validDesktop(r) {
		t.Fatal("accepted mixed route")
	}
}
