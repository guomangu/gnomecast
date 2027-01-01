// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"crypto"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math/big"
	"net"
	"strings"
	"sync"
	"time"
)

type castV2Receiver struct {
	parent   *castReceiver
	listener net.Listener
	port     int
	certDER  []byte
	privKey  *rsa.PrivateKey
	stopOnce sync.Once
}

// generateEphemeralCastCert generates an RSA-2048 self-signed TLS certificate
// compatible with Cast V2 RSASSA_PKCS1v15 / RSASSA_PSS device authentication.
func generateEphemeralCastCert(ip string) (tls.Certificate, []byte, *rsa.PrivateKey, error) {
	key, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		return tls.Certificate{}, nil, nil, err
	}
	serial, _ := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 62))
	var ips []net.IP
	if parsed := net.ParseIP(ip); parsed != nil {
		ips = append(ips, parsed)
	}
	ips = append(ips, net.ParseIP("127.0.0.1"))
	tmpl := &x509.Certificate{
		SerialNumber: serial,
		Subject: pkix.Name{
			CommonName:   "Gnomecast",
			Organization: []string{"Gnomecast"},
		},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(365 * 24 * time.Hour),
		KeyUsage:              x509.KeyUsageDigitalSignature | x509.KeyUsageKeyEncipherment,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth, x509.ExtKeyUsageClientAuth},
		BasicConstraintsValid: true,
		IPAddresses:           ips,
	}
	der, err := x509.CreateCertificate(rand.Reader, tmpl, tmpl, &key.PublicKey, key)
	if err != nil {
		return tls.Certificate{}, nil, nil, err
	}
	return tls.Certificate{Certificate: [][]byte{der}, PrivateKey: key}, der, key, nil
}

func startCastV2Receiver(parent *castReceiver, requestedPort int) (*castV2Receiver, error) {
	cert, der, key, err := generateEphemeralCastCert(parent.ip)
	if err != nil {
		return nil, err
	}
	tlsCfg := &tls.Config{
		Certificates: []tls.Certificate{cert},
		MinVersion:   tls.VersionTLS12,
	}
	port := requestedPort
	if port == 0 {
		port = 8009
	}
	bindIP := "0.0.0.0"
	if ip := net.ParseIP(parent.ip); ip != nil && ip.IsLoopback() {
		bindIP = parent.ip
	}
	ln, err := tls.Listen("tcp4", net.JoinHostPort(bindIP, fmt.Sprintf("%d", port)), tlsCfg)
	if err != nil {
		// Fall back to ephemeral port if 8009 is occupied.
		ln, err = tls.Listen("tcp4", net.JoinHostPort(bindIP, "0"), tlsCfg)
		if err != nil {
			return nil, err
		}
	}
	c := &castV2Receiver{
		parent:   parent,
		listener: ln,
		port:     ln.Addr().(*net.TCPAddr).Port,
		certDER:  der,
		privKey:  key,
	}
	parent.wg.Add(1)
	go c.acceptLoop()
	return c, nil
}

func (c *castV2Receiver) Close() {
	c.stopOnce.Do(func() {
		if c.listener != nil {
			_ = c.listener.Close()
		}
	})
}

func (c *castV2Receiver) acceptLoop() {
	defer c.parent.wg.Done()
	for {
		conn, err := c.listener.Accept()
		if err != nil {
			return
		}
		c.parent.wg.Add(1)
		go func(nc net.Conn) {
			defer c.parent.wg.Done()
			defer nc.Close()
			c.serveConn(nc)
		}(conn)
	}
}

type castWireMsg struct {
	ProtocolVersion uint64
	SourceID        string
	DestinationID   string
	Namespace       string
	PayloadType     uint64 // 0 = STRING, 1 = BINARY
	PayloadUTF8     string
	PayloadBinary   []byte
}

func readCastFrame(r io.Reader) (castWireMsg, error) {
	var lenBuf [4]byte
	if _, err := io.ReadFull(r, lenBuf[:]); err != nil {
		return castWireMsg{}, err
	}
	n := binary.BigEndian.Uint32(lenBuf[:])
	if n == 0 || n > 512*1024 {
		return castWireMsg{}, errors.New("invalid cast frame length")
	}
	buf := make([]byte, n)
	if _, err := io.ReadFull(r, buf); err != nil {
		return castWireMsg{}, err
	}
	return decodeCastWireMsg(buf)
}

func writeCastFrame(w io.Writer, m castWireMsg) error {
	payload := encodeCastWireMsg(m)
	var lenBuf [4]byte
	binary.BigEndian.PutUint32(lenBuf[:], uint32(len(payload)))
	if _, err := w.Write(lenBuf[:]); err != nil {
		return err
	}
	_, err := w.Write(payload)
	return err
}

func appendVarintField(dst []byte, fieldNum uint64, val uint64) []byte {
	dst = binary.AppendUvarint(dst, (fieldNum<<3)|0)
	return binary.AppendUvarint(dst, val)
}

func appendBytesField(dst []byte, fieldNum uint64, b []byte) []byte {
	dst = binary.AppendUvarint(dst, (fieldNum<<3)|2)
	dst = binary.AppendUvarint(dst, uint64(len(b)))
	return append(dst, b...)
}

func appendStringField(dst []byte, fieldNum uint64, s string) []byte {
	dst = binary.AppendUvarint(dst, (fieldNum<<3)|2)
	dst = binary.AppendUvarint(dst, uint64(len(s)))
	return append(dst, s...)
}

func encodeCastWireMsg(m castWireMsg) []byte {
	var out []byte
	out = appendVarintField(out, 1, m.ProtocolVersion)
	out = appendStringField(out, 2, m.SourceID)
	out = appendStringField(out, 3, m.DestinationID)
	out = appendStringField(out, 4, m.Namespace)
	out = appendVarintField(out, 5, m.PayloadType)
	if m.PayloadType == 1 {
		out = appendBytesField(out, 7, m.PayloadBinary)
	} else if m.PayloadUTF8 != "" {
		out = appendStringField(out, 6, m.PayloadUTF8)
	}
	return out
}

func decodeCastWireMsg(data []byte) (castWireMsg, error) {
	var m castWireMsg
	i := 0
	for i < len(data) {
		tag, n := binary.Uvarint(data[i:])
		if n <= 0 {
			return m, errors.New("corrupt cast tag")
		}
		i += n
		field := tag >> 3
		wire := tag & 0x7
		switch wire {
		case 0:
			val, vn := binary.Uvarint(data[i:])
			if vn <= 0 {
				return m, errors.New("corrupt cast varint")
			}
			i += vn
			if field == 1 {
				m.ProtocolVersion = val
			} else if field == 5 {
				m.PayloadType = val
			}
		case 2:
			l, ln := binary.Uvarint(data[i:])
			if ln <= 0 || i+ln+int(l) > len(data) {
				return m, errors.New("corrupt cast bytes")
			}
			i += ln
			raw := data[i : i+int(l)]
			i += int(l)
			switch field {
			case 2:
				m.SourceID = string(raw)
			case 3:
				m.DestinationID = string(raw)
			case 4:
				m.Namespace = string(raw)
			case 6:
				m.PayloadUTF8 = string(raw)
			case 7:
				m.PayloadBinary = append([]byte(nil), raw...)
			}
		case 1:
			if i+8 > len(data) {
				return m, errors.New("corrupt cast fixed64")
			}
			i += 8
		case 5:
			if i+4 > len(data) {
				return m, errors.New("corrupt cast fixed32")
			}
			i += 4
		default:
			return m, errors.New("unsupported cast wire type")
		}
	}
	return m, nil
}

// buildDeviceAuthResponse decodes an incoming DeviceAuthMessage (containing an
// optional AuthChallenge) and builds a signed protobuf DeviceAuthMessage with
// AuthResponse for urn:x-cast:com.google.cast.tp.deviceauth.
func (c *castV2Receiver) buildDeviceAuthResponse(reqBin []byte) []byte {
	var sigAlg uint64 = 1  // RSASSA_PKCS1v15
	var hashAlg uint64 = 0 // SHA1 (Cast V2 default)
	var senderNonce []byte

	// Parse outer DeviceAuthMessage: field 1 = AuthChallenge (wire type 2)
	i := 0
	for i < len(reqBin) {
		tag, n := binary.Uvarint(reqBin[i:])
		if n <= 0 {
			break
		}
		i += n
		field := tag >> 3
		wire := tag & 0x7
		switch wire {
		case 0:
			_, vn := binary.Uvarint(reqBin[i:])
			if vn <= 0 {
				i = len(reqBin)
				break
			}
			i += vn
		case 2:
			l, ln := binary.Uvarint(reqBin[i:])
			if ln <= 0 || i+ln+int(l) > len(reqBin) {
				i = len(reqBin)
				break
			}
			i += ln
			sub := reqBin[i : i+int(l)]
			i += int(l)
			if field == 1 {
				// Parse AuthChallenge: 1=signature_algorithm, 2=sender_nonce, 3=hash_algorithm
				j := 0
				for j < len(sub) {
					st, sn := binary.Uvarint(sub[j:])
					if sn <= 0 {
						break
					}
					j += sn
					sf, sw := st>>3, st&0x7
					if sw == 0 {
						v, vn := binary.Uvarint(sub[j:])
						if vn <= 0 {
							break
						}
						j += vn
						if sf == 1 && v != 0 {
							sigAlg = v
						} else if sf == 3 {
							hashAlg = v
						}
					} else if sw == 2 {
						sl, sln := binary.Uvarint(sub[j:])
						if sln <= 0 || j+sln+int(sl) > len(sub) {
							break
						}
						j += sln
						if sf == 2 {
							senderNonce = append([]byte(nil), sub[j:j+int(sl)]...)
						}
						j += int(sl)
					} else {
						break
					}
				}
			}
		default:
			i = len(reqBin)
		}
	}

	// Per Cast V2 spec, sign (sender_nonce || peer_tls_cert_der).
	toSign := make([]byte, 0, len(senderNonce)+len(c.certDER))
	toSign = append(toSign, senderNonce...)
	toSign = append(toSign, c.certDER...)

	var sig []byte
	if hashAlg == 1 {
		sum := sha256.Sum256(toSign)
		if sigAlg == 2 {
			sig, _ = rsa.SignPSS(rand.Reader, c.privKey, crypto.SHA256, sum[:], nil)
		} else {
			sig, _ = rsa.SignPKCS1v15(rand.Reader, c.privKey, crypto.SHA256, sum[:])
		}
	} else {
		sum := sha1.Sum(toSign)
		if sigAlg == 2 {
			sig, _ = rsa.SignPSS(rand.Reader, c.privKey, crypto.SHA1, sum[:], nil)
		} else {
			sig, _ = rsa.SignPKCS1v15(rand.Reader, c.privKey, crypto.SHA1, sum[:])
		}
	}

	// Encode AuthResponse:
	//   1: signature (bytes)
	//   2: client_auth_certificate (bytes)
	//   4: signature_algorithm (varint)
	//   5: sender_nonce (bytes, optional)
	//   6: hash_algorithm (varint)
	var authResp []byte
	authResp = appendBytesField(authResp, 1, sig)
	authResp = appendBytesField(authResp, 2, c.certDER)
	authResp = appendVarintField(authResp, 4, sigAlg)
	if len(senderNonce) > 0 {
		authResp = appendBytesField(authResp, 5, senderNonce)
	}
	authResp = appendVarintField(authResp, 6, hashAlg)

	// Wrap in DeviceAuthMessage: field 2 = response (bytes)
	return appendBytesField(nil, 2, authResp)
}

func extractCastMediaURL(media map[string]any) string {
	contentURL, _ := media["contentUrl"].(string)
	contentID, _ := media["contentId"].(string)
	contentURL = strings.TrimSpace(contentURL)
	contentID = strings.TrimSpace(contentID)
	isHTTP := func(s string) bool {
		low := strings.ToLower(s)
		return strings.HasPrefix(low, "http://") || strings.HasPrefix(low, "https://") || strings.HasPrefix(low, "rtsp://")
	}
	if isHTTP(contentURL) {
		return contentURL
	}
	if isHTTP(contentID) {
		return contentID
	}
	if contentURL != "" {
		return contentURL
	}
	return contentID
}

func (c *castV2Receiver) serveConn(conn net.Conn) {
	senderIP, _, _ := net.SplitHostPort(conn.RemoteAddr().String())
	c.parent.emitLog("cast", fmt.Sprintf("Connexion Google Cast V2 depuis %s", senderIP))

	activeAppID := "CC1AD845"
	transportID := ""
	appLaunched := false
	mediaSessionID := 0
	var currentMedia map[string]any
	var connStreamID string
	type loadKey struct {
		sender, destination, transport, url, mime, streamType string
		start                                                 float64
		autoplay                                              bool
	}
	var lastLoad loadKey
	playbackStatus := func() string {
		c.parent.mu.Lock()
		defer c.parent.mu.Unlock()
		if connStreamID == "" || c.parent.streams[connStreamID] == nil {
			return "IDLE"
		}
		switch c.parent.streams[connStreamID].playbackState {
		case "PLAYING":
			return "PLAYING"
		case "PAUSED_PLAYBACK":
			return "PAUSED"
		default:
			return "IDLE"
		}
	}
	defer func() {
		if connStreamID != "" {
			c.parent.clearIncomingStream(connStreamID, "disconnected")
		}
		c.parent.emitLog("cast", fmt.Sprintf("Client Cast %s déconnecté", senderIP))
	}()
	var writeMu sync.Mutex

	replyJSON := func(src, dst, ns string, payload any) {
		raw, err := json.Marshal(payload)
		if err != nil {
			return
		}
		writeMu.Lock()
		defer writeMu.Unlock()
		_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
		_ = writeCastFrame(conn, castWireMsg{
			ProtocolVersion: 0,
			SourceID:        src,
			DestinationID:   dst,
			Namespace:       ns,
			PayloadType:     0,
			PayloadUTF8:     string(raw),
		})
	}

	replyBinary := func(src, dst, ns string, data []byte) {
		writeMu.Lock()
		defer writeMu.Unlock()
		_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
		_ = writeCastFrame(conn, castWireMsg{
			ProtocolVersion: 0,
			SourceID:        src,
			DestinationID:   dst,
			Namespace:       ns,
			PayloadType:     1,
			PayloadBinary:   data,
		})
	}

	receiverStatus := func(reqID int) map[string]any {
		c.parent.mu.Lock()
		vol := float64(c.parent.volume) / 100.0
		muted := c.parent.muted
		c.parent.mu.Unlock()
		status := map[string]any{
			"isActiveInput": true,
			"isStandBy":     false,
			"volume": map[string]any{
				"controlType":  "attenuated",
				"level":        vol,
				"muted":        muted,
				"stepInterval": 0.05,
			},
		}
		if appLaunched && transportID != "" {
			status["applications"] = []map[string]any{
				{
					"appId":          activeAppID,
					"universalAppId": activeAppID,
					"displayName":    "Default Media Receiver",
					"isIdleScreen":   false,
					"sessionId":      transportID,
					"transportId":    transportID,
					"statusText":     "Ready To Cast",
					"namespaces": []map[string]string{
						{"name": "urn:x-cast:com.google.cast.tp.connection"},
						{"name": "urn:x-cast:com.google.cast.tp.heartbeat"},
						{"name": "urn:x-cast:com.google.cast.media"},
					},
				},
			}
		}
		return map[string]any{
			"type":      "RECEIVER_STATUS",
			"requestId": reqID,
			"status":    status,
		}
	}

	mediaStatus := func(reqID int, playerState string) map[string]any {
		c.parent.mu.Lock()
		pos := 0.0
		if st := c.parent.streams[connStreamID]; st != nil {
			pos = st.positionSec
		}
		vol := float64(c.parent.volume) / 100.0
		muted := c.parent.muted
		c.parent.mu.Unlock()
		if mediaSessionID == 0 || playerState == "IDLE" {
			return map[string]any{
				"type":      "MEDIA_STATUS",
				"requestId": reqID,
				"status":    []map[string]any{},
			}
		}
		entry := map[string]any{
			"mediaSessionId":         mediaSessionID,
			"playbackRate":           1,
			"playerState":            playerState,
			"currentTime":            pos,
			"supportedMediaCommands": 12303,
			"volume":                 map[string]any{"level": vol, "muted": muted},
			"activeTrackIds":         []int{},
			"currentItemId":          1,
		}
		if currentMedia != nil {
			entry["media"] = currentMedia
		}
		return map[string]any{
			"type":      "MEDIA_STATUS",
			"requestId": reqID,
			"status":    []map[string]any{entry},
		}
	}

	for {
		_ = conn.SetReadDeadline(time.Now().Add(90 * time.Second))
		msg, err := readCastFrame(conn)
		if err != nil {
			return
		}

		// Handle binary DeviceAuth challenge immediately.
		if msg.Namespace == "urn:x-cast:com.google.cast.tp.deviceauth" {
			respBin := c.buildDeviceAuthResponse(msg.PayloadBinary)
			replyBinary("receiver-0", msg.SourceID, msg.Namespace, respBin)
			continue
		}

		var payload map[string]any
		if msg.PayloadUTF8 != "" {
			_ = json.Unmarshal([]byte(msg.PayloadUTF8), &payload)
		}
		msgType, _ := payload["type"].(string)
		reqID := 0
		if f, ok := payload["requestId"].(float64); ok {
			reqID = int(f)
		}

		switch msg.Namespace {
		case "urn:x-cast:com.google.cast.tp.connection":
			if msgType == "CLOSE" {
				if msg.DestinationID != "" && msg.DestinationID == transportID {
					// Closing only the media app session: keep TCP connection open.
					appLaunched = false
					transportID = ""
					currentMedia = nil
					if connStreamID != "" {
						c.parent.clearIncomingStream(connStreamID, "sender_closed_app")
						connStreamID = ""
					}
					continue
				}
				return
			}

		case "urn:x-cast:com.google.cast.tp.heartbeat":
			if msgType == "PING" {
				replyJSON(msg.DestinationID, msg.SourceID, msg.Namespace, map[string]any{"type": "PONG"})
			}

		case "urn:x-cast:com.google.cast.receiver":
			switch msgType {
			case "GET_APP_AVAILABILITY":
				avail := map[string]string{}
				if apps, ok := payload["appId"].([]any); ok {
					for _, a := range apps {
						if id, ok := a.(string); ok && id != "" {
							avail[id] = "APP_AVAILABLE"
						}
					}
				}
				if len(avail) == 0 {
					avail["CC1AD845"] = "APP_AVAILABLE"
				}
				replyJSON("receiver-0", msg.SourceID, msg.Namespace, map[string]any{
					"type":         "GET_APP_AVAILABILITY",
					"requestId":    reqID,
					"availability": avail,
				})
			case "GET_STATUS":
				replyJSON("receiver-0", msg.SourceID, msg.Namespace, receiverStatus(reqID))
			case "LAUNCH":
				if reqApp, ok := payload["appId"].(string); ok && reqApp != "" {
					activeAppID = reqApp
				} else {
					activeAppID = "CC1AD845"
				}
				transportID = "gnomecast-session-" + randomStreamID()[:8]
				appLaunched = true
				c.parent.emitLog("cast", fmt.Sprintf("Application Cast lancée (%s)", activeAppID))
				replyJSON("receiver-0", msg.SourceID, msg.Namespace, receiverStatus(reqID))
			case "STOP":
				appLaunched = false
				transportID = ""
				currentMedia = nil
				if connStreamID != "" {
					c.parent.clearIncomingStream(connStreamID, "sender_stopped")
					connStreamID = ""
				}
				replyJSON("receiver-0", msg.SourceID, msg.Namespace, receiverStatus(reqID))
			case "SET_VOLUME":
				if volObj, ok := payload["volume"].(map[string]any); ok {
					if lvl, ok := volObj["level"].(float64); ok {
						c.parent.controlStream(connStreamID, "volume", int(lvl*100))
					}
					if m, ok := volObj["muted"].(bool); ok {
						c.parent.controlStream(connStreamID, "mute", m)
					}
				}
				replyJSON("receiver-0", msg.SourceID, msg.Namespace, receiverStatus(reqID))
			}

		case "urn:x-cast:com.google.cast.media":
			dst := msg.DestinationID
			if dst == "" {
				dst = transportID
			}
			switch msgType {
			case "LOAD":
				if media, ok := payload["media"].(map[string]any); ok {
					mediaURL := extractCastMediaURL(media)
					contentType, _ := media["contentType"].(string)
					title := ""
					if meta, ok := media["metadata"].(map[string]any); ok {
						title, _ = meta["title"].(string)
					}
					if mediaURL != "" {
						if title == "" {
							title = titleFromURL(mediaURL, "Google Cast Media")
						}
						if contentType == "" {
							contentType = guessMediaContentType(mediaURL, "video/mp4")
						}
						streamType, _ := media["streamType"].(string)
						if streamType == "" {
							streamType = "BUFFERED"
						}
						vlc := strings.Contains(strings.ToLower(mediaURL), "/chromecast/")
						live := strings.EqualFold(streamType, "LIVE") ||
							strings.Contains(strings.ToLower(mediaURL), ".m3u8") || vlc

						// VLC may retransmit LOAD with fresh request IDs. Replacing an
						// active stream tears down its local player and every relay.
						start, _ := payload["currentTime"].(float64)
						autoplay, specified := payload["autoplay"].(bool)
						key := loadKey{
							sender: msg.SourceID, destination: dst, transport: transportID,
							url: mediaURL, mime: contentType, streamType: streamType,
							start: start, autoplay: !specified || autoplay,
						}
						if vlc && key == lastLoad {
							if state := playbackStatus(); state != "IDLE" {
								replyJSON(dst, msg.SourceID, msg.Namespace, mediaStatus(reqID, state))
								continue
							}
						}
						lastLoad = key
						dur, _ := media["duration"].(float64)
						stream := &incomingStream{
							durationSec: max(0, dur),
							ID:          randomStreamID(),
							Protocol:    "cast",
							Kind:        "url",
							Title:       title,
							Sender:      senderIP,
							SourceURL:   mediaURL,
							ContentType: contentType,
							Live:        live,
							CreatedAt:   time.Now(),
						}
						if connStreamID != "" {
							c.parent.clearIncomingStream(connStreamID, "replaced")
						}
						connStreamID = stream.ID
						mediaSessionID++
						currentMedia = map[string]any{
							"contentId":   mediaURL,
							"contentUrl":  mediaURL,
							"contentType": contentType,
							"streamType":  streamType,
						}
						c.parent.emitLog("cast", fmt.Sprintf("Flux reçu: %s (%s)", title, contentType))
						c.parent.setIncomingStream(stream)
					}
				}
				replyJSON(dst, msg.SourceID, msg.Namespace, mediaStatus(reqID, "PLAYING"))

			case "PLAY":
				c.parent.controlStream(connStreamID, "play", nil)
				replyJSON(dst, msg.SourceID, msg.Namespace, mediaStatus(reqID, "PLAYING"))

			case "PAUSE":
				c.parent.controlStream(connStreamID, "pause", nil)
				replyJSON(dst, msg.SourceID, msg.Namespace, mediaStatus(reqID, "PAUSED"))

			case "STOP":
				if connStreamID != "" {
					c.parent.clearIncomingStream(connStreamID, "sender_stopped")
					connStreamID = ""
				}
				currentMedia = nil
				replyJSON(dst, msg.SourceID, msg.Namespace, mediaStatus(reqID, "IDLE"))

			case "SEEK":
				if cur, ok := payload["currentTime"].(float64); ok {
					c.parent.controlStream(connStreamID, "seek", cur)
				}
				replyJSON(dst, msg.SourceID, msg.Namespace, mediaStatus(reqID, "PLAYING"))

			case "GET_STATUS":
				replyJSON(dst, msg.SourceID, msg.Namespace, mediaStatus(reqID, playbackStatus()))
			}
		}
	}
}
