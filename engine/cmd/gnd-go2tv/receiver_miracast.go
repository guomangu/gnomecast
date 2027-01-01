// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"encoding/binary"
	"fmt"
	"io"
	"net"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode/utf16"
)

type miracastReceiver struct {
	parent       *castReceiver
	listener     net.Listener // Direct RTSP ingest (default 7236)
	port         int
	miceListener net.Listener // MS-MICE signalling (default 7250)
	micePort     int
	stopOnce     sync.Once
}

func startMiracastReceiver(parent *castReceiver, requestedPort, requestedMICEPort int) (*miracastReceiver, error) {
	port := requestedPort
	if port == 0 {
		port = 7236
	}
	micePort := requestedMICEPort
	if micePort == 0 {
		micePort = 7250
	}
	bindIP := "0.0.0.0"
	if ip := net.ParseIP(parent.ip); ip != nil && ip.IsLoopback() {
		bindIP = parent.ip
	}

	ln, err := net.Listen("tcp4", net.JoinHostPort(bindIP, fmt.Sprintf("%d", port)))
	if err != nil {
		ln, err = net.Listen("tcp4", net.JoinHostPort(bindIP, "0"))
		if err != nil {
			return nil, err
		}
	}

	miceLn, miceErr := net.Listen("tcp4", net.JoinHostPort(bindIP, fmt.Sprintf("%d", micePort)))
	if miceErr != nil {
		miceLn, miceErr = net.Listen("tcp4", net.JoinHostPort(bindIP, "0"))
	}

	m := &miracastReceiver{
		parent:   parent,
		listener: ln,
		port:     ln.Addr().(*net.TCPAddr).Port,
	}
	if miceErr == nil && miceLn != nil {
		m.miceListener = miceLn
		m.micePort = miceLn.Addr().(*net.TCPAddr).Port
	}

	parent.wg.Add(1)
	go m.acceptLoop()
	if m.miceListener != nil {
		parent.wg.Add(1)
		go m.acceptMICELoop()
	}
	return m, nil
}

func (m *miracastReceiver) Close() {
	m.stopOnce.Do(func() {
		if m.listener != nil {
			_ = m.listener.Close()
		}
		if m.miceListener != nil {
			_ = m.miceListener.Close()
		}
	})
}

func (m *miracastReceiver) acceptLoop() {
	defer m.parent.wg.Done()
	for {
		conn, err := m.listener.Accept()
		if err != nil {
			return
		}
		m.parent.wg.Add(1)
		go func(nc net.Conn) {
			defer m.parent.wg.Done()
			defer nc.Close()
			m.serveRTSP(nc)
		}(conn)
	}
}

func (m *miracastReceiver) acceptMICELoop() {
	defer m.parent.wg.Done()
	for {
		conn, err := m.miceListener.Accept()
		if err != nil {
			return
		}
		m.parent.wg.Add(1)
		go func(nc net.Conn) {
			defer m.parent.wg.Done()
			defer nc.Close()
			m.serveMICE(nc)
		}(conn)
	}
}

// decodeMICEUTF16 decodes a MS-MICE friendly name TLV (UTF-16LE or UTF-16BE,
// with optional BOM) into a clean UTF-8 string.
func decodeMICEUTF16(b []byte) string {
	if len(b) < 2 {
		return ""
	}
	bigEndian := false
	if len(b) >= 2 && b[0] == 0xFE && b[1] == 0xFF {
		bigEndian = true
		b = b[2:]
	} else if len(b) >= 2 && b[0] == 0xFF && b[1] == 0xFE {
		b = b[2:]
	}
	u16 := make([]uint16, 0, len(b)/2)
	for i := 0; i+1 < len(b); i += 2 {
		var v uint16
		if bigEndian {
			v = binary.BigEndian.Uint16(b[i : i+2])
		} else {
			v = binary.LittleEndian.Uint16(b[i : i+2])
		}
		if v == 0 || v == 0xFEFF {
			continue
		}
		u16 = append(u16, v)
	}
	return strings.TrimSpace(string(utf16.Decode(u16)))
}

// parseMICESourceReady parses a binary MS-MICE SOURCE_READY message and returns
// the sender's friendly name and WFD RTSP port.
func parseMICESourceReady(msg []byte) (friendlyName string, rtspPort int, ok bool) {
	if len(msg) < 4 {
		return "", 0, false
	}
	cmd := msg[3]
	if cmd != 0x01 { // SOURCE_READY
		return "", 0, false
	}
	rtspPort = 7236
	off := 4
	for off+3 <= len(msg) {
		tlvType := msg[off]
		tlvLen := int(binary.BigEndian.Uint16(msg[off+1 : off+3]))
		off += 3
		if off+tlvLen > len(msg) {
			break
		}
		val := msg[off : off+tlvLen]
		off += tlvLen
		switch tlvType {
		case 0x00: // Friendly Name (UTF-16)
			if name := decodeMICEUTF16(val); name != "" {
				friendlyName = name
			}
		case 0x02: // RTSP Port (uint16 big-endian)
			if len(val) == 2 {
				p := int(binary.BigEndian.Uint16(val))
				if p > 0 {
					rtspPort = p
				}
			}
		}
	}
	return friendlyName, rtspPort, true
}

func (m *miracastReceiver) serveMICE(conn net.Conn) {
	senderIP, _, _ := net.SplitHostPort(conn.RemoteAddr().String())
	_ = conn.SetReadDeadline(time.Now().Add(15 * time.Second))

	var hdr [2]byte
	if _, err := io.ReadFull(conn, hdr[:]); err != nil {
		return
	}
	totalLen := int(binary.BigEndian.Uint16(hdr[:]))
	if totalLen < 4 || totalLen > 8192 {
		return
	}
	msg := make([]byte, totalLen)
	copy(msg[:2], hdr[:])
	if _, err := io.ReadFull(conn, msg[2:]); err != nil {
		return
	}

	name, rtspPort, ok := parseMICESourceReady(msg)
	if !ok {
		return
	}
	if name == "" {
		name = senderIP
	}
	m.parent.emitLog("miracast", fmt.Sprintf("Signalisation MS-MICE reçue de %s (%s:%d)", name, senderIP, rtspPort))
	m.runWFDSinkClient(senderIP, rtspPort, name)
}

// runWFDSinkClient connects back to a Miracast / MS-MICE source's WFD 1.0 RTSP
// server (e.g. Windows Project or GNOME Network Displays) and executes the
// standard M1-M7 + M16 WFD Sink negotiation to receive live MPEG-TS over RTP/UDP.
func (m *miracastReceiver) runWFDSinkClient(senderIP string, rtspPort int, senderName string) {
	addr := net.JoinHostPort(senderIP, strconv.Itoa(rtspPort))
	dialer := net.Dialer{Timeout: 8 * time.Second}
	conn, err := dialer.DialContext(m.parent.ctx, "tcp4", addr)
	if err != nil {
		m.parent.emitLog("miracast", fmt.Sprintf("Connexion RTSP WFD vers %s échouée: %v", addr, err))
		return
	}
	defer conn.Close()

	// Allocate local UDP RTP socket on 0.0.0.0 so the source can deliver packets.
	bindIP := net.IPv4zero
	if ip := net.ParseIP(m.parent.ip); ip != nil && ip.IsLoopback() {
		bindIP = ip
	}
	udpConn, err := net.ListenUDP("udp4", &net.UDPAddr{IP: bindIP, Port: 0})
	if err != nil {
		return
	}
	_ = udpConn.SetReadBuffer(2 << 20)
	rtpPort := udpConn.LocalAddr().(*net.UDPAddr).Port

	var stream *incomingStream
	var udpStop chan struct{}
	defer func() {
		if udpStop != nil {
			close(udpStop)
		}
		_ = udpConn.Close()
		if stream != nil {
			m.parent.clearIncomingStream(stream.ID, "disconnected")
		}
	}()

	reader := bufio.NewReader(conn)
	cseqOut := 1
	presentationURL := fmt.Sprintf("rtsp://%s:%d/wfd1.0/streamid=0", senderIP, rtspPort)
	sessionID := ""
	sentM2 := false

	writeRaw := func(s string) error {
		_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
		_, err := io.WriteString(conn, s)
		return err
	}

	readRTSPMsg := func() (firstLine string, headers map[string]string, body string, err error) {
		_ = conn.SetReadDeadline(time.Now().Add(45 * time.Second))
		for {
			firstLine, err = reader.ReadString('\n')
			if err != nil {
				return "", nil, "", err
			}
			firstLine = strings.TrimSpace(firstLine)
			if firstLine != "" {
				break
			}
		}
		headers = make(map[string]string)
		contentLen := 0
		for {
			line, lerr := reader.ReadString('\n')
			if lerr != nil {
				return "", nil, "", lerr
			}
			line = strings.TrimSpace(line)
			if line == "" {
				break
			}
			if k, v, ok := strings.Cut(line, ":"); ok {
				kl := strings.ToLower(strings.TrimSpace(k))
				vl := strings.TrimSpace(v)
				headers[kl] = vl
				if kl == "content-length" {
					contentLen, _ = strconv.Atoi(vl)
				}
			}
		}
		if contentLen > 0 && contentLen <= 65536 {
			buf := make([]byte, contentLen)
			if _, rerr := io.ReadFull(reader, buf); rerr != nil {
				return "", nil, "", rerr
			}
			body = string(buf)
		}
		return firstLine, headers, body, nil
	}

	sendResp := func(cseq, extra, body string) error {
		var sb strings.Builder
		sb.WriteString("RTSP/1.0 200 OK\r\n")
		if cseq != "" {
			sb.WriteString("CSeq: " + cseq + "\r\n")
		}
		if extra != "" {
			sb.WriteString(extra)
		}
		if body != "" {
			sb.WriteString(fmt.Sprintf("Content-Type: text/parameters\r\nContent-Length: %d\r\n\r\n%s", len(body), body))
		} else {
			sb.WriteString("\r\n")
		}
		return writeRaw(sb.String())
	}

	sendReq := func(method, uri, extra string) error {
		var sb strings.Builder
		sb.WriteString(fmt.Sprintf("%s %s RTSP/1.0\r\nCSeq: %d\r\n", method, uri, cseqOut))
		cseqOut++
		if extra != "" {
			sb.WriteString(extra)
		}
		sb.WriteString("\r\n")
		return writeRaw(sb.String())
	}

	startUDPStream := func() {
		if stream != nil {
			return
		}
		hub := newLiveBroadcaster()
		stream = &incomingStream{
			ID:          randomStreamID(),
			Protocol:    "miracast",
			Kind:        "live",
			Title:       "Miracast (" + senderName + ")",
			Sender:      senderIP,
			ContentType: "video/mp2t",
			Live:        true,
			CreatedAt:   time.Now(),
			liveHub:     hub,
		}
		m.parent.emitLog("miracast", fmt.Sprintf("Flux Miracast WFD actif depuis %s (UDP :%d)", senderName, rtpPort))
		m.parent.setIncomingStream(stream)
		udpStop = make(chan struct{})
		go readMiracastUDP(udpConn, hub, udpStop, net.ParseIP(senderIP))
	}

	for {
		firstLine, headers, body, err := readRTSPMsg()
		if err != nil {
			return
		}
		if strings.HasPrefix(firstLine, "RTSP/") {
			// Response to our M2 / M6 / M7 request.
			if sess := headers["session"]; sess != "" {
				sessionID, _, _ = strings.Cut(sess, ";")
				sessionID = strings.TrimSpace(sessionID)
			}
			continue
		}
		parts := strings.SplitN(firstLine, " ", 3)
		if len(parts) < 2 {
			continue
		}
		method := strings.ToUpper(parts[0])
		cseq := headers["cseq"]

		switch method {
		case "OPTIONS":
			// M1 from Source -> reply OK and send M2 (OPTIONS * Require: org.wfa.wfd1.0)
			if err := sendResp(cseq, "Public: org.wfa.wfd1.0, GET_PARAMETER, SET_PARAMETER\r\n", ""); err != nil {
				return
			}
			if !sentM2 {
				sentM2 = true
				if err := sendReq("OPTIONS", "*", "Require: org.wfa.wfd1.0\r\n"); err != nil {
					return
				}
			}

		case "GET_PARAMETER":
			// M3 capability query or M16 keep-alive
			var resp strings.Builder
			if strings.Contains(body, "wfd_video_formats") {
				resp.WriteString("wfd_video_formats: 00 00 02 04 0001DEFF 053C7FFF 00000FFF 00 0000 0000 00 none none\r\n")
			}
			if strings.Contains(body, "wfd_audio_codecs") {
				resp.WriteString("wfd_audio_codecs: AAC 00000001 00, LPCM 00000003 00\r\n")
			}
			if strings.Contains(body, "wfd_client_rtp_ports") {
				resp.WriteString(fmt.Sprintf("wfd_client_rtp_ports: RTP/AVP/UDP;unicast %d 0 mode=play\r\n", rtpPort))
			}
			if strings.Contains(body, "wfd_content_protection") {
				resp.WriteString("wfd_content_protection: none\r\n")
			}
			if strings.Contains(body, "wfd_coupled_sink") {
				resp.WriteString("wfd_coupled_sink: 00 none\r\n")
			}
			if strings.Contains(body, "wfd_uibc_capability") {
				resp.WriteString("wfd_uibc_capability: none\r\n")
			}
			if strings.Contains(body, "wfd_standby_resume_capability") {
				resp.WriteString("wfd_standby_resume_capability: none\r\n")
			}
			if err := sendResp(cseq, "", resp.String()); err != nil {
				return
			}

		case "SET_PARAMETER":
			// M4 (presentation URL + params) or M5 (wfd_trigger_method: SETUP/TEARDOWN/PAUSE/PLAY)
			var trigger string
			for _, line := range strings.Split(body, "\n") {
				line = strings.TrimSpace(line)
				if k, v, ok := strings.Cut(line, ":"); ok {
					kl := strings.ToLower(strings.TrimSpace(k))
					vl := strings.TrimSpace(v)
					if kl == "wfd_presentation_url" {
						fields := strings.Fields(vl)
						if len(fields) > 0 && strings.HasPrefix(fields[0], "rtsp://") {
							presentationURL = fields[0]
						}
					} else if kl == "wfd_trigger_method" {
						trigger = strings.ToUpper(vl)
					}
				}
			}
			if err := sendResp(cseq, "", ""); err != nil {
				return
			}
			switch trigger {
			case "SETUP":
				// Send M6 SETUP
				tr := fmt.Sprintf("Transport: RTP/AVP/UDP;unicast;client_port=%d\r\n", rtpPort)
				if err := sendReq("SETUP", presentationURL, tr); err != nil {
					return
				}
				// Read M6 response to extract Session ID
				_, shdrs, _, rerr := readRTSPMsg()
				if rerr != nil {
					return
				}
				if sess := shdrs["session"]; sess != "" {
					sessionID, _, _ = strings.Cut(sess, ";")
					sessionID = strings.TrimSpace(sessionID)
				}
				// Start UDP stream reader before sending M7 PLAY
				startUDPStream()
				// Send M7 PLAY
				playExtra := ""
				if sessionID != "" {
					playExtra = "Session: " + sessionID + "\r\n"
				}
				if err := sendReq("PLAY", presentationURL, playExtra); err != nil {
					return
				}
			case "TEARDOWN":
				return
			case "PAUSE":
				if stream != nil {
					m.parent.controlStream(stream.ID, "pause", nil)
				}
			case "PLAY":
				if stream != nil {
					m.parent.controlStream(stream.ID, "play", nil)
				}
			}

		case "TEARDOWN":
			_ = sendResp(cseq, "", "")
			return

		default:
			_ = sendResp(cseq, "", "")
		}
	}
}

func (m *miracastReceiver) serveRTSP(conn net.Conn) {
	senderIP, _, _ := net.SplitHostPort(conn.RemoteAddr().String())
	reader := bufio.NewReader(conn)
	sessionID := randomStreamID()

	var udpConn *net.UDPConn
	var stream *incomingStream
	var udpStop chan struct{}
	closeUDP := func() {
		if udpStop != nil {
			close(udpStop)
			udpStop = nil
		}
		if udpConn != nil {
			_ = udpConn.Close()
			udpConn = nil
		}
		if stream != nil {
			m.parent.clearIncomingStream(stream.ID, "disconnected")
			stream = nil
		}
	}
	defer closeUDP()

	writeResp := func(cseq, extraHeaders, body string) error {
		var sb strings.Builder
		sb.WriteString("RTSP/1.0 200 OK\r\n")
		if cseq != "" {
			sb.WriteString("CSeq: " + cseq + "\r\n")
		}
		sb.WriteString("Date: " + time.Now().UTC().Format(time.RFC1123) + "\r\n")
		if extraHeaders != "" {
			sb.WriteString(extraHeaders)
		}
		if body != "" {
			sb.WriteString(fmt.Sprintf("Content-Type: text/parameters\r\nContent-Length: %d\r\n\r\n%s", len(body), body))
		} else {
			sb.WriteString("\r\n")
		}
		_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
		_, err := io.WriteString(conn, sb.String())
		return err
	}

	for {
		_ = conn.SetReadDeadline(time.Now().Add(60 * time.Second))
		reqLine, err := reader.ReadString('\n')
		if err != nil {
			return
		}
		reqLine = strings.TrimSpace(reqLine)
		if reqLine == "" {
			continue
		}
		parts := strings.SplitN(reqLine, " ", 3)
		if len(parts) < 2 {
			continue
		}
		method := strings.ToUpper(parts[0])
		headers := make(map[string]string)
		contentLen := 0
		for {
			line, err := reader.ReadString('\n')
			if err != nil {
				return
			}
			line = strings.TrimSpace(line)
			if line == "" {
				break
			}
			if k, v, ok := strings.Cut(line, ":"); ok {
				kl := strings.ToLower(strings.TrimSpace(k))
				vl := strings.TrimSpace(v)
				headers[kl] = vl
				if kl == "content-length" {
					contentLen, _ = strconv.Atoi(vl)
				}
			}
		}
		var body []byte
		if contentLen > 0 && contentLen <= 65536 {
			body = make([]byte, contentLen)
			if _, err := io.ReadFull(reader, body); err != nil {
				return
			}
		}
		cseq := headers["cseq"]

		switch method {
		case "OPTIONS":
			_ = writeResp(cseq, "Public: org.wfa.wfd1.0, GET_PARAMETER, SET_PARAMETER, SETUP, PLAY, PAUSE, TEARDOWN, ANNOUNCE, RECORD\r\n", "")

		case "GET_PARAMETER":
			reqBody := string(body)
			var resp strings.Builder
			if strings.Contains(reqBody, "wfd_video_formats") || strings.TrimSpace(reqBody) == "" {
				resp.WriteString("wfd_video_formats: 00 00 02 04 0001DEFF 053C7FFF 00000FFF 00 0000 0000 00 none none\r\n")
			}
			if strings.Contains(reqBody, "wfd_audio_codecs") {
				resp.WriteString("wfd_audio_codecs: AAC 00000001 00, LPCM 00000003 00\r\n")
			}
			if strings.Contains(reqBody, "wfd_client_rtp_ports") {
				rtpPort := 1028
				if udpConn != nil {
					rtpPort = udpConn.LocalAddr().(*net.UDPAddr).Port
				}
				resp.WriteString(fmt.Sprintf("wfd_client_rtp_ports: RTP/AVP/UDP;unicast %d 0 mode=play\r\n", rtpPort))
			}
			if strings.Contains(reqBody, "wfd_content_protection") {
				resp.WriteString("wfd_content_protection: none\r\n")
			}
			if strings.Contains(reqBody, "wfd_coupled_sink") {
				resp.WriteString("wfd_coupled_sink: 00 none\r\n")
			}
			if strings.Contains(reqBody, "wfd_uibc_capability") {
				resp.WriteString("wfd_uibc_capability: none\r\n")
			}
			_ = writeResp(cseq, "", resp.String())

		case "SET_PARAMETER", "ANNOUNCE":
			_ = writeResp(cseq, "", "")

		case "SETUP":
			if udpConn == nil {
				bindIP := net.IPv4zero
				if ip := net.ParseIP(m.parent.ip); ip != nil && ip.IsLoopback() {
					bindIP = ip
				}
				uc, err := net.ListenUDP("udp4", &net.UDPAddr{IP: bindIP, Port: 0})
				if err != nil {
					return
				}
				udpConn = uc
				_ = udpConn.SetReadBuffer(2 << 20)
			}
			rtpPort := udpConn.LocalAddr().(*net.UDPAddr).Port
			transport := fmt.Sprintf("Transport: RTP/AVP/UDP;unicast;server_port=%d-%d\r\nSession: %s\r\n", rtpPort, rtpPort+1, sessionID)
			_ = writeResp(cseq, transport, "")

		case "PLAY", "RECORD":
			if udpConn != nil && stream == nil {
				hub := newLiveBroadcaster()
				stream = &incomingStream{
					ID:          randomStreamID(),
					Protocol:    "miracast",
					Kind:        "live",
					Title:       "Miracast (" + senderIP + ")",
					Sender:      senderIP,
					ContentType: "video/mp2t",
					Live:        true,
					CreatedAt:   time.Now(),
					liveHub:     hub,
				}
				m.parent.emitLog("miracast", fmt.Sprintf("Flux RTSP/Miracast actif depuis %s", senderIP))
				m.parent.setIncomingStream(stream)
				udpStop = make(chan struct{})
				go readMiracastUDP(udpConn, hub, udpStop, net.ParseIP(senderIP))
			}
			_ = writeResp(cseq, fmt.Sprintf("Session: %s\r\n", sessionID), "")

		case "PAUSE":
			if stream != nil {
				m.parent.controlStream(stream.ID, "pause", nil)
			}
			_ = writeResp(cseq, fmt.Sprintf("Session: %s\r\n", sessionID), "")

		case "TEARDOWN":
			_ = writeResp(cseq, fmt.Sprintf("Session: %s\r\n", sessionID), "")
			closeUDP()
			return

		default:
			_ = writeResp(cseq, "", "")
		}
	}
}

// readMiracastUDP reads incoming UDP MPEG-TS packets (either raw MPEG-TS or
// RTP-encapsulated MPEG-TS) and forwards clean MPEG-TS payload into hub.
func readMiracastUDP(conn *net.UDPConn, hub *liveBroadcaster, stop <-chan struct{}, peer net.IP) {
	buf := make([]byte, 65536)
	for {
		_ = conn.SetReadDeadline(time.Now().Add(time.Second))
		n, from, err := conn.ReadFromUDP(buf)
		if err != nil {
			select {
			case <-stop:
				return
			default:
				if ne, ok := err.(net.Error); ok && ne.Timeout() {
					continue
				}
				return
			}
		}
		if n == 0 || !from.IP.Equal(peer) {
			continue
		}
		payload := stripRTPHeaderIfPresent(buf[:n])
		if len(payload) > 0 {
			_, _ = hub.Write(payload)
		}
	}
}

// stripRTPHeaderIfPresent extracts raw MPEG-TS bytes from an RTP/UDP packet
// while passing through raw MPEG-TS packets starting with 0x47 untouched.
func stripRTPHeaderIfPresent(pkt []byte) []byte {
	if len(pkt) == 0 {
		return nil
	}
	if pkt[0] != 0x47 {
		if len(pkt) < 12 || pkt[0]>>6 != 2 {
			return nil
		}
		off := 12 + 4*int(pkt[0]&15)
		if pkt[0]&16 != 0 {
			if off+4 > len(pkt) {
				return nil
			}
			off += 4 + 4*int(binary.BigEndian.Uint16(pkt[off+2:]))
		}
		if off >= len(pkt) {
			return nil
		}
		if pkt[0]&32 != 0 {
			padding := int(pkt[len(pkt)-1])
			if padding == 0 || padding >= len(pkt)-off {
				return nil
			}
			pkt = pkt[:len(pkt)-padding]
		}
		pkt = pkt[off:]
	}
	if len(pkt)%188 != 0 {
		return nil
	}
	for i := 0; i < len(pkt); i += 188 {
		if pkt[i] != 0x47 {
			return nil
		}
	}
	return pkt
}
