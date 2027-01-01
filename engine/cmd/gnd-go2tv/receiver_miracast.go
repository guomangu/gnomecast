// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"fmt"
	"io"
	"net"
	"strconv"
	"strings"
	"sync"
	"time"
)

type miracastReceiver struct {
	parent   *castReceiver
	listener net.Listener
	port     int
	stopOnce sync.Once
}

func startMiracastReceiver(parent *castReceiver, requestedPort int) (*miracastReceiver, error) {
	port := requestedPort
	if port == 0 {
		port = 7236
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
	m := &miracastReceiver{
		parent:   parent,
		listener: ln,
		port:     ln.Addr().(*net.TCPAddr).Port,
	}
	parent.wg.Add(1)
	go m.acceptLoop()
	return m, nil
}

func (m *miracastReceiver) Close() {
	m.stopOnce.Do(func() {
		if m.listener != nil {
			_ = m.listener.Close()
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
				uc, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.ParseIP(m.parent.ip), Port: 0})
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
				m.parent.setIncomingStream(stream)
				udpStop = make(chan struct{})
				go readMiracastUDP(udpConn, hub, udpStop)
			}
			_ = writeResp(cseq, fmt.Sprintf("Session: %s\r\n", sessionID), "")

		case "PAUSE":
			m.parent.emitControl("pause", nil)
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
func readMiracastUDP(conn *net.UDPConn, hub *liveBroadcaster, stop <-chan struct{}) {
	buf := make([]byte, 65536)
	for {
		_ = conn.SetReadDeadline(time.Now().Add(time.Second))
		n, _, err := conn.ReadFromUDP(buf)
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
		if n == 0 {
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
	// Raw MPEG-TS starts with sync byte 0x47 (and usually length is a multiple of 188).
	if pkt[0] == 0x47 && (len(pkt)%188 == 0 || (len(pkt) > 188 && pkt[188] == 0x47)) {
		return pkt
	}
	// Check RTP version 2 header (first two bits == 2 => 0x80..0xBF), min 12 bytes.
	if len(pkt) >= 12 && (pkt[0]>>6) == 2 {
		csrcCount := int(pkt[0] & 0x0F)
		hasExt := (pkt[0] & 0x10) != 0
		off := 12 + 4*csrcCount
		if hasExt && off+4 <= len(pkt) {
			extLen := int(pkt[off+2])<<8 | int(pkt[off+3])
			off += 4 + 4*extLen
		}
		if off < len(pkt) {
			return pkt[off:]
		}
	}
	return pkt
}
