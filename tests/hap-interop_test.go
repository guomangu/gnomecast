// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"context"
	"go2tv.app/go2tv/v3/airplay"
	"io"
	"net"
	"net/http"
	"testing"
	"time"
)

func TestAirPlaySenderInterop(t *testing.T) {
	ctx, cancel := context.WithTimeout(context.Background(), 12*time.Second)
	defer cancel()
	pin := make(chan string, 2)
	parent := &castReceiver{emit: func(m message) {
		if m["event"] == "airplay_pin" {
			pin <- m["pin"].(string)
		}
	}}
	a := newAirPlayReceiver(parent)
	start := func() net.Conn {
		cl, c := net.Pipe()
		cl.SetDeadline(time.Now().Add(4 * time.Second))
		mux := http.NewServeMux()
		a.registerRoutes(mux)
		srv := http.Server{ConnContext: a.bind, Handler: a.serve(mux)}
		go srv.Serve(newRTSPHTTPListener(&airPipe{c}))
		t.Cleanup(func() { cl.Close(); srv.Close() })
		return cl
	}
	first := start()
	creds, err := airplay.QASetup(ctx, first, pin)
	if err != nil {
		t.Fatal(err)
	}
	first.Close()
	for _, id := range []*airplay.Credentials{&creds, nil} {
		c := start()
		k, err := airplay.QAAuth(ctx, c, id)
		if err != nil {
			t.Fatal(err)
		}
		client, err := newHAPChannel(c, k, "Control", "Read", "Write")
		if err != nil {
			t.Fatal(err)
		}
		if _, err := io.WriteString(client, "GET /info RTSP/1.0\r\nCSeq: 8\r\n\r\n"); err != nil {
			t.Fatal(err)
		}
		line, err := bufio.NewReader(client).ReadString('\n')
		if line != "RTSP/1.0 200 OK\r\n" || err != nil {
			t.Fatalf("status %q: %v", line, err)
		}
		c.Close()
	}
}
