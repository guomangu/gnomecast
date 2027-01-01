// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"bytes"
	"context"
	"crypto/tls"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
	"time"

	"howett.net/plist"
)

func startTestReceiver(t *testing.T) (*castReceiver, <-chan message) {
	t.Helper()
	events := make(chan message, 32)
	cfg := receiverConfig{
		Name:           "Gnomecast Test",
		Interface:      "lo",
		Port:           0,
		CastPort:       0,
		MiracastPort:   0,
		EnableAirPlay:  true,
		EnableCast:     true,
		EnableDLNA:     true,
		EnableMiracast: true,
	}
	srv, err := newCastReceiver(context.Background(), cfg, func(m message) {
		select {
		case events <- m:
		default:
		}
	})
	if err != nil {
		t.Fatalf("newCastReceiver: %v", err)
	}
	t.Cleanup(srv.Close)
	return srv, events
}

func waitEvent(t *testing.T, events <-chan message, kind string) message {
	t.Helper()
	deadline := time.After(5 * time.Second)
	for {
		select {
		case ev := <-events:
			if ev["event"] == kind {
				return ev
			}
		case <-deadline:
			t.Fatalf("timed out waiting for event %q", kind)
		}
	}
}

func TestReceiverAirPlay(t *testing.T) {
	srv, events := startTestReceiver(t)
	base := fmt.Sprintf("http://%s:%d", srv.ip, srv.httpPort)

	resp, err := http.Get(base + "/server-info")
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("/server-info failed: %v", err)
	}
	body, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	if !strings.Contains(string(body), "AppleTV3,2") {
		t.Fatalf("unexpected /server-info body: %s", body)
	}

	resp, err = http.Get(base + "/info")
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("/info failed: %v", err)
	}
	bplistBytes, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	var parsed map[string]any
	if _, err := plist.Unmarshal(bplistBytes, &parsed); err != nil || parsed["name"] != "Gnomecast Test" {
		t.Fatalf("invalid /info bplist: err=%v parsed=%v", err, parsed)
	}

	// Text /play
	playBody := "Content-Location: http://127.0.0.1:9999/demo.mp4\nStart-Position: 0.0\n"
	resp, err = http.Post(base+"/play", "text/parameters", strings.NewReader(playBody))
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("POST /play failed: %v", err)
	}
	resp.Body.Close()

	ev := waitEvent(t, events, "incoming_stream")
	if ev["protocol"] != "airplay" || ev["source_url"] != "http://127.0.0.1:9999/demo.mp4" {
		t.Fatalf("unexpected incoming_stream: %v", ev)
	}

	// Binary plist /play
	plistData, _ := plist.Marshal(map[string]any{
		"Content-Location": "http://127.0.0.1:9999/plist-video.m3u8",
		"Start-Position":   12.5,
	}, plist.BinaryFormat)
	resp, err = http.Post(base+"/play", "application/x-apple-binary-plist", bytes.NewReader(plistData))
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("POST /play plist failed: %v", err)
	}
	resp.Body.Close()
	ev = waitEvent(t, events, "incoming_stream")
	if ev["source_url"] != "http://127.0.0.1:9999/plist-video.m3u8" || ev["live"] != true {
		t.Fatalf("unexpected plist incoming_stream: %v", ev)
	}

	// PUT /photo
	req, _ := http.NewRequest(http.MethodPut, base+"/photo", bytes.NewReader([]byte{0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10}))
	resp, err = http.DefaultClient.Do(req)
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("PUT /photo failed: %v", err)
	}
	resp.Body.Close()
	ev = waitEvent(t, events, "incoming_stream")
	if ev["kind"] != "photo" {
		t.Fatalf("expected photo kind, got %v", ev)
	}

	// Stop
	resp, err = http.Post(base+"/stop", "", nil)
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("POST /stop failed: %v", err)
	}
	resp.Body.Close()
	waitEvent(t, events, "incoming_stopped")
}

func TestReceiverDLNA(t *testing.T) {
	srv, events := startTestReceiver(t)
	base := fmt.Sprintf("http://%s:%d", srv.ip, srv.httpPort)

	resp, err := http.Get(base + "/dlna/device.xml")
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("GET /dlna/device.xml failed: %v", err)
	}
	xmlData, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	if !strings.Contains(string(xmlData), "MediaRenderer:1") || !strings.Contains(string(xmlData), "Gnomecast Test") {
		t.Fatalf("unexpected device.xml: %s", xmlData)
	}

	soapCall := func(action, body string) string {
		req, _ := http.NewRequest(http.MethodPost, base+"/dlna/control/avtransport", strings.NewReader(body))
		req.Header.Set("SOAPAction", `"urn:schemas-upnp-org:service:AVTransport:1#`+action+`"`)
		req.Header.Set("Content-Type", "text/xml; charset=utf-8")
		r, err := http.DefaultClient.Do(req)
		if err != nil || r.StatusCode != 200 {
			t.Fatalf("SOAP %s failed: %v", action, err)
		}
		defer r.Body.Close()
		out, _ := io.ReadAll(r.Body)
		return string(out)
	}

	soapCall("SetAVTransportURI", `<Envelope><Body><SetAVTransportURI><CurrentURI>http://127.0.0.1:8080/movie.mp4</CurrentURI><CurrentURIMetaData></CurrentURIMetaData></SetAVTransportURI></Body></Envelope>`)
	soapCall("Play", `<Envelope><Body><Play><Speed>1</Speed></Play></Body></Envelope>`)

	ev := waitEvent(t, events, "incoming_stream")
	if ev["protocol"] != "dlna" || ev["source_url"] != "http://127.0.0.1:8080/movie.mp4" {
		t.Fatalf("unexpected DLNA incoming_stream: %v", ev)
	}
	info := soapCall("GetTransportInfo", `<Envelope><Body><GetTransportInfo/></Body></Envelope>`)
	if !strings.Contains(info, "<CurrentTransportState>PLAYING</CurrentTransportState>") {
		t.Fatalf("expected PLAYING state, got: %s", info)
	}
	soapCall("Stop", `<Envelope><Body><Stop/></Body></Envelope>`)
	waitEvent(t, events, "incoming_stopped")
}

func TestReceiverCastV2(t *testing.T) {
	srv, events := startTestReceiver(t)
	if srv.castPort <= 0 {
		t.Fatalf("cast receiver not listening")
	}
	conn, err := tls.Dial("tcp4", fmt.Sprintf("%s:%d", srv.ip, srv.castPort), &tls.Config{InsecureSkipVerify: true})
	if err != nil {
		t.Fatalf("TLS dial cast receiver: %v", err)
	}
	defer conn.Close()

	send := func(dst, ns string, payload any) {
		raw, _ := json.Marshal(payload)
		if err := writeCastFrame(conn, castWireMsg{
			SourceID:      "sender-0",
			DestinationID: dst,
			Namespace:     ns,
			PayloadUTF8:   string(raw),
		}); err != nil {
			t.Fatalf("writeCastFrame: %v", err)
		}
	}

	send("receiver-0", "urn:x-cast:com.google.cast.tp.connection", map[string]any{"type": "CONNECT"})
	send("receiver-0", "urn:x-cast:com.google.cast.tp.heartbeat", map[string]any{"type": "PING"})
	pong, err := readCastFrame(conn)
	if err != nil || !strings.Contains(pong.PayloadUTF8, "PONG") {
		t.Fatalf("expected PONG, got %v err=%v", pong, err)
	}

	send("receiver-0", "urn:x-cast:com.google.cast.receiver", map[string]any{"type": "GET_APP_AVAILABILITY", "appId": []string{"CC1AD845"}, "requestId": 1})
	availResp, err := readCastFrame(conn)
	if err != nil || !strings.Contains(availResp.PayloadUTF8, "APP_AVAILABLE") {
		t.Fatalf("expected APP_AVAILABLE, got %v err=%v", availResp, err)
	}

	send("receiver-0", "urn:x-cast:com.google.cast.receiver", map[string]any{"type": "LAUNCH", "appId": "CC1AD845", "requestId": 2})
	launchResp, err := readCastFrame(conn)
	if err != nil || !strings.Contains(launchResp.PayloadUTF8, "RECEIVER_STATUS") {
		t.Fatalf("expected RECEIVER_STATUS, got %v err=%v", launchResp, err)
	}

	send("gnomecast-session-1", "urn:x-cast:com.google.cast.media", map[string]any{
		"type":      "LOAD",
		"requestId": 2,
		"media": map[string]any{
			"contentId":   "http://127.0.0.1:8888/cast-clip.mp4",
			"contentType": "video/mp4",
			"metadata":    map[string]any{"title": "Cast Clip"},
		},
	})
	mediaResp, err := readCastFrame(conn)
	if err != nil || !strings.Contains(mediaResp.PayloadUTF8, "MEDIA_STATUS") {
		t.Fatalf("expected MEDIA_STATUS, got %v err=%v", mediaResp, err)
	}

	ev := waitEvent(t, events, "incoming_stream")
	if ev["protocol"] != "cast" || ev["title"] != "Cast Clip" || ev["source_url"] != "http://127.0.0.1:8888/cast-clip.mp4" {
		t.Fatalf("unexpected Cast incoming_stream: %v", ev)
	}
}

func TestReceiverMiracastRTSPAndRelayStream(t *testing.T) {
	srv, events := startTestReceiver(t)
	if srv.wfdPort <= 0 {
		t.Fatalf("miracast receiver not listening")
	}
	conn, err := net.DialTimeout("tcp4", fmt.Sprintf("%s:%d", srv.ip, srv.wfdPort), 2*time.Second)
	if err != nil {
		t.Fatalf("dial miracast RTSP: %v", err)
	}
	defer conn.Close()
	br := bufio.NewReader(conn)

	rtspReq := func(raw string) string {
		_, _ = io.WriteString(conn, raw)
		var out strings.Builder
		for {
			line, err := br.ReadString('\n')
			if err != nil {
				t.Fatalf("read RTSP response: %v", err)
			}
			out.WriteString(line)
			if line == "\r\n" {
				break
			}
		}
		return out.String()
	}

	opt := rtspReq("OPTIONS * RTSP/1.0\r\nCSeq: 1\r\n\r\n")
	if !strings.Contains(opt, "org.wfa.wfd1.0") {
		t.Fatalf("unexpected OPTIONS: %s", opt)
	}
	setup := rtspReq("SETUP rtsp://127.0.0.1/wfd1.0 RTSP/1.0\r\nCSeq: 2\r\nTransport: RTP/AVP/UDP;unicast;client_port=1028\r\n\r\n")
	var serverPort int
	for _, line := range strings.Split(setup, "\r\n") {
		if strings.HasPrefix(line, "Transport:") {
			if _, after, ok := strings.Cut(line, "server_port="); ok {
				pStr, _, _ := strings.Cut(after, "-")
				fmt.Sscanf(pStr, "%d", &serverPort)
			}
		}
	}
	if serverPort <= 0 {
		t.Fatalf("failed to parse server_port from SETUP: %s", setup)
	}
	_ = rtspReq("PLAY rtsp://127.0.0.1/wfd1.0 RTSP/1.0\r\nCSeq: 3\r\n\r\n")

	ev := waitEvent(t, events, "incoming_stream")
	if ev["protocol"] != "miracast" || ev["live"] != true {
		t.Fatalf("unexpected miracast event: %v", ev)
	}
	mediaURL, _ := ev["media_url"].(string)

	// Open HTTP relay reader and send an RTP-encapsulated 188-byte MPEG-TS packet via UDP.
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	req, _ := http.NewRequestWithContext(ctx, http.MethodGet, mediaURL, nil)
	resp, err := http.DefaultClient.Do(req)
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("GET relay live stream failed: %v", err)
	}
	defer resp.Body.Close()

	udp, err := net.DialUDP("udp4", nil, &net.UDPAddr{IP: net.ParseIP(srv.ip), Port: serverPort})
	if err != nil {
		t.Fatalf("dial UDP: %v", err)
	}
	defer udp.Close()

	tsPacket := make([]byte, 188)
	tsPacket[0] = 0x47
	tsPacket[1] = 0x40
	tsPacket[2] = 0x11
	rtpPacket := append([]byte{0x80, 0x21, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0, 1}, tsPacket...)
	go func() {
		time.Sleep(50 * time.Millisecond)
		_, _ = udp.Write(rtpPacket)
	}()

	got := make([]byte, 188)
	if _, err := io.ReadFull(resp.Body, got); err != nil {
		t.Fatalf("reading relayed TS packet: %v", err)
	}
	if !bytes.Equal(got, tsPacket) {
		t.Fatalf("relayed TS packet mismatch: got[0..3]=%x", got[:4])
	}
}

func TestReceiverWebAndEndToEndAirPlayToDLNARelay(t *testing.T) {
	// 1. Upstream media server (simulates iPhone video URL)
	videoPayload := bytes.Repeat([]byte("GNOMECAST-VIDEO-DATA-"), 64)
	upstream := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "video/mp4")
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write(videoPayload)
	}))
	defer upstream.Close()

	// 2. Mock target DLNA renderer (simulates target TV)
	var mu sync.Mutex
	var targetGotURI string
	var targetFetched []byte
	var targetPlaying bool
	var targetSrv *httptest.Server
	targetSrv = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/desc.xml":
			w.Header().Set("Content-Type", "text/xml")
			_, _ = io.WriteString(w, `<?xml version="1.0"?><root xmlns="urn:schemas-upnp-org:device-1-0"><device><deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType><friendlyName>Mock TV</friendlyName><serviceList><service><serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType><serviceId>urn:upnp-org:serviceId:AVTransport</serviceId><SCPDURL>/scpd.xml</SCPDURL><controlURL>/ctrl</controlURL><eventSubURL>/evt</eventSubURL></service></serviceList></device></root>`)
		case "/ctrl":
			action := soapActionName(r)
			raw, _ := io.ReadAll(r.Body)
			body := string(raw)
			switch action {
			case "SetAVTransportURI":
				uri := xmlTagValue(body, "CurrentURI")
				mu.Lock()
				targetGotURI = uri
				mu.Unlock()
				writeSOAPResponse(w, "urn:schemas-upnp-org:service:AVTransport:1", action, "")
			case "Play":
				mu.Lock()
				uri := targetGotURI
				targetPlaying = true
				mu.Unlock()
				if uri != "" {
					if resp, err := http.Get(uri); err == nil {
						data, _ := io.ReadAll(resp.Body)
						resp.Body.Close()
						mu.Lock()
						targetFetched = data
						mu.Unlock()
					}
				}
				writeSOAPResponse(w, "urn:schemas-upnp-org:service:AVTransport:1", action, "")
			case "GetTransportInfo":
				mu.Lock()
				st := "STOPPED"
				if targetPlaying {
					st = "PLAYING"
				}
				mu.Unlock()
				writeSOAPResponse(w, "urn:schemas-upnp-org:service:AVTransport:1", action, "<CurrentTransportState>"+st+"</CurrentTransportState><CurrentTransportStatus>OK</CurrentTransportStatus><CurrentSpeed>1</CurrentSpeed>")
			default:
				writeSOAPResponse(w, "urn:schemas-upnp-org:service:AVTransport:1", action, "")
			}
		}
	}))
	defer targetSrv.Close()

	// 3. Start Gnomecast Receiver
	srv, events := startTestReceiver(t)
	base := fmt.Sprintf("http://%s:%d", srv.ip, srv.httpPort)

	// Verify Web Companion home page
	resp, err := http.Get(base + "/")
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("GET / failed: %v", err)
	}
	homeHTML, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	if !strings.Contains(string(homeHTML), "Gnomecast Test") {
		t.Fatalf("web home missing receiver name")
	}

	// 4. iPhone casts video URL via AirPlay POST /play
	resp, err = http.Post(base+"/play", "text/parameters", strings.NewReader("Content-Location: "+upstream.URL+"/clip.mp4\nStart-Position: 0.0\n"))
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("AirPlay POST /play failed: %v", err)
	}
	resp.Body.Close()
	ev := waitEvent(t, events, "incoming_stream")
	streamID, _ := ev["stream_id"].(string)

	// 5. Start Relay to Mock DLNA TV
	targetRoute := route{
		Protocol:  "dlna",
		Device:    "mock-tv",
		Interface: "lo",
		Location:  targetSrv.URL + "/desc.xml",
		Name:      "Mock TV",
	}
	relayID, err := srv.startRelay("r1", targetRoute, streamID, "av", false, false)
	if err != nil || relayID != "r1" {
		t.Fatalf("startRelay failed: err=%v id=%s", err, relayID)
	}

	// Wait for relay_state == "relaying"
	deadline := time.After(5 * time.Second)
	for {
		select {
		case e := <-events:
			if e["event"] == "relay_state" && e["state"] == "relaying" {
				goto relayed
			}
			if e["event"] == "relay_state" && e["state"] == "error" {
				t.Fatalf("relay failed: %v", e)
			}
		case <-deadline:
			t.Fatalf("timed out waiting for relay_state=relaying")
		}
	}
relayed:
	mu.Lock()
	fetched := targetFetched
	mu.Unlock()
	if !bytes.Equal(fetched, videoPayload) {
		t.Fatalf("target DLNA TV did not receive exact relayed video bytes (got %d, want %d)", len(fetched), len(videoPayload))
	}
	srv.stopRelay("")
}

func TestReceiverDIALAndMultiStreamMultiTarget(t *testing.T) {
	payload := bytes.Repeat([]byte("MULTI-TARGET-CAST-"), 32)
	upstream := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "video/mp4")
		_, _ = w.Write(payload)
	}))
	defer upstream.Close()

	makeMockTV := func(name string) (*httptest.Server, *[]byte, *sync.Mutex) {
		var mu sync.Mutex
		var gotURI string
		var fetched []byte
		var playing bool
		s := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			if r.URL.Path == "/desc.xml" {
				w.Header().Set("Content-Type", "text/xml")
				_, _ = io.WriteString(w, `<?xml version="1.0"?><root xmlns="urn:schemas-upnp-org:device-1-0"><device><deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType><friendlyName>`+name+`</friendlyName><serviceList><service><serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType><serviceId>urn:upnp-org:serviceId:AVTransport</serviceId><SCPDURL>/scpd.xml</SCPDURL><controlURL>/ctrl</controlURL><eventSubURL>/evt</eventSubURL></service></serviceList></device></root>`)
				return
			}
			action := soapActionName(r)
			raw, _ := io.ReadAll(r.Body)
			body := string(raw)
			switch action {
			case "SetAVTransportURI":
				mu.Lock()
				gotURI = xmlTagValue(body, "CurrentURI")
				mu.Unlock()
				writeSOAPResponse(w, "urn:schemas-upnp-org:service:AVTransport:1", action, "")
			case "Play":
				mu.Lock()
				uri := gotURI
				playing = true
				mu.Unlock()
				if resp, err := http.Get(uri); err == nil {
					b, _ := io.ReadAll(resp.Body)
					resp.Body.Close()
					mu.Lock()
					fetched = b
					mu.Unlock()
				}
				writeSOAPResponse(w, "urn:schemas-upnp-org:service:AVTransport:1", action, "")
			case "GetTransportInfo":
				mu.Lock()
				st := "STOPPED"
				if playing {
					st = "PLAYING"
				}
				mu.Unlock()
				writeSOAPResponse(w, "urn:schemas-upnp-org:service:AVTransport:1", action, "<CurrentTransportState>"+st+"</CurrentTransportState><CurrentTransportStatus>OK</CurrentTransportStatus><CurrentSpeed>1</CurrentSpeed>")
			default:
				writeSOAPResponse(w, "urn:schemas-upnp-org:service:AVTransport:1", action, "")
			}
		}))
		return s, &fetched, &mu
	}

	tv1, data1, mu1 := makeMockTV("TV Salon")
	defer tv1.Close()
	tv2, data2, mu2 := makeMockTV("TV Chambre")
	defer tv2.Close()

	srv, events := startTestReceiver(t)
	base := fmt.Sprintf("http://%s:%d", srv.ip, srv.httpPort)

	// 1. Verify DIAL header + YouTube launch
	resp, err := http.Get(base + "/dlna/device.xml")
	if err != nil || !strings.HasSuffix(resp.Header.Get("Application-URL"), "/apps/") {
		t.Fatalf("missing Application-URL DIAL header: %q err=%v", resp.Header.Get("Application-URL"), err)
	}
	resp.Body.Close()

	resp, err = http.Post(base+"/apps/YouTube", "text/plain", strings.NewReader("v=dQw4w9WgXcQ"))
	if err != nil || resp.StatusCode != http.StatusCreated {
		t.Fatalf("POST /apps/YouTube failed: %v", err)
	}
	resp.Body.Close()
	evDial := waitEvent(t, events, "incoming_stream")
	if evDial["protocol"] != "dial" {
		t.Fatalf("expected dial stream, got %v", evDial)
	}

	// 2. Simultaneously receive a second stream via AirPlay without dropping DIAL!
	resp, err = http.Post(base+"/play", "text/parameters", strings.NewReader("Content-Location: "+upstream.URL+"/multi.mp4\nStart-Position: 0.0\n"))
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("AirPlay POST /play failed: %v", err)
	}
	resp.Body.Close()
	evAir := waitEvent(t, events, "incoming_stream")
	airID, _ := evAir["stream_id"].(string)

	if len(srv.listStreams()) != 2 {
		t.Fatalf("expected 2 concurrent incoming streams, got %d", len(srv.listStreams()))
	}

	// 3. Simultaneously relay the AirPlay stream to BOTH TV 1 and TV 2!
	_, err = srv.startRelay("rel-tv1", route{Protocol: "dlna", Device: "tv1", Interface: "lo", Location: tv1.URL + "/desc.xml", Name: "TV Salon"}, airID, "av", false, false)
	if err != nil {
		t.Fatalf("startRelay tv1: %v", err)
	}
	_, err = srv.startRelay("rel-tv2", route{Protocol: "dlna", Device: "tv2", Interface: "lo", Location: tv2.URL + "/desc.xml", Name: "TV Chambre"}, airID, "av", false, false)
	if err != nil {
		t.Fatalf("startRelay tv2: %v", err)
	}

	got1, got2 := false, false
	deadline := time.After(6 * time.Second)
	for !(got1 && got2) {
		select {
		case e := <-events:
			if e["event"] == "relay_state" && e["state"] == "relaying" {
				if e["relay_id"] == "rel-tv1" {
					got1 = true
				}
				if e["relay_id"] == "rel-tv2" {
					got2 = true
				}
			}
		case <-deadline:
			t.Fatalf("timed out waiting for both relays (got1=%v got2=%v)", got1, got2)
		}
	}

	mu1.Lock()
	ok1 := bytes.Equal(*data1, payload)
	mu1.Unlock()
	mu2.Lock()
	ok2 := bytes.Equal(*data2, payload)
	mu2.Unlock()
	if !ok1 || !ok2 {
		t.Fatalf("both TVs must receive exact payload (ok1=%v ok2=%v)", ok1, ok2)
	}
	srv.stopRelay("")
}

func TestReceiverIPCProtocol(t *testing.T) {
	inR, inW := io.Pipe()
	outR, outW := io.Pipe()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	done := make(chan error, 1)
	go func() {
		done <- serveReceiverIPC(ctx, inR, outW)
		outW.Close()
	}()

	scanner := bufio.NewScanner(outR)
	sendCmd := func(m map[string]any) {
		b, _ := json.Marshal(m)
		_, _ = inW.Write(append(b, '\n'))
	}
	readMsg := func() map[string]any {
		if !scanner.Scan() {
			t.Fatalf("unexpected EOF from receiver IPC")
		}
		var m map[string]any
		if err := json.Unmarshal(scanner.Bytes(), &m); err != nil {
			t.Fatalf("bad json: %v", err)
		}
		return m
	}

	sendCmd(map[string]any{"v": 1, "id": "1", "op": "hello"})
	r := readMsg()
	if r["ok"] != true {
		t.Fatalf("hello failed: %v", r)
	}

	sendCmd(map[string]any{"v": 1, "id": "2", "op": "start_receiver", "interface": "lo", "name": "IPC Test", "port": 0})
	r = readMsg()
	if r["ok"] != true || r["ip"] != "127.0.0.1" {
		t.Fatalf("start_receiver failed: %v", r)
	}
	ready := readMsg()
	if ready["event"] != "receiver_ready" {
		t.Fatalf("expected receiver_ready, got %v", ready)
	}

	sendCmd(map[string]any{"v": 1, "id": "3", "op": "stop_receiver"})
	r = readMsg()
	if r["ok"] != true {
		t.Fatalf("stop_receiver failed: %v", r)
	}

	inW.Close()
	if err := <-done; err != nil {
		t.Fatalf("serveReceiverIPC returned error: %v", err)
	}
}
