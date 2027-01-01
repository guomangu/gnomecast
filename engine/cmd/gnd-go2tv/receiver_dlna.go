// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"encoding/xml"
	"fmt"
	"html"
	"io"
	"net"
	"net/http"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"
)

type dlnaReceiver struct {
	parent *castReceiver

	mu         sync.Mutex
	pendingURI string
	pendingMeta string
	currentURI string

	ssdpConn *net.UDPConn
	stopOnce sync.Once
	stopCh   chan struct{}
}

func newDLNAReceiver(parent *castReceiver) *dlnaReceiver {
	return &dlnaReceiver{
		parent: parent,
		stopCh: make(chan struct{}),
	}
}

func (d *dlnaReceiver) registerRoutes(mux *http.ServeMux) {
	mux.HandleFunc("/dlna/device.xml", d.handleDeviceXML)
	mux.HandleFunc("/dlna/avtransport.xml", d.handleAVTransportSCPD)
	mux.HandleFunc("/dlna/rendering.xml", d.handleRenderingSCPD)
	mux.HandleFunc("/dlna/connection.xml", d.handleConnectionSCPD)
	mux.HandleFunc("/dlna/control/avtransport", d.handleAVTransportControl)
	mux.HandleFunc("/dlna/control/rendering", d.handleRenderingControl)
	mux.HandleFunc("/dlna/control/connection", d.handleConnectionControl)
	mux.HandleFunc("/dlna/event/avtransport", d.handleEventSub)
	mux.HandleFunc("/dlna/event/rendering", d.handleEventSub)
	mux.HandleFunc("/dlna/event/connection", d.handleEventSub)
	mux.HandleFunc("/apps/", d.handleDIALApp)
}

func (d *dlnaReceiver) deviceLocation() string {
	return fmt.Sprintf("http://%s:%d/dlna/device.xml", d.parent.ip, d.parent.httpPort)
}

func (d *dlnaReceiver) startSSDP() {
	mcastAddr, err := net.ResolveUDPAddr("udp4", "239.255.255.250:1900")
	if err != nil {
		return
	}
	conn, err := net.ListenMulticastUDP("udp4", d.parent.iface, mcastAddr)
	if err != nil {
		return
	}
	d.ssdpConn = conn
	_ = conn.SetReadBuffer(65536)

	d.sendSSDPNotify("ssdp:alive")

	d.parent.wg.Add(2)
	go func() {
		defer d.parent.wg.Done()
		buf := make([]byte, 4096)
		for {
			_ = conn.SetReadDeadline(time.Now().Add(time.Second))
			n, src, err := conn.ReadFromUDP(buf)
			if err != nil {
				select {
				case <-d.stopCh:
					return
				case <-d.parent.ctx.Done():
					return
				default:
					continue
				}
			}
			msg := string(buf[:n])
			if strings.HasPrefix(msg, "M-SEARCH ") {
				d.handleMSearch(msg, src)
			}
		}
	}()

	go func() {
		defer d.parent.wg.Done()
		ticker := time.NewTicker(45 * time.Second)
		defer ticker.Stop()
		for {
			select {
			case <-d.stopCh:
				return
			case <-d.parent.ctx.Done():
				return
			case <-ticker.C:
				d.sendSSDPNotify("ssdp:alive")
			}
		}
	}()
}

var ssdpSearchTargets = []string{
	"upnp:rootdevice",
	"urn:schemas-upnp-org:device:MediaRenderer:1",
	"urn:schemas-upnp-org:service:AVTransport:1",
	"urn:schemas-upnp-org:service:RenderingControl:1",
	"urn:schemas-upnp-org:service:ConnectionManager:1",
	"urn:dial-multiscreen-org:service:dial:1",
	"urn:dial-multiscreen-org:device:dial:1",
}

func (d *dlnaReceiver) handleMSearch(req string, src *net.UDPAddr) {
	if src == nil {
		return
	}
	var st string
	for _, line := range strings.Split(req, "\n") {
		if k, v, ok := strings.Cut(line, ":"); ok && strings.EqualFold(strings.TrimSpace(k), "ST") {
			st = strings.TrimSpace(v)
			break
		}
	}
	if st == "" {
		return
	}
	var replyTargets []string
	if st == "ssdp:all" {
		replyTargets = ssdpSearchTargets
	} else {
		for _, t := range ssdpSearchTargets {
			if strings.EqualFold(st, t) || strings.EqualFold(st, "uuid:"+d.parent.uuid) {
				replyTargets = []string{st}
				break
			}
		}
	}
	if len(replyTargets) == 0 {
		return
	}
	replyConn, err := net.DialUDP("udp4", nil, src)
	if err != nil {
		return
	}
	defer replyConn.Close()
	loc := d.deviceLocation()
	date := time.Now().UTC().Format(http.TimeFormat)
	for _, target := range replyTargets {
		usn := fmt.Sprintf("uuid:%s::%s", d.parent.uuid, target)
		if strings.HasPrefix(target, "uuid:") {
			usn = target
		}
		resp := fmt.Sprintf("HTTP/1.1 200 OK\r\n"+
			"CACHE-CONTROL: max-age=1800\r\n"+
			"DATE: %s\r\n"+
			"EXT:\r\n"+
			"LOCATION: %s\r\n"+
			"SERVER: Linux/1.0 UPnP/1.0 Gnomecast/1.0\r\n"+
			"ST: %s\r\n"+
			"USN: %s\r\n\r\n", date, loc, target, usn)
		_, _ = replyConn.Write([]byte(resp))
	}
}

func (d *dlnaReceiver) sendSSDPNotify(nts string) {
	dst, err := net.ResolveUDPAddr("udp4", "239.255.255.250:1900")
	if err != nil {
		return
	}
	laddr := &net.UDPAddr{IP: net.ParseIP(d.parent.ip), Port: 0}
	conn, err := net.DialUDP("udp4", laddr, dst)
	if err != nil {
		return
	}
	defer conn.Close()
	loc := d.deviceLocation()
	for _, nt := range ssdpSearchTargets {
		usn := fmt.Sprintf("uuid:%s::%s", d.parent.uuid, nt)
		msg := fmt.Sprintf("NOTIFY * HTTP/1.1\r\n"+
			"HOST: 239.255.255.250:1900\r\n"+
			"CACHE-CONTROL: max-age=1800\r\n"+
			"LOCATION: %s\r\n"+
			"NT: %s\r\n"+
			"NTS: %s\r\n"+
			"SERVER: Linux/1.0 UPnP/1.0 Gnomecast/1.0\r\n"+
			"USN: %s\r\n\r\n", loc, nt, nts, usn)
		_, _ = conn.Write([]byte(msg))
	}
}

func (d *dlnaReceiver) Close() {
	d.stopOnce.Do(func() {
		close(d.stopCh)
		if d.ssdpConn != nil {
			d.sendSSDPNotify("ssdp:byebye")
			_ = d.ssdpConn.Close()
		}
	})
}

func (d *dlnaReceiver) handleDeviceXML(w http.ResponseWriter, r *http.Request) {
	friendly := html.EscapeString(d.parent.cfg.Name)
	body := fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8"?>
<root xmlns="urn:schemas-upnp-org:device-1-0">
  <specVersion><major>1</major><minor>0</minor></specVersion>
  <device>
    <deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType>
    <friendlyName>%s</friendlyName>
    <manufacturer>Gnomecast</manufacturer>
    <modelName>Gnomecast Universal Relay</modelName>
    <modelNumber>1.0</modelNumber>
    <UDN>uuid:%s</UDN>
    <serviceList>
      <service>
        <serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType>
        <serviceId>urn:upnp-org:serviceId:AVTransport</serviceId>
        <SCPDURL>/dlna/avtransport.xml</SCPDURL>
        <controlURL>/dlna/control/avtransport</controlURL>
        <eventSubURL>/dlna/event/avtransport</eventSubURL>
      </service>
      <service>
        <serviceType>urn:schemas-upnp-org:service:RenderingControl:1</serviceType>
        <serviceId>urn:upnp-org:serviceId:RenderingControl</serviceId>
        <SCPDURL>/dlna/rendering.xml</SCPDURL>
        <controlURL>/dlna/control/rendering</controlURL>
        <eventSubURL>/dlna/event/rendering</eventSubURL>
      </service>
      <service>
        <serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType>
        <serviceId>urn:upnp-org:serviceId:ConnectionManager</serviceId>
        <SCPDURL>/dlna/connection.xml</SCPDURL>
        <controlURL>/dlna/control/connection</controlURL>
        <eventSubURL>/dlna/event/connection</eventSubURL>
      </service>
    </serviceList>
  </device>
</root>
`, friendly, d.parent.uuid)
	w.Header().Set("Content-Type", "text/xml; charset=utf-8")
	w.Header().Set("Application-URL", fmt.Sprintf("http://%s:%d/apps/", d.parent.ip, d.parent.httpPort))
	_, _ = io.WriteString(w, body)
}

func (d *dlnaReceiver) handleDIALApp(w http.ResponseWriter, r *http.Request) {
	path := strings.TrimPrefix(r.URL.Path, "/apps/")
	parts := strings.Split(strings.Trim(path, "/"), "/")
	if len(parts) == 0 || parts[0] == "" {
		http.NotFound(w, r)
		return
	}
	appName := parts[0]
	if appName != "YouTube" && appName != "YouTubeMusic" {
		http.NotFound(w, r)
		return
	}
	w.Header().Set("Access-Control-Allow-Origin", "*")
	if r.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}
	switch r.Method {
	case http.MethodGet:
		state := "stopped"
		for _, s := range d.parent.listStreams() {
			if s.Protocol == "dial" && strings.EqualFold(s.Title, appName) {
				state = "running"
				break
			}
		}
		xmlResp := fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8"?>
<service xmlns="urn:dial-multiscreen-org:schemas:dial" dialVer="2.2">
  <name>%s</name>
  <options allowStop="true"/>
  <state>%s</state>
</service>`, html.EscapeString(appName), state)
		w.Header().Set("Content-Type", "application/xml; charset=utf-8")
		w.WriteHeader(http.StatusOK)
		_, _ = io.WriteString(w, xmlResp)

	case http.MethodPost:
		raw, _ := io.ReadAll(io.LimitReader(r.Body, 16*1024))
		payload := strings.TrimSpace(string(raw))
		sourceURL := ""
		title := appName
		for _, kv := range strings.Split(payload, "&") {
			if k, v, ok := strings.Cut(kv, "="); ok && k == "v" && v != "" {
				sourceURL = "https://www.youtube.com/watch?v=" + v
				title = appName + " (" + v + ")"
				break
			}
		}
		if sourceURL == "" {
			// Pairing-only DIAL launch (no video ID yet): acknowledge without creating a ghost empty stream.
			w.Header().Set("Location", fmt.Sprintf("http://%s:%d/apps/%s/run", d.parent.ip, d.parent.httpPort, appName))
			w.WriteHeader(http.StatusCreated)
			return
		}
		stream := &incomingStream{
			ID:          randomStreamID(),
			Protocol:    "dial",
			Kind:        "url",
			Title:       title,
			Sender:      senderHost(r),
			SourceURL:   sourceURL,
			ContentType: "video/mp4",
			Live:        false,
			CreatedAt:   time.Now(),
		}
		d.parent.setIncomingStream(stream)
		w.Header().Set("Location", fmt.Sprintf("http://%s:%d/apps/%s/run", d.parent.ip, d.parent.httpPort, appName))
		w.WriteHeader(http.StatusCreated)

	case http.MethodDelete:
		for _, s := range d.parent.listStreams() {
			if s.Protocol == "dial" {
				d.parent.clearIncomingStream(s.ID, "sender_stopped")
			}
		}
		w.WriteHeader(http.StatusOK)

	default:
		w.WriteHeader(http.StatusMethodNotAllowed)
	}
}

func (d *dlnaReceiver) handleAVTransportSCPD(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "text/xml; charset=utf-8")
	_, _ = io.WriteString(w, `<?xml version="1.0" encoding="UTF-8"?>
<scpd xmlns="urn:schemas-upnp-org:service-1-0">
  <specVersion><major>1</major><minor>0</minor></specVersion>
  <actionList>
    <action><name>SetAVTransportURI</name></action>
    <action><name>Play</name></action>
    <action><name>Pause</name></action>
    <action><name>Stop</name></action>
    <action><name>Seek</name></action>
    <action><name>GetTransportInfo</name></action>
    <action><name>GetPositionInfo</name></action>
    <action><name>GetMediaInfo</name></action>
    <action><name>GetCurrentTransportActions</name></action>
  </actionList>
  <serviceStateTable/>
</scpd>`)
}

func (d *dlnaReceiver) handleRenderingSCPD(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "text/xml; charset=utf-8")
	_, _ = io.WriteString(w, `<?xml version="1.0" encoding="UTF-8"?>
<scpd xmlns="urn:schemas-upnp-org:service-1-0">
  <specVersion><major>1</major><minor>0</minor></specVersion>
  <actionList>
    <action><name>GetVolume</name></action>
    <action><name>SetVolume</name></action>
    <action><name>GetMute</name></action>
    <action><name>SetMute</name></action>
  </actionList>
  <serviceStateTable/>
</scpd>`)
}

func (d *dlnaReceiver) handleConnectionSCPD(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "text/xml; charset=utf-8")
	_, _ = io.WriteString(w, `<?xml version="1.0" encoding="UTF-8"?>
<scpd xmlns="urn:schemas-upnp-org:service-1-0">
  <specVersion><major>1</major><minor>0</minor></specVersion>
  <actionList>
    <action><name>GetProtocolInfo</name></action>
    <action><name>GetCurrentConnectionIDs</name></action>
  </actionList>
  <serviceStateTable/>
</scpd>`)
}

func (d *dlnaReceiver) handleEventSub(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("SID", "uuid:"+d.parent.uuid)
	w.Header().Set("TIMEOUT", "Second-1800")
	w.WriteHeader(http.StatusOK)
}

func soapActionName(r *http.Request) string {
	hdr := strings.Trim(r.Header.Get("SOAPAction"), "\" ")
	if idx := strings.LastIndex(hdr, "#"); idx >= 0 {
		return hdr[idx+1:]
	}
	return hdr
}

func xmlTagValue(body, tag string) string {
	re := regexp.MustCompile(`(?is)<(?:[a-z0-9_]+:)?` + regexp.QuoteMeta(tag) + `(?:\s[^>]*)?>(.*?)</(?:[a-z0-9_]+:)?` + regexp.QuoteMeta(tag) + `>`)
	m := re.FindStringSubmatch(body)
	if len(m) < 2 {
		return ""
	}
	return strings.TrimSpace(html.UnescapeString(m[1]))
}

func writeSOAPResponse(w http.ResponseWriter, service, action, inner string) {
	resp := fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8"?>
<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" s:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/">
  <s:Body>
    <u:%sResponse xmlns:u="%s">%s</u:%sResponse>
  </s:Body>
</s:Envelope>`, action, service, inner, action)
	w.Header().Set("Content-Type", "text/xml; charset=utf-8")
	w.WriteHeader(http.StatusOK)
	_, _ = io.WriteString(w, resp)
}

func (d *dlnaReceiver) handleAVTransportControl(w http.ResponseWriter, r *http.Request) {
	const svc = "urn:schemas-upnp-org:service:AVTransport:1"
	action := soapActionName(r)
	rawBody, _ := io.ReadAll(io.LimitReader(r.Body, 256*1024))
	body := string(rawBody)

	switch action {
	case "SetAVTransportURI":
		uri := xmlTagValue(body, "CurrentURI")
		meta := xmlTagValue(body, "CurrentURIMetaData")
		d.mu.Lock()
		d.pendingURI = uri
		d.pendingMeta = meta
		d.currentURI = uri
		d.mu.Unlock()
		writeSOAPResponse(w, svc, action, "")

	case "Play":
		d.mu.Lock()
		uri := d.pendingURI
		meta := d.pendingMeta
		d.pendingURI = ""
		d.mu.Unlock()
		if uri != "" {
			title := extractDIDLTitle(meta)
			if title == "" {
				title = titleFromURL(uri, "DLNA Media")
			}
			ctype := guessMediaContentType(uri, "video/mp4")
			live := strings.HasSuffix(strings.ToLower(uri), ".m3u8") || strings.HasSuffix(strings.ToLower(uri), ".ts")
			stream := &incomingStream{
				ID:          randomStreamID(),
				Protocol:    "dlna",
				Kind:        "url",
				Title:       title,
				Sender:      senderHost(r),
				SourceURL:   uri,
				ContentType: ctype,
				Live:        live,
				CreatedAt:   time.Now(),
			}
			d.parent.setIncomingStream(stream)
		} else {
			d.parent.emitControl("play", nil)
		}
		writeSOAPResponse(w, svc, action, "")

	case "Pause":
		d.parent.emitControl("pause", nil)
		writeSOAPResponse(w, svc, action, "")

	case "Stop":
		d.parent.clearIncomingStream("", "sender_stopped")
		writeSOAPResponse(w, svc, action, "")

	case "Seek":
		target := xmlTagValue(body, "Target")
		if sec, ok := parseHMS(target); ok {
			d.parent.emitControl("seek", sec)
		}
		writeSOAPResponse(w, svc, action, "")

	case "GetTransportInfo":
		d.parent.mu.Lock()
		state := d.parent.playbackState
		d.parent.mu.Unlock()
		if state == "" {
			state = "STOPPED"
		}
		writeSOAPResponse(w, svc, action, fmt.Sprintf(
			"<CurrentTransportState>%s</CurrentTransportState><CurrentTransportStatus>OK</CurrentTransportStatus><CurrentSpeed>1</CurrentSpeed>",
			state))

	case "GetPositionInfo":
		d.mu.Lock()
		uri := d.currentURI
		d.mu.Unlock()
		d.parent.mu.Lock()
		pos, dur := d.parent.positionSec, d.parent.durationSec
		d.parent.mu.Unlock()
		writeSOAPResponse(w, svc, action, fmt.Sprintf(
			"<Track>1</Track><TrackDuration>%s</TrackDuration><TrackMetaData></TrackMetaData><TrackURI>%s</TrackURI><RelTime>%s</RelTime><AbsTime>%s</AbsTime><RelCount>0</RelCount><AbsCount>0</AbsCount>",
			formatHMS(dur), html.EscapeString(uri), formatHMS(pos), formatHMS(pos)))

	case "GetMediaInfo":
		d.mu.Lock()
		uri := d.currentURI
		d.mu.Unlock()
		writeSOAPResponse(w, svc, action, fmt.Sprintf(
			"<NrTracks>1</NrTracks><MediaDuration>00:00:00</MediaDuration><CurrentURI>%s</CurrentURI><CurrentURIMetaData></CurrentURIMetaData><PlayMedium>NETWORK</PlayMedium>",
			html.EscapeString(uri)))

	case "GetCurrentTransportActions":
		writeSOAPResponse(w, svc, action, "<Actions>Play,Pause,Stop,Seek</Actions>")

	default:
		writeSOAPResponse(w, svc, action, "")
	}
}

func (d *dlnaReceiver) handleRenderingControl(w http.ResponseWriter, r *http.Request) {
	const svc = "urn:schemas-upnp-org:service:RenderingControl:1"
	action := soapActionName(r)
	rawBody, _ := io.ReadAll(io.LimitReader(r.Body, 64*1024))
	body := string(rawBody)

	switch action {
	case "GetVolume":
		d.parent.mu.Lock()
		vol := d.parent.volume
		d.parent.mu.Unlock()
		writeSOAPResponse(w, svc, action, fmt.Sprintf("<CurrentVolume>%d</CurrentVolume>", vol))

	case "SetVolume":
		if v, err := strconv.Atoi(xmlTagValue(body, "DesiredVolume")); err == nil && v >= 0 && v <= 100 {
			d.parent.emitControl("volume", v)
		}
		writeSOAPResponse(w, svc, action, "")

	case "GetMute":
		d.parent.mu.Lock()
		muted := d.parent.muted
		d.parent.mu.Unlock()
		m := 0
		if muted {
			m = 1
		}
		writeSOAPResponse(w, svc, action, fmt.Sprintf("<CurrentMute>%d</CurrentMute>", m))

	case "SetMute":
		v := xmlTagValue(body, "DesiredMute")
		d.parent.emitControl("mute", v == "1" || strings.EqualFold(v, "true"))
		writeSOAPResponse(w, svc, action, "")

	default:
		writeSOAPResponse(w, svc, action, "")
	}
}

func (d *dlnaReceiver) handleConnectionControl(w http.ResponseWriter, r *http.Request) {
	const svc = "urn:schemas-upnp-org:service:ConnectionManager:1"
	action := soapActionName(r)
	switch action {
	case "GetProtocolInfo":
		sink := "http-get:*:video/mp4:*,http-get:*:video/mp2t:*,http-get:*:video/x-matroska:*,http-get:*:video/webm:*,http-get:*:application/vnd.apple.mpegurl:*,http-get:*:audio/mpeg:*,http-get:*:audio/mp4:*,http-get:*:audio/flac:*,http-get:*:image/jpeg:*,http-get:*:image/png:*"
		writeSOAPResponse(w, svc, action, "<Source></Source><Sink>"+sink+"</Sink>")
	case "GetCurrentConnectionIDs":
		writeSOAPResponse(w, svc, action, "<ConnectionIDs>0</ConnectionIDs>")
	default:
		writeSOAPResponse(w, svc, action, "")
	}
}

func extractDIDLTitle(meta string) string {
	if meta == "" {
		return ""
	}
	var doc struct {
		Item struct {
			Title string `xml:"title"`
		} `xml:"item"`
	}
	if err := xml.Unmarshal([]byte(meta), &doc); err == nil && strings.TrimSpace(doc.Item.Title) != "" {
		return strings.TrimSpace(doc.Item.Title)
	}
	return xmlTagValue(meta, "title")
}

func parseHMS(s string) (float64, bool) {
	parts := strings.Split(strings.TrimSpace(s), ":")
	if len(parts) != 3 {
		return 0, false
	}
	h, err1 := strconv.ParseFloat(parts[0], 64)
	m, err2 := strconv.ParseFloat(parts[1], 64)
	sec, err3 := strconv.ParseFloat(parts[2], 64)
	if err1 != nil || err2 != nil || err3 != nil {
		return 0, false
	}
	return h*3600 + m*60 + sec, true
}

func formatHMS(sec float64) string {
	if sec < 0 {
		sec = 0
	}
	total := int(sec)
	return fmt.Sprintf("%02d:%02d:%02d", total/3600, (total%3600)/60, total%60)
}
