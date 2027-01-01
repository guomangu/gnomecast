// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"encoding/json"
	"net"
	"testing"
	"time"
)

func TestReceiverCastVLCRetries(t *testing.T) {
	var started, stopped int
	r := &castReceiver{streams: make(map[string]*incomingStream), emit: func(m message) {
		switch m["event"] {
		case "incoming_stream":
			started++
		case "incoming_stopped":
			stopped++
		}
	}}
	client, server := net.Pipe()
	done := make(chan struct{})
	go func() {
		defer close(done)
		defer server.Close()
		(&castV2Receiver{parent: r}).serveConn(server)
	}()
	defer client.Close()
	if err := client.SetDeadline(time.Now().Add(5 * time.Second)); err != nil {
		t.Fatal(err)
	}
	requestID := 0
	session := 0
	send := func(command, url, state string) int {
		t.Helper()
		requestID++
		p := message{"type": command, "requestId": requestID}
		if command == "LOAD" {
			p["media"] = message{"contentId": url, "contentType": "video/x-matroska", "streamType": "BUFFERED"}
		} else {
			p["mediaSessionId"] = session
		}
		data, err := json.Marshal(p)
		if err != nil {
			t.Fatal(err)
		}
		if err := writeCastFrame(client, castWireMsg{SourceID: "sender-0", DestinationID: "app-1", Namespace: "urn:x-cast:com.google.cast.media", PayloadUTF8: string(data)}); err != nil {
			t.Fatal(err)
		}
		reply, err := readCastFrame(client)
		if err != nil {
			t.Fatal(err)
		}
		var response struct {
			Type      string
			RequestID int
			Status    []struct {
				MediaSessionID int
				PlayerState    string
			}
		}
		if err := json.Unmarshal([]byte(reply.PayloadUTF8), &response); err != nil {
			t.Fatal(err)
		}
		if response.Type != "MEDIA_STATUS" || response.RequestID != requestID {
			t.Fatalf("request %d: %s", requestID, reply.PayloadUTF8)
		}
		streams := r.listStreams()
		if command == "STOP" {
			if len(response.Status) != 0 || len(streams) != 0 {
				t.Fatalf("STOP retained media: %s", reply.PayloadUTF8)
			}
			return 0
		}
		if len(response.Status) != 1 || response.Status[0].PlayerState != state || response.Status[0].MediaSessionID <= 0 {
			t.Fatalf("%s: %s", command, reply.PayloadUTF8)
		}
		if len(streams) != 1 || streams[0].SourceURL != url || !streams[0].Live {
			t.Fatalf("%s: expected one live stream for %s", command, url)
		}
		return response.Status[0].MediaSessionID
	}
	const first = "http://127.0.0.1:8010/chromecast/123/456/stream"
	const next = "http://127.0.0.1:8010/chromecast/123/457/stream"
	session = send("LOAD", first, "PLAYING")
	original := r.getActiveStream()
	for i := 0; i < 7; i++ {
		if send("LOAD", first, "PLAYING") != session || r.getActiveStream() != original {
			t.Fatalf("retry %d replaced the session or stream", i+1)
		}
	}
	if send("PAUSE", first, "PAUSED") != session || send("LOAD", first, "PAUSED") != session || r.getActiveStream() != original {
		t.Fatal("retry replaced paused media")
	}
	second := send("LOAD", next, "PLAYING")
	replacement := r.getActiveStream()
	if second == session || replacement.ID == original.ID {
		t.Fatal("new URL reused old session")
	}
	session = second
	send("STOP", next, "")
	if send("LOAD", next, "PLAYING") == session || r.getActiveStream().ID == replacement.ID {
		t.Fatal("replay after STOP reused old session")
	}
	client.Close()
	select {
	case <-done:
	case <-time.After(2 * time.Second):
		t.Fatal("receiver did not exit on disconnect")
	}
	if len(r.listStreams()) != 0 || started != 3 || stopped != 3 {
		t.Fatalf("expected three complete stream lifetimes, got %d starts and %d stops", started, stopped)
	}
}
