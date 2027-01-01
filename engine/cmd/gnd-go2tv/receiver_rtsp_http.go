// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bufio"
	"bytes"
	"fmt"
	"io"
	"net"
	"strings"
	"sync"
)

// rtspHTTPListener wraps a TCP listener so a single port (default 7000) can
// seamlessly serve both standard HTTP/1.1 clients (Web Companion, DLNA SOAP,
// DIAL, AirPlay 1 HTTP, WebSockets) and RTSP/1.0 clients (AirPlay 1/2 /info,
// /play, /feedback, OPTIONS, SETUP, RECORD, TEARDOWN, GET_PARAMETER,
// SET_PARAMETER).
type rtspHTTPListener struct {
	net.Listener
}

func newRTSPHTTPListener(ln net.Listener) net.Listener {
	return &rtspHTTPListener{Listener: ln}
}

func (l *rtspHTTPListener) Accept() (net.Conn, error) {
	c, err := l.Listener.Accept()
	if err != nil {
		return nil, err
	}
	return newRTSPHTTPConn(c), nil
}

type rtspHTTPConn struct {
	net.Conn
	br        *bufio.Reader
	output    net.Conn
	switching pendingSwitch
	session   *airControlSession

	// Read side state: buffers translated request bytes for net/http.
	readBuf bytes.Buffer
	bodyRem int64
	rawPass bool // true once upgraded (WebSocket, PTTH reverse) or plain HTTP with chunked/unknown body

	// Per-request queue so Write() knows whether the matching request used RTSP/1.0
	// and what CSeq to echo back.
	mu        sync.Mutex
	respQueue []rtspReqMeta
	wPending  bytes.Buffer
	inRespHdr bool
	curMeta   rtspReqMeta
	hasMeta   bool
}

type rtspReqMeta struct {
	isRTSP bool
	cseq   string
}

func newRTSPHTTPConn(c net.Conn) *rtspHTTPConn {
	return &rtspHTTPConn{
		Conn: c, output: c,
		br: bufio.NewReaderSize(c, 8192),
	}
}

func (c *rtspHTTPConn) Read(p []byte) (int, error) {
	if c.readBuf.Len() > 0 {
		return c.readBuf.Read(p)
	}
	if c.rawPass {
		return c.br.Read(p)
	}
	if c.bodyRem > 0 {
		if int64(len(p)) > c.bodyRem {
			p = p[:c.bodyRem]
		}
		n, err := c.br.Read(p)
		c.bodyRem -= int64(n)
		return n, err
	}

	if err := c.switching.wait(); err != nil {
		return 0, err
	}
	// Read next request line.
	lineBytes, err := c.br.ReadSlice('\n')
	if err != nil {
		return 0, err
	}
	line := string(lineBytes)
	trimmed := strings.TrimRight(line, "\r\n")
	parts := strings.SplitN(trimmed, " ", 3)
	isRTSP := len(parts) == 3 && strings.HasPrefix(strings.ToUpper(parts[2]), "RTSP/")

	// Read all headers up to the blank line.
	var hdrLines []string
	var contentLen int64 = -1
	var cseq string
	isUpgrade := false
	isChunked := false
	for {
		rawHeader, herr := c.br.ReadSlice('\n')
		hl := string(rawHeader)
		if len(hdrLines) >= 128 {
			return 0, io.ErrUnexpectedEOF
		}
		if herr != nil {
			// Pass through whatever we already read so net/http handles EOF cleanly.
			c.readBuf.WriteString(line)
			for _, prev := range hdrLines {
				c.readBuf.WriteString(prev)
			}
			return c.readBuf.Read(p)
		}
		hdrLines = append(hdrLines, hl)
		if hl == "\r\n" || hl == "\n" {
			break
		}
		if k, v, ok := strings.Cut(strings.TrimRight(hl, "\r\n"), ":"); ok {
			kl := strings.ToLower(strings.TrimSpace(k))
			vl := strings.TrimSpace(v)
			switch kl {
			case "content-length":
				if n, perr := parseNonNegInt64(vl); perr == nil {
					contentLen = n
				}
			case "cseq":
				cseq = vl
			case "upgrade":
				if vl != "" {
					isUpgrade = true
				}
			case "transfer-encoding":
				if strings.Contains(strings.ToLower(vl), "chunked") {
					isChunked = true
				}
			}
		}
	}

	if c.session != nil && len(parts) == 3 && (parts[1] == "/pair-setup" || parts[1] == "/pair-verify") {
		if isUpgrade || isChunked || contentLen < 0 || contentLen > 16384 {
			return 0, io.ErrUnexpectedEOF
		}
		c.switching.begin()
	}
	c.mu.Lock()
	c.respQueue = append(c.respQueue, rtspReqMeta{isRTSP: isRTSP, cseq: cseq})
	c.mu.Unlock()

	if isRTSP || (len(parts) == 3 && (parts[1] == "/command" || parts[1] == "/pair-pin-start" || parts[1] == "/pair-setup" || parts[1] == "/pair-verify")) {
		method := parts[0]
		target := parts[1]
		// Normalize RTSP target ("*" or "rtsp://host/path") into a valid HTTP request-target.
		if target == "*" {
			target = "/rtsp-options"
		} else if strings.HasPrefix(strings.ToLower(target), "rtsp://") {
			// Keep path portion if present, otherwise "/rtsp"
			rest := target[7:]
			if slash := strings.IndexByte(rest, '/'); slash >= 0 {
				target = rest[slash:]
			} else {
				target = "/rtsp"
			}
		}
		c.readBuf.WriteString(fmt.Sprintf("%s %s HTTP/1.1\r\n", method, target))
		hasHost := false
		for _, hl := range hdrLines {
			if hl == "\r\n" || hl == "\n" {
				if !hasHost {
					c.readBuf.WriteString("Host: localhost\r\n")
				}
				if cseq != "" {
					c.readBuf.WriteString("X-Gnomecast-RTSP-CSeq: " + cseq + "\r\n")
				}
				c.readBuf.WriteString("X-Gnomecast-RTSP: 1\r\n")
				c.readBuf.WriteString("\r\n")
				break
			}
			if k, _, ok := strings.Cut(hl, ":"); ok && strings.EqualFold(strings.TrimSpace(k), "host") {
				hasHost = true
			}
			c.readBuf.WriteString(hl)
		}
	} else {
		c.readBuf.WriteString(line)
		for _, hl := range hdrLines {
			c.readBuf.WriteString(hl)
		}
	}

	if isUpgrade || isChunked {
		// Upgrades (WebSocket, AirPlay /reverse) and chunked uploads switch to raw passthrough.
		c.rawPass = true
	} else if contentLen > 0 {
		c.bodyRem = contentLen
	}
	return c.readBuf.Read(p)
}

func (c *rtspHTTPConn) Write(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	c.mu.Lock()
	// Only begin a new response header inspection when net/http starts a new
	// HTTP response ("HTTP/1.") or when we are already accumulating RTSP headers.
	if !c.inRespHdr {
		if (bytes.HasPrefix(p, []byte("HTTP/1.1 ")) || bytes.HasPrefix(p, []byte("HTTP/1.0 "))) && len(c.respQueue) > 0 {
			c.curMeta = c.respQueue[0]
			c.respQueue = c.respQueue[1:]
			c.hasMeta = true
			if c.curMeta.isRTSP {
				c.inRespHdr = true
			}
		} else {
			c.mu.Unlock()
			return c.output.Write(p)
		}
	}
	if !c.inRespHdr {
		c.mu.Unlock()
		return c.output.Write(p)
	}
	meta := c.curMeta
	c.mu.Unlock()

	// Buffer RTSP response headers until "\r\n\r\n" so we can rewrite HTTP/1.1 -> RTSP/1.0
	// and inject CSeq cleanly.
	c.mu.Lock()
	c.wPending.Write(p)
	data := c.wPending.Bytes()
	sep := bytes.Index(data, []byte("\r\n\r\n"))
	if sep < 0 {
		if c.wPending.Len() > 16384 {
			raw := append([]byte(nil), data...)
			c.wPending.Reset()
			c.inRespHdr = false
			c.hasMeta = false
			c.mu.Unlock()
			_, err := c.output.Write(raw)
			if err != nil {
				return 0, err
			}
			return len(p), nil
		}
		c.mu.Unlock()
		return len(p), nil
	}

	hdrPart := string(data[:sep])
	bodyPart := append([]byte(nil), data[sep+4:]...)
	c.wPending.Reset()
	c.inRespHdr = false
	c.hasMeta = false
	c.mu.Unlock()

	var out bytes.Buffer
	lines := strings.Split(hdrPart, "\r\n")
	hasCSeq := false
	for i, l := range lines {
		if i == 0 {
			if strings.HasPrefix(l, "HTTP/1.1 ") {
				l = "RTSP/1.0 " + l[len("HTTP/1.1 "):]
			} else if strings.HasPrefix(l, "HTTP/1.0 ") {
				l = "RTSP/1.0 " + l[len("HTTP/1.0 "):]
			}
			out.WriteString(l + "\r\n")
			continue
		}
		if k, _, ok := strings.Cut(l, ":"); ok && strings.EqualFold(strings.TrimSpace(k), "cseq") {
			hasCSeq = true
		}
		out.WriteString(l + "\r\n")
	}
	if !hasCSeq && meta.cseq != "" {
		out.WriteString("CSeq: " + meta.cseq + "\r\n")
	}
	out.WriteString("\r\n")
	out.Write(bodyPart)

	if _, err := c.output.Write(out.Bytes()); err != nil {
		return 0, err
	}
	return len(p), nil
}

func parseNonNegInt64(s string) (int64, error) {
	var n int64
	if s == "" {
		return 0, io.ErrUnexpectedEOF
	}
	for i := 0; i < len(s); i++ {
		ch := s[i]
		if ch < '0' || ch > '9' {
			return 0, io.ErrUnexpectedEOF
		}
		if n > (1<<63-1-int64(ch-'0'))/10 {
			return 0, io.ErrUnexpectedEOF
		}
		n = n*10 + int64(ch-'0')
	}
	return n, nil
}
