// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"bytes"
	"context"
	"crypto"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"strconv"
	"strings"
	"sync/atomic"
	"testing"
	"time"
	"unicode/utf16"

	"go2tv.app/go2tv/v3/castprotocol"
	"howett.net/plist"
)

func TestReceiverCastV2DeviceAuthAndContentUrl(t *testing.T) {
	srv, events := startTestReceiver(t)

	conn, err := tls.Dial("tcp4", fmt.Sprintf("%s:%d", srv.ip, srv.castPort), &tls.Config{InsecureSkipVerify: true})
	if err != nil {
		t.Fatalf("TLS dial Cast V2: %v", err)
	}
	defer conn.Close()

	// 1. Send binary AuthChallenge on urn:x-cast:com.google.cast.tp.deviceauth
	nonce := []byte("0123456789abcdef")
	var challenge []byte
	challenge = appendVarintField(challenge, 1, 1) // RSASSA_PKCS1v15
	challenge = appendBytesField(challenge, 2, nonce)
	challenge = appendVarintField(challenge, 3, 1) // SHA256
	authMsg := appendBytesField(nil, 1, challenge)

	if err := writeCastFrame(conn, castWireMsg{
		ProtocolVersion: 0,
		SourceID:        "sender-0",
		DestinationID:   "receiver-0",
		Namespace:       "urn:x-cast:com.google.cast.tp.deviceauth",
		PayloadType:     1,
		PayloadBinary:   authMsg,
	}); err != nil {
		t.Fatalf("write AuthChallenge: %v", err)
	}
	authReply, err := readCastFrame(conn)
	if err != nil {
		t.Fatalf("read AuthResponse: %v", err)
	}
	if authReply.PayloadType != 1 || len(authReply.PayloadBinary) == 0 {
		t.Fatalf("expected binary AuthResponse, got %+v", authReply)
	}
	// Verify RSA signature over nonce || certDER
	peerCert := conn.ConnectionState().PeerCertificates[0]
	pub, ok := peerCert.PublicKey.(*rsa.PublicKey)
	if !ok {
		t.Fatalf("expected RSA TLS cert for Cast V2, got %T", peerCert.PublicKey)
	}
	// Extract field 2 (AuthResponse) -> field 1 (signature) & field 2 (cert)
	var respSig, respCert []byte
	outer := authReply.PayloadBinary
	tag, n := binary.Uvarint(outer)
	if n <= 0 || tag>>3 != 2 {
		t.Fatalf("expected DeviceAuthMessage.response field 2")
	}
	l, ln := binary.Uvarint(outer[n:])
	inner := outer[n+ln : n+ln+int(l)]
	for i := 0; i < len(inner); {
		ft, fn := binary.Uvarint(inner[i:])
		i += fn
		field, wire := ft>>3, ft&7
		if wire == 0 {
			_, vn := binary.Uvarint(inner[i:])
			i += vn
		} else if wire == 2 {
			fl, fln := binary.Uvarint(inner[i:])
			i += fln
			if field == 1 {
				respSig = inner[i : i+int(fl)]
			} else if field == 2 {
				respCert = inner[i : i+int(fl)]
			}
			i += int(fl)
		}
	}
	if _, err := x509.ParseCertificate(respCert); err != nil {
		t.Fatalf("invalid client_auth_certificate: %v", err)
	}
	sum := sha256.Sum256(append(append([]byte(nil), nonce...), respCert...))
	if err := rsa.VerifyPKCS1v15(pub, crypto.SHA256, sum[:], respSig); err != nil {
		t.Fatalf("Cast V2 DeviceAuth RSA signature verification failed: %v", err)
	}

	// 2. LAUNCH with custom GND appId and verify echo
	sendJSON := func(dst, ns string, obj map[string]any) {
		raw, _ := json.Marshal(obj)
		if err := writeCastFrame(conn, castWireMsg{
			SourceID: "sender-0", DestinationID: dst, Namespace: ns, PayloadType: 0, PayloadUTF8: string(raw),
		}); err != nil {
			t.Fatalf("writeCastFrame: %v", err)
		}
	}
	sendJSON("receiver-0", "urn:x-cast:com.google.cast.tp.connection", map[string]any{"type": "CONNECT"})
	sendJSON("receiver-0", "urn:x-cast:com.google.cast.receiver", map[string]any{"type": "LAUNCH", "requestId": 1, "appId": "9C5B339D"})
	stMsg, err := readCastFrame(conn)
	if err != nil || !strings.Contains(stMsg.PayloadUTF8, `"appId":"9C5B339D"`) {
		t.Fatalf("expected custom appId echo in RECEIVER_STATUS, got %q err=%v", stMsg.PayloadUTF8, err)
	}
	var stObj struct {
		Status struct {
			Applications []struct {
				TransportID string `json:"transportId"`
			} `json:"applications"`
		} `json:"status"`
	}
	_ = json.Unmarshal([]byte(stMsg.PayloadUTF8), &stObj)
	tid := stObj.Status.Applications[0].TransportID

	// 3. LOAD using contentUrl (no contentId, exactly like GND CcCtrl!)
	sendJSON(tid, "urn:x-cast:com.google.cast.tp.connection", map[string]any{"type": "CONNECT"})
	sendJSON(tid, "urn:x-cast:com.google.cast.media", map[string]any{
		"type":      "LOAD",
		"requestId": 2,
		"media": map[string]any{
			"contentUrl":  "http://127.0.0.1:9999/live.mkv",
			"contentType": "video/x-matroska",
			"streamType":  "LIVE",
		},
	})
	mReply, err := readCastFrame(conn)
	if err != nil || !strings.Contains(mReply.PayloadUTF8, `"playerState":"PLAYING"`) {
		t.Fatalf("expected PLAYING MEDIA_STATUS, got %q err=%v", mReply.PayloadUTF8, err)
	}
	ev := waitEvent(t, events, "incoming_stream")
	if ev["source_url"] != "http://127.0.0.1:9999/live.mkv" {
		t.Fatalf("contentUrl not captured: %+v", ev)
	}

	// 4. CLOSE transportId must NOT kill TCP connection (sender can re-LAUNCH)
	sendJSON(tid, "urn:x-cast:com.google.cast.tp.connection", map[string]any{"type": "CLOSE"})
	_ = waitEvent(t, events, "incoming_stopped")
	sendJSON("receiver-0", "urn:x-cast:com.google.cast.receiver", map[string]any{"type": "GET_STATUS", "requestId": 3})
	st2, err := readCastFrame(conn)
	if err != nil || !strings.Contains(st2.PayloadUTF8, `"RECEIVER_STATUS"`) {
		t.Fatalf("TCP connection closed unexpectedly after app CLOSE: %v", err)
	}
}

func TestReceiverRealGo2TVCastClient(t *testing.T) {
	srv, events := startTestReceiver(t)

	client, err := castprotocol.NewCastClient(fmt.Sprintf("cast://%s:%d", srv.ip, srv.castPort))
	if err != nil {
		t.Fatalf("NewCastClient: %v", err)
	}
	defer client.ForceClose()

	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	if err := client.ConnectContext(ctx); err != nil {
		t.Fatalf("CastClient.ConnectContext: %v", err)
	}
	if err := client.LoadMediaContext(ctx, castprotocol.LoadRequest{
		MediaURL:    "http://127.0.0.1:8080/sample.mp4",
		ContentType: "video/mp4",
	}); err != nil {
		t.Fatalf("CastClient.LoadMediaContext: %v", err)
	}
	ev := waitEvent(t, events, "incoming_stream")
	if ev["protocol"] != "cast" || ev["source_url"] != "http://127.0.0.1:8080/sample.mp4" {
		t.Fatalf("unexpected stream from real CastClient: %+v", ev)
	}
	st, err := client.GetStatus()
	if err != nil || st == nil || st.PlayerState != "PLAYING" {
		t.Fatalf("CastClient.GetStatus failed: st=%+v err=%v", st, err)
	}
}

func TestReceiverAirPlayRTSPAndGo2TVClient(t *testing.T) {
	srv, events := startTestReceiver(t)

	// 1. Raw RTSP/1.0 GET /info over port httpPort (as iOS / macOS / Go2TV Probe sends!)
	conn, err := net.DialTimeout("tcp4", fmt.Sprintf("%s:%d", srv.ip, srv.httpPort), 3*time.Second)
	if err != nil {
		t.Fatalf("dial AirPlay RTSP: %v", err)
	}
	defer conn.Close()
	_, _ = io.WriteString(conn, "GET /info RTSP/1.0\r\nCSeq: 7\r\nUser-Agent: AirPlay/550.10\r\n\r\n")
	br := bufio.NewReader(conn)
	statusLine, err := br.ReadString('\n')
	if err != nil || !strings.HasPrefix(statusLine, "RTSP/1.0 200 OK") {
		t.Fatalf("expected RTSP/1.0 200 OK, got %q err=%v", statusLine, err)
	}
	hdrs := map[string]string{}
	clen := 0
	for {
		l, err := br.ReadString('\n')
		if err != nil {
			t.Fatalf("read RTSP header: %v", err)
		}
		l = strings.TrimSpace(l)
		if l == "" {
			break
		}
		if k, v, ok := strings.Cut(l, ":"); ok {
			kl := strings.ToLower(strings.TrimSpace(k))
			hdrs[kl] = strings.TrimSpace(v)
			if kl == "content-length" {
				clen, _ = strconv.Atoi(hdrs[kl])
			}
		}
	}
	if hdrs["cseq"] != "7" {
		t.Fatalf("expected echoed CSeq: 7, got %+v", hdrs)
	}
	body := make([]byte, clen)
	if _, err := io.ReadFull(br, body); err != nil {
		t.Fatalf("read /info body: %v", err)
	}
	var info map[string]any
	if _, err := plist.Unmarshal(body, &info); err != nil || info["deviceID"] == nil {
		t.Fatalf("invalid /info binary plist: %v", err)
	}

	// 2. Real Go2TV playAirPlay1 client against our receiver!
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	playing := make(chan struct{})
	errCh := make(chan error, 1)
	go func() {
		errCh <- playAirPlay1(ctx, request{
			Route: route{
				Protocol: "airplay",
				Device:   srv.deviceID,
				Location: fmt.Sprintf("%s:%d", srv.ip, srv.httpPort),
				AirPlay1: true,
			},
			Source: sourceSpec{Kind: "file"},
		}, fmt.Sprintf("http://127.0.0.1:%d/video.mp4", srv.httpPort), playing, 100*time.Millisecond)
	}()

	select {
	case <-playing:
	case err := <-errCh:
		t.Fatalf("playAirPlay1 failed early: %v", err)
	case <-time.After(4 * time.Second):
		t.Fatalf("timed out waiting for playAirPlay1 to confirm PLAYING")
	}
	ev := waitEvent(t, events, "incoming_stream")
	if ev["protocol"] != "airplay" {
		t.Fatalf("expected airplay incoming_stream, got %+v", ev)
	}
	cancel()
	<-errCh
}

func TestReceiverDLNASCPDAndGENAAndDIDLMIME(t *testing.T) {
	srv, events := startTestReceiver(t)
	base := fmt.Sprintf("http://%s:%d", srv.ip, srv.httpPort)

	// 1. Verify DMR-1.50 in device.xml and full SCPD argumentList + serviceStateTable
	for _, tc := range []struct {
		path string
		want string
	}{
		{"/dlna/device.xml", "DMR-1.50"},
		{"/dlna/avtransport.xml", "<argumentList>"},
		{"/dlna/avtransport.xml", "A_ARG_TYPE_InstanceID"},
		{"/dlna/rendering.xml", "DesiredVolume"},
		{"/dlna/connection.xml", "SinkProtocolInfo"},
	} {
		resp, err := http.Get(base + tc.path)
		if err != nil || resp.StatusCode != 200 {
			t.Fatalf("GET %s failed: %v", tc.path, err)
		}
		raw, _ := io.ReadAll(resp.Body)
		resp.Body.Close()
		if !strings.Contains(string(raw), tc.want) {
			t.Fatalf("%s missing %q", tc.path, tc.want)
		}
	}

	// 2. Verify GENA SUBSCRIBE sends initial NOTIFY with LastChange
	var gotNotify atomic.Bool
	cbSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		raw, _ := io.ReadAll(r.Body)
		if r.Method == "NOTIFY" && strings.Contains(string(raw), "LastChange") {
			gotNotify.Store(true)
		}
		w.WriteHeader(http.StatusOK)
	}))
	defer cbSrv.Close()

	subReq, _ := http.NewRequest("SUBSCRIBE", base+"/dlna/event/avtransport", nil)
	subReq.Header.Set("CALLBACK", "<"+cbSrv.URL+">")
	subReq.Header.Set("NT", "upnp:event")
	subResp, err := http.DefaultClient.Do(subReq)
	if err != nil || subResp.StatusCode != 200 || subResp.Header.Get("SID") == "" {
		t.Fatalf("GENA SUBSCRIBE failed: err=%v resp=%+v", err, subResp)
	}
	subResp.Body.Close()
	deadline := time.Now().Add(2 * time.Second)
	for !gotNotify.Load() && time.Now().Before(deadline) {
		time.Sleep(20 * time.Millisecond)
	}
	if !gotNotify.Load() {
		t.Fatalf("expected GENA initial NOTIFY callback")
	}

	// 3. Extensionless URL with DIDL-Lite audio/mpeg protocolInfo
	didl := `&lt;DIDL-Lite xmlns="urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/" xmlns:dc="http://purl.org/dc/elements/1.1/"&gt;&lt;item&gt;&lt;dc:title&gt;Track 01&lt;/dc:title&gt;&lt;res protocolInfo="http-get:*:audio/mpeg:*"&gt;http://127.0.0.1:8200/item/42&lt;/res&gt;&lt;/item&gt;&lt;/DIDL-Lite&gt;`
	soapSet := fmt.Sprintf(`<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body><u:SetAVTransportURI xmlns:u="urn:schemas-upnp-org:service:AVTransport:1"><InstanceID>0</InstanceID><CurrentURI>http://127.0.0.1:8200/item/42</CurrentURI><CurrentURIMetaData>%s</CurrentURIMetaData></u:SetAVTransportURI></s:Body></s:Envelope>`, didl)
	req, _ := http.NewRequest("POST", base+"/dlna/control/avtransport", strings.NewReader(soapSet))
	req.Header.Set("SOAPAction", `"urn:schemas-upnp-org:service:AVTransport:1#SetAVTransportURI"`)
	resp, err := http.DefaultClient.Do(req)
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("SetAVTransportURI failed: %v", err)
	}
	resp.Body.Close()

	req2, _ := http.NewRequest("POST", base+"/dlna/control/avtransport", strings.NewReader(`<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body><u:Play xmlns:u="urn:schemas-upnp-org:service:AVTransport:1"><InstanceID>0</InstanceID><Speed>1</Speed></u:Play></s:Body></s:Envelope>`))
	req2.Header.Set("SOAPAction", `"urn:schemas-upnp-org:service:AVTransport:1#Play"`)
	resp2, err := http.DefaultClient.Do(req2)
	if err != nil || resp2.StatusCode != 200 {
		t.Fatalf("Play failed: %v", err)
	}
	resp2.Body.Close()

	ev := waitEvent(t, events, "incoming_stream")
	if ev["content_type"] != "audio/mpeg" || ev["title"] != "Track 01" {
		t.Fatalf("DIDL MIME/title not extracted: %+v", ev)
	}
}

func TestReceiverYouTubeDIALLoungePairing(t *testing.T) {
	var registered atomic.Bool
	mockYT := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/api/lounge/pairing/generate_screen_id":
			_, _ = io.WriteString(w, "screen-test-42")
		case "/api/lounge/pairing/get_lounge_token_batch":
			_, _ = io.WriteString(w, `{"screens":[{"screenId":"screen-test-42","loungeToken":"tok-abc"}]}`)
		case "/api/lounge/pairing/register_pairing_code":
			_ = r.ParseForm()
			if r.FormValue("pairing_code") == "111122223333" && r.FormValue("screen_id") == "screen-test-42" {
				registered.Store(true)
			}
			w.WriteHeader(http.StatusOK)
		case "/api/lounge/bc/bind":
			if r.Method == http.MethodPost && r.URL.Query().Get("SID") == "" {
				frame := `[[0,["c","SID-99","",8]],[1,["S","GSID-77"]]]`
				_, _ = fmt.Fprintf(w, "%d\n%s", len(frame), frame)
				return
			}
			if r.Method == http.MethodGet {
				frame := `[[2,["setPlaylist",{"videoId":"dQw4w9WgXcQ","currentTime":"0"}]]]`
				_, _ = fmt.Fprintf(w, "%d\n%s", len(frame), frame)
				if f, ok := w.(http.Flusher); ok {
					f.Flush()
				}
				<-r.Context().Done()
				return
			}
			w.WriteHeader(http.StatusOK)
		default:
			http.NotFound(w, r)
		}
	}))
	defer mockYT.Close()

	srv, events := startTestReceiver(t)
	srv.dlnaSrv.loungeBaseURL = mockYT.URL
	base := fmt.Sprintf("http://%s:%d", srv.ip, srv.httpPort)

	resp, err := http.Post(base+"/apps/YouTube", "text/plain", strings.NewReader("pairingCode=1111-2222-3333&theme=cl"))
	if err != nil || resp.StatusCode != http.StatusCreated {
		t.Fatalf("POST /apps/YouTube pairing failed: err=%v resp=%+v", err, resp)
	}
	resp.Body.Close()

	if !registered.Load() {
		t.Fatalf("expected pairing code to be registered with YouTube Lounge")
	}

	ev := waitEvent(t, events, "incoming_stream")
	if ev["protocol"] != "dial" || ev["source_url"] != "https://www.youtube.com/watch?v=dQw4w9WgXcQ" {
		t.Fatalf("expected YouTube Lounge setPlaylist stream, got %+v", ev)
	}

	// Verify DIAL GET /apps/YouTube reports running + screenId additionalData
	getResp, err := http.Get(base + "/apps/YouTube")
	if err != nil {
		t.Fatalf("GET /apps/YouTube: %v", err)
	}
	raw, _ := io.ReadAll(getResp.Body)
	getResp.Body.Close()
	if !strings.Contains(string(raw), "<state>running</state>") || !strings.Contains(string(raw), "<screenId>screen-test-42</screenId>") {
		t.Fatalf("unexpected DIAL GET XML: %s", string(raw))
	}
	srv.Close()
}

func TestReceiverMiracastMICEFullWFDHandshake(t *testing.T) {
	srv, events := startTestReceiver(t)
	if srv.micePort == 0 {
		t.Fatalf("expected MS-MICE listener port > 0")
	}

	// 1. Spin up a mock WFD 1.0 RTSP Source (mirroring GNOME Network Displays wfd-client.c)
	srcLn, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen mock WFD source: %v", err)
	}
	defer srcLn.Close()
	srcPort := srcLn.Addr().(*net.TCPAddr).Port

	tsPacket := make([]byte, 188)
	tsPacket[0] = 0x47
	copy(tsPacket[1:], []byte("MICE-WFD-LIVE-TS"))
	var rtpPkt bytes.Buffer
	rtpPkt.Write([]byte{0x80, 0x21, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1})
	rtpPkt.Write(tsPacket)

	wfdDone := make(chan error, 1)
	go func() {
		conn, err := srcLn.Accept()
		if err != nil {
			wfdDone <- err
			return
		}
		defer conn.Close()
		br := bufio.NewReader(conn)
		readMsg := func() (string, string, error) {
			_ = conn.SetReadDeadline(time.Now().Add(5 * time.Second))
			first, err := br.ReadString('\n')
			if err != nil {
				return "", "", err
			}
			clen := 0
			for {
				l, err := br.ReadString('\n')
				if err != nil {
					return "", "", err
				}
				l = strings.TrimSpace(l)
				if l == "" {
					break
				}
				if k, v, ok := strings.Cut(l, ":"); ok && strings.EqualFold(strings.TrimSpace(k), "content-length") {
					clen, _ = strconv.Atoi(strings.TrimSpace(v))
				}
			}
			var body string
			if clen > 0 {
				b := make([]byte, clen)
				if _, err := io.ReadFull(br, b); err != nil {
					return "", "", err
				}
				body = string(b)
			}
			return strings.TrimSpace(first), body, nil
		}
		// M1: Source -> Sink OPTIONS
		_, _ = io.WriteString(conn, "OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nRequire: org.wfa.wfd1.0\r\n\r\n")
		if first, _, err := readMsg(); err != nil || !strings.Contains(first, "200 OK") {
			wfdDone <- fmt.Errorf("M1 failed: %q %v", first, err)
			return
		}
		// M2: Sink -> Source OPTIONS
		if first, _, err := readMsg(); err != nil || !strings.HasPrefix(first, "OPTIONS") {
			wfdDone <- fmt.Errorf("M2 failed: %q %v", first, err)
			return
		}
		_, _ = io.WriteString(conn, "RTSP/1.0 200 OK\r\nCSeq: 1\r\nPublic: org.wfa.wfd1.0, GET_PARAMETER, SET_PARAMETER, SETUP, PLAY, PAUSE, TEARDOWN\r\n\r\n")
		// M3: Source -> Sink GET_PARAMETER
		m3Body := "wfd_video_formats\r\nwfd_audio_codecs\r\nwfd_client_rtp_ports\r\n"
		_, _ = fmt.Fprintf(conn, "GET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 2\r\nContent-Type: text/parameters\r\nContent-Length: %d\r\n\r\n%s", len(m3Body), m3Body)
		_, m3Resp, err := readMsg()
		if err != nil || !strings.Contains(m3Resp, "wfd_client_rtp_ports:") {
			wfdDone <- fmt.Errorf("M3 failed: %q %v", m3Resp, err)
			return
		}
		var sinkRTPPort int
		for _, l := range strings.Split(m3Resp, "\n") {
			if strings.HasPrefix(strings.TrimSpace(l), "wfd_client_rtp_ports:") {
				fields := strings.Fields(l)
				if len(fields) >= 3 {
					sinkRTPPort, _ = strconv.Atoi(fields[2])
				}
			}
		}
		// M4: Source -> Sink SET_PARAMETER
		m4Body := fmt.Sprintf("wfd_presentation_URL: rtsp://127.0.0.1:%d/wfd1.0/streamid=0 none\r\n", srcPort)
		_, _ = fmt.Fprintf(conn, "SET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 3\r\nContent-Type: text/parameters\r\nContent-Length: %d\r\n\r\n%s", len(m4Body), m4Body)
		if _, _, err := readMsg(); err != nil {
			wfdDone <- fmt.Errorf("M4 failed: %v", err)
			return
		}
		// M5: Source -> Sink trigger SETUP
		m5Body := "wfd_trigger_method: SETUP\r\n"
		_, _ = fmt.Fprintf(conn, "SET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 4\r\nContent-Type: text/parameters\r\nContent-Length: %d\r\n\r\n%s", len(m5Body), m5Body)
		if _, _, err := readMsg(); err != nil {
			wfdDone <- fmt.Errorf("M5 failed: %v", err)
			return
		}
		// M6: Sink -> Source SETUP
		if first, _, err := readMsg(); err != nil || !strings.HasPrefix(first, "SETUP") {
			wfdDone <- fmt.Errorf("M6 failed: %q %v", first, err)
			return
		}
		_, _ = io.WriteString(conn, "RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: SESS42\r\nTransport: RTP/AVP/UDP;unicast;server_port=5000\r\n\r\n")
		// M7: Sink -> Source PLAY
		if first, _, err := readMsg(); err != nil || !strings.HasPrefix(first, "PLAY") {
			wfdDone <- fmt.Errorf("M7 failed: %q %v", first, err)
			return
		}
		_, _ = io.WriteString(conn, "RTSP/1.0 200 OK\r\nCSeq: 3\r\nSession: SESS42\r\n\r\n")

		// Stream RTP-encapsulated MPEG-TS packets to sinkRTPPort!
		uc, uerr := net.DialUDP("udp4", nil, &net.UDPAddr{IP: net.ParseIP("127.0.0.1"), Port: sinkRTPPort})
		if uerr != nil {
			wfdDone <- uerr
			return
		}
		defer uc.Close()
		for i := 0; i < 10; i++ {
			_, _ = uc.Write(rtpPkt.Bytes())
			time.Sleep(25 * time.Millisecond)
		}
		wfdDone <- nil
		time.Sleep(500 * time.Millisecond)
	}()

	// 2. Send binary MS-MICE SOURCE_READY to receiver's micePort!
	miceConn, err := net.DialTimeout("tcp4", fmt.Sprintf("%s:%d", srv.ip, srv.micePort), 3*time.Second)
	if err != nil {
		t.Fatalf("dial MICE port: %v", err)
	}
	defer miceConn.Close()
	nameU16 := utf16.Encode([]rune("FedoraLaptop"))
	var nameBytes bytes.Buffer
	for _, r := range nameU16 {
		_ = binary.Write(&nameBytes, binary.LittleEndian, r)
	}
	var miceMsg bytes.Buffer
	miceMsg.Write([]byte{0x00, 0x00, 0x01, 0x01}) // len placeholder, ver=1, cmd=SOURCE_READY
	miceMsg.WriteByte(0x00)                       // Friendly Name TLV
	_ = binary.Write(&miceMsg, binary.BigEndian, uint16(nameBytes.Len()))
	miceMsg.Write(nameBytes.Bytes())
	miceMsg.Write([]byte{0x02, 0x00, 0x02}) // RTSP Port TLV
	_ = binary.Write(&miceMsg, binary.BigEndian, uint16(srcPort))
	rawMice := miceMsg.Bytes()
	binary.BigEndian.PutUint16(rawMice[0:2], uint16(len(rawMice)))
	if _, err := miceConn.Write(rawMice); err != nil {
		t.Fatalf("write MICE SOURCE_READY: %v", err)
	}

	ev := waitEvent(t, events, "incoming_stream")
	if ev["protocol"] != "miracast" || !strings.Contains(ev["title"].(string), "FedoraLaptop") {
		t.Fatalf("expected Miracast MICE stream from FedoraLaptop, got %+v", ev)
	}
	mediaURL := ev["media_url"].(string)
	resp, err := http.Get(mediaURL)
	if err != nil {
		t.Fatalf("GET Miracast relay stream: %v", err)
	}
	defer resp.Body.Close()
	got := make([]byte, 188)
	if _, err := io.ReadFull(resp.Body, got); err != nil {
		t.Fatalf("read Miracast TS packet: %v", err)
	}
	if !bytes.Equal(got, tsPacket) {
		t.Fatalf("Miracast TS payload mismatch")
	}
	if err := <-wfdDone; err != nil {
		t.Fatalf("mock WFD source error: %v", err)
	}
}

func TestReceiverHLSPlaylistRewrite(t *testing.T) {
	upstream := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/vnd.apple.mpegurl")
		_, _ = io.WriteString(w, "#EXTM3U\n#EXT-X-VERSION:6\n#EXT-X-MAP:URI=\"init.mp4\"\n#EXTINF:2.0,\nseg001.ts\n")
	}))
	defer upstream.Close()

	srv, events := startTestReceiver(t)
	base := fmt.Sprintf("http://%s:%d", srv.ip, srv.httpPort)
	resp, err := http.Post(base+"/play", "text/parameters", strings.NewReader("Content-Location: "+upstream.URL+"/live/master.m3u8\nStart-Position: 0.0\n"))
	if err != nil || resp.StatusCode != 200 {
		t.Fatalf("AirPlay /play HLS: %v", err)
	}
	resp.Body.Close()
	ev := waitEvent(t, events, "incoming_stream")
	proxyURL := ev["media_url"].(string)

	m3uResp, err := http.Get(proxyURL)
	if err != nil || m3uResp.StatusCode != 200 {
		t.Fatalf("GET proxied HLS playlist: %v", err)
	}
	body, _ := io.ReadAll(m3uResp.Body)
	m3uResp.Body.Close()
	text := string(body)
	if !strings.Contains(text, upstream.URL+"/live/seg001.ts") || !strings.Contains(text, `URI="`+upstream.URL+`/live/init.mp4"`) {
		t.Fatalf("relative HLS URIs were not rewritten:\n%s", text)
	}
}
