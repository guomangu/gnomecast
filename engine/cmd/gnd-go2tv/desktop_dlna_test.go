// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"context"
	"encoding/xml"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
	"time"
)

func TestDesktopDLNALiveTransport(t *testing.T) {
	const local = "127.0.0.1"
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()
	reader, writer := io.Pipe()
	defer reader.Close()
	defer writer.Close()
	media, closeHTTP, _, err := serveLive(ctx, local, local, reader, "")
	if err != nil {
		t.Fatal(err)
	}
	defer closeHTTP()
	var mu sync.Mutex
	var actions []string
	device := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/xml")
		if r.Method == "GET" && r.URL.Path == "/description.xml" {
			io.WriteString(w, `<root><device><deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType><serviceList><service><serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType><serviceId>urn:upnp-org:serviceId:AVTransport</serviceId><controlURL>/control</controlURL><eventSubURL>/event</eventSubURL></service></serviceList></device></root>`)
			return
		}
		if r.Method != "POST" || r.URL.Path != "/control" {
			http.NotFound(w, r)
			return
		}
		_, action, _ := strings.Cut(strings.Trim(r.Header.Get("SOAPAction"), "\""), "#")
		mu.Lock()
		actions = append(actions, action)
		mu.Unlock()
		switch action {
		case "SetAVTransportURI":
			var envelope struct {
				URI      string `xml:"Body>SetAVTransportURI>CurrentURI"`
				Metadata string `xml:"Body>SetAVTransportURI>CurrentURIMetaData"`
			}
			if err := xml.NewDecoder(r.Body).Decode(&envelope); err != nil {
				t.Error(err)
				return
			}
			if envelope.URI != media || !strings.Contains(envelope.Metadata, "video/mp2t") {
				t.Error("missing MPEG-TS URI or MIME")
			}
			for _, bad := range []string{"duration=", "DLNA.ORG_OP=01", "DLNA.ORG_OP=10", "DLNA.ORG_OP=11"} {
				if strings.Contains(envelope.Metadata, bad) {
					t.Errorf("invalid live metadata: %s", bad)
				}
			}
		case "GetTransportInfo":
			io.WriteString(w, `<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body><u:GetTransportInfoResponse xmlns:u="urn:schemas-upnp-org:service:AVTransport:1"><CurrentTransportState>PLAYING</CurrentTransportState><CurrentTransportStatus>OK</CurrentTransportStatus><CurrentSpeed>1</CurrentSpeed></u:GetTransportInfoResponse></s:Body></s:Envelope>`)
		case "Play", "Stop":
		default:
			t.Errorf("unexpected action %q", action)
		}
	}))
	defer device.Close()
	r := request{Route: route{Protocol: "dlna", Location: device.URL + "/description.xml"}}
	r.Source.Kind = "desktop"
	playing := make(chan struct{})
	result := make(chan error, 1)
	go func() { result <- playDLNA(ctx, r, local, local, media, "video/mp2t", playing, nil, closeHTTP) }()
	select {
	case <-playing:
	case err := <-result:
		t.Fatalf("stopped before playing: %v", err)
	case <-ctx.Done():
		t.Fatal(ctx.Err())
	}
	packet := make([]byte, 188)
	copy(packet, []byte{0x47, 0x1f, 0xff, 0x10})
	data := bytes.Repeat(packet, 256)
	go func() { _, _ = writer.Write(data) }()
	client := http.Client{Timeout: 2 * time.Second}
	resp, err := client.Get(media)
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != 200 || resp.ContentLength != -1 || resp.Header.Get("Accept-Ranges") != "none" {
		t.Fatal("invalid live HTTP response")
	}
	got := make([]byte, 188)
	if _, err = io.ReadFull(resp.Body, got); err != nil || !bytes.Equal(got, packet) {
		t.Fatal("missing synthetic TS packet", err)
	}
	cancel()
	select {
	case err := <-result:
		if err != nil {
			t.Fatal(err)
		}
	case <-time.After(4 * time.Second):
		t.Fatal("Stop timed out")
	}
	if res, e := client.Head(media); e == nil {
		res.Body.Close()
		t.Fatal("media URL still reachable")
	}
	mu.Lock()
	defer mu.Unlock()
	if len(actions) < 4 || actions[0] != "SetAVTransportURI" || actions[1] != "Play" || actions[2] != "GetTransportInfo" || actions[len(actions)-1] != "Stop" {
		t.Fatal(actions)
	}
}
