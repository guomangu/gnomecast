// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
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

type genaSub struct {
	sid      string
	callback string
	seq      uint32
}

type dlnaReceiver struct {
	parent *castReceiver

	mu          sync.Mutex
	pendingURI  string
	pendingMeta string
	currentURI  string
	currentMeta string
	streamID    string
	subs        map[string]*genaSub

	loungeMu      sync.Mutex
	loungeBaseURL string
	loungeApps    map[string]*youtubeLoungeSession

	ssdpConn *net.UDPConn
	stopOnce sync.Once
	stopCh   chan struct{}
}

func newDLNAReceiver(parent *castReceiver) *dlnaReceiver {
	return &dlnaReceiver{
		parent:     parent,
		subs:       make(map[string]*genaSub),
		loungeApps: make(map[string]*youtubeLoungeSession),
		stopCh:     make(chan struct{}),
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

func (d *dlnaReceiver) hostForRequest(r *http.Request) string {
	if r != nil && r.Host != "" {
		return r.Host
	}
	return fmt.Sprintf("%s:%d", d.parent.ip, d.parent.httpPort)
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
	if strings.EqualFold(st, "ssdp:all") {
		replyTargets = ssdpSearchTargets
	} else if strings.EqualFold(st, "urn:schemas-upnp-org:device:MediaRenderer:2") {
		replyTargets = []string{"urn:schemas-upnp-org:device:MediaRenderer:1"}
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
	// Pin outgoing SSDP reply socket to the receiver's LAN IPv4 so VPN / multi-homed
	// routing tables never transmit replies from the wrong interface.
	laddr := &net.UDPAddr{IP: net.ParseIP(d.parent.ip), Port: 0}
	replyConn, err := net.DialUDP("udp4", laddr, src)
	if err != nil {
		replyConn, err = net.DialUDP("udp4", nil, src)
		if err != nil {
			return
		}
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
			"SERVER: Linux/6.0 UPnP/1.0 Gnomecast/1.0\r\n"+
			"ST: %s\r\n"+
			"USN: %s\r\n"+
			"BOOTID.UPNP.ORG: 1\r\n"+
			"CONFIGID.UPNP.ORG: 1\r\n\r\n", date, loc, target, usn)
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
			"SERVER: Linux/6.0 UPnP/1.0 Gnomecast/1.0\r\n"+
			"USN: %s\r\n"+
			"BOOTID.UPNP.ORG: 1\r\n"+
			"CONFIGID.UPNP.ORG: 1\r\n\r\n", loc, nt, nts, usn)
		_, _ = conn.Write([]byte(msg))
	}
}

func (d *dlnaReceiver) Close() {
	d.stopOnce.Do(func() {
		close(d.stopCh)
		d.loungeMu.Lock()
		for _, sess := range d.loungeApps {
			sess.stop()
		}
		clear(d.loungeApps)
		d.loungeMu.Unlock()
		if d.ssdpConn != nil {
			d.sendSSDPNotify("ssdp:byebye")
			_ = d.ssdpConn.Close()
		}
	})
}

func (d *dlnaReceiver) getOrCreateLounge(appName string) *youtubeLoungeSession {
	d.loungeMu.Lock()
	defer d.loungeMu.Unlock()
	if s, ok := d.loungeApps[appName]; ok {
		return s
	}
	s := newYouTubeLoungeSession(d.parent, appName, d.loungeBaseURL)
	d.loungeApps[appName] = s
	return s
}

func (d *dlnaReceiver) handleDeviceXML(w http.ResponseWriter, r *http.Request) {
	friendly := html.EscapeString(d.parent.cfg.Name)
	host := d.hostForRequest(r)
	body := fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8"?>
<root xmlns="urn:schemas-upnp-org:device-1-0" xmlns:dlna="urn:schemas-dlna-org:device-1-0">
  <specVersion><major>1</major><minor>0</minor></specVersion>
  <device>
    <deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType>
    <friendlyName>%s</friendlyName>
    <manufacturer>Gnomecast</manufacturer>
    <modelDescription>Gnomecast Universal Cast Receiver</modelDescription>
    <modelName>Gnomecast</modelName>
    <modelNumber>1.0</modelNumber>
    <serialNumber>%s</serialNumber>
    <UDN>uuid:%s</UDN>
    <dlna:X_DLNADOC>DMR-1.50</dlna:X_DLNADOC>
    <presentationURL>http://%s/</presentationURL>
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
`, friendly, html.EscapeString(d.parent.deviceID), d.parent.uuid, html.EscapeString(host))
	w.Header().Set("Content-Type", "text/xml; charset=utf-8")
	w.Header().Set("Application-URL", fmt.Sprintf("http://%s/apps/", host))
	w.Header().Set("Application-DIAL-Version", "2.2")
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
	host := d.hostForRequest(r)
	w.Header().Set("Access-Control-Allow-Origin", "*")
	w.Header().Set("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS")
	if r.Method == http.MethodOptions {
		w.WriteHeader(http.StatusNoContent)
		return
	}

	switch r.Method {
	case http.MethodGet:
		sess := d.getOrCreateLounge(appName)
		running, screenID, loungeToken := sess.statusInfo()
		state := "stopped"
		linkTag := ""
		extraTag := ""
		if running {
			state = "running"
			linkTag = `  <link rel="run" href="run"/>` + "\n"
		}
		if screenID != "" {
			extraTag = fmt.Sprintf("  <additionalData>\n    <screenId>%s</screenId>\n", html.EscapeString(screenID))
			if loungeToken != "" {
				extraTag += fmt.Sprintf("    <loungeToken>%s</loungeToken>\n", html.EscapeString(loungeToken))
			}
			extraTag += "  </additionalData>\n"
		}
		xmlResp := fmt.Sprintf("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"+
			"<service xmlns=\"urn:dial-multiscreen-org:schemas:dial\" dialVer=\"2.2\">\n"+
			"  <name>%s</name>\n"+
			"  <options allowStop=\"true\"/>\n"+
			"  <state>%s</state>\n"+
			"%s%s</service>", html.EscapeString(appName), state, linkTag, extraTag)
		w.Header().Set("Content-Type", "application/xml; charset=utf-8")
		w.WriteHeader(http.StatusOK)
		_, _ = io.WriteString(w, xmlResp)

	case http.MethodPost:
		raw, _ := io.ReadAll(io.LimitReader(r.Body, 16*1024))
		payload := strings.TrimSpace(string(raw))
		sess := d.getOrCreateLounge(appName)
		_ = sess.launch(payload, senderHost(r))
		w.Header().Set("Location", fmt.Sprintf("http://%s/apps/%s/run", host, appName))
		w.WriteHeader(http.StatusCreated)

	case http.MethodDelete:
		d.loungeMu.Lock()
		sess := d.loungeApps[appName]
		d.loungeMu.Unlock()
		if sess != nil {
			sess.stop()
		}
		w.WriteHeader(http.StatusOK)

	default:
		w.WriteHeader(http.StatusMethodNotAllowed)
	}
}

type scpdArg struct {
	name string
	dir  string
	rel  string
}

type scpdAction struct {
	name string
	args []scpdArg
}

type scpdVar struct {
	name     string
	dataType string
	evented  bool
}

func renderSCPD(actions []scpdAction, vars []scpdVar) string {
	var b strings.Builder
	b.WriteString(`<?xml version="1.0" encoding="UTF-8"?>` + "\n")
	b.WriteString(`<scpd xmlns="urn:schemas-upnp-org:service-1-0"><specVersion><major>1</major><minor>0</minor></specVersion><actionList>`)
	for _, act := range actions {
		b.WriteString("<action><name>" + act.name + "</name>")
		if len(act.args) > 0 {
			b.WriteString("<argumentList>")
			for _, a := range act.args {
				b.WriteString("<argument><name>" + a.name + "</name><direction>" + a.dir + "</direction><relatedStateVariable>" + a.rel + "</relatedStateVariable></argument>")
			}
			b.WriteString("</argumentList>")
		}
		b.WriteString("</action>")
	}
	b.WriteString("</actionList><serviceStateTable>")
	for _, v := range vars {
		ev := "no"
		if v.evented {
			ev = "yes"
		}
		b.WriteString(`<stateVariable sendEvents="` + ev + `"><name>` + v.name + `</name><dataType>` + v.dataType + `</dataType></stateVariable>`)
	}
	b.WriteString("</serviceStateTable></scpd>")
	return b.String()
}

func (d *dlnaReceiver) handleAVTransportSCPD(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "text/xml; charset=utf-8")
	doc := renderSCPD([]scpdAction{
		{name: "SetAVTransportURI", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"CurrentURI", "in", "AVTransportURI"},
			{"CurrentURIMetaData", "in", "AVTransportURIMetaData"},
		}},
		{name: "SetNextAVTransportURI", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"NextURI", "in", "AVTransportURI"},
			{"NextURIMetaData", "in", "AVTransportURIMetaData"},
		}},
		{name: "Play", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"Speed", "in", "TransportPlaySpeed"},
		}},
		{name: "Pause", args: []scpdArg{{"InstanceID", "in", "A_ARG_TYPE_InstanceID"}}},
		{name: "Stop", args: []scpdArg{{"InstanceID", "in", "A_ARG_TYPE_InstanceID"}}},
		{name: "Seek", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"Unit", "in", "A_ARG_TYPE_SeekMode"},
			{"Target", "in", "A_ARG_TYPE_SeekTarget"},
		}},
		{name: "GetTransportInfo", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"CurrentTransportState", "out", "TransportState"},
			{"CurrentTransportStatus", "out", "TransportStatus"},
			{"CurrentSpeed", "out", "TransportPlaySpeed"},
		}},
		{name: "GetPositionInfo", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"Track", "out", "CurrentTrack"},
			{"TrackDuration", "out", "CurrentTrackDuration"},
			{"TrackMetaData", "out", "CurrentTrackMetaData"},
			{"TrackURI", "out", "CurrentTrackURI"},
			{"RelTime", "out", "RelativeTimePosition"},
			{"AbsTime", "out", "AbsoluteTimePosition"},
			{"RelCount", "out", "RelativeCounterPosition"},
			{"AbsCount", "out", "AbsoluteCounterPosition"},
		}},
		{name: "GetMediaInfo", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"NrTracks", "out", "NumberOfTracks"},
			{"MediaDuration", "out", "CurrentMediaDuration"},
			{"CurrentURI", "out", "AVTransportURI"},
			{"CurrentURIMetaData", "out", "AVTransportURIMetaData"},
			{"NextURI", "out", "AVTransportURI"},
			{"NextURIMetaData", "out", "AVTransportURIMetaData"},
			{"PlayMedium", "out", "PlaybackStorageMedium"},
			{"RecordMedium", "out", "PlaybackStorageMedium"},
			{"WriteStatus", "out", "PlaybackStorageMedium"},
		}},
		{name: "GetDeviceCapabilities", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"PlayMedia", "out", "PlaybackStorageMedium"},
			{"RecMedia", "out", "PlaybackStorageMedium"},
			{"RecQualityModes", "out", "PlaybackStorageMedium"},
		}},
		{name: "GetCurrentTransportActions", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"Actions", "out", "CurrentTransportActions"},
		}},
	}, []scpdVar{
		{"LastChange", "string", true},
		{"A_ARG_TYPE_InstanceID", "ui4", false},
		{"A_ARG_TYPE_SeekMode", "string", false},
		{"A_ARG_TYPE_SeekTarget", "string", false},
		{"AVTransportURI", "string", false},
		{"AVTransportURIMetaData", "string", false},
		{"TransportState", "string", false},
		{"TransportStatus", "string", false},
		{"TransportPlaySpeed", "string", false},
		{"CurrentTrack", "ui4", false},
		{"CurrentTrackDuration", "string", false},
		{"CurrentTrackMetaData", "string", false},
		{"CurrentTrackURI", "string", false},
		{"RelativeTimePosition", "string", false},
		{"AbsoluteTimePosition", "string", false},
		{"RelativeCounterPosition", "i4", false},
		{"AbsoluteCounterPosition", "i4", false},
		{"NumberOfTracks", "ui4", false},
		{"CurrentMediaDuration", "string", false},
		{"PlaybackStorageMedium", "string", false},
		{"CurrentTransportActions", "string", false},
	})
	_, _ = io.WriteString(w, doc)
}

func (d *dlnaReceiver) handleRenderingSCPD(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "text/xml; charset=utf-8")
	doc := renderSCPD([]scpdAction{
		{name: "GetVolume", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"Channel", "in", "A_ARG_TYPE_Channel"},
			{"CurrentVolume", "out", "Volume"},
		}},
		{name: "SetVolume", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"Channel", "in", "A_ARG_TYPE_Channel"},
			{"DesiredVolume", "in", "Volume"},
		}},
		{name: "GetMute", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"Channel", "in", "A_ARG_TYPE_Channel"},
			{"CurrentMute", "out", "Mute"},
		}},
		{name: "SetMute", args: []scpdArg{
			{"InstanceID", "in", "A_ARG_TYPE_InstanceID"},
			{"Channel", "in", "A_ARG_TYPE_Channel"},
			{"DesiredMute", "in", "Mute"},
		}},
	}, []scpdVar{
		{"LastChange", "string", true},
		{"A_ARG_TYPE_InstanceID", "ui4", false},
		{"A_ARG_TYPE_Channel", "string", false},
		{"Volume", "ui2", false},
		{"Mute", "boolean", false},
	})
	_, _ = io.WriteString(w, doc)
}

func (d *dlnaReceiver) handleConnectionSCPD(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "text/xml; charset=utf-8")
	doc := renderSCPD([]scpdAction{
		{name: "GetProtocolInfo", args: []scpdArg{
			{"Source", "out", "SourceProtocolInfo"},
			{"Sink", "out", "SinkProtocolInfo"},
		}},
		{name: "GetCurrentConnectionIDs", args: []scpdArg{
			{"ConnectionIDs", "out", "CurrentConnectionIDs"},
		}},
		{name: "GetCurrentConnectionInfo", args: []scpdArg{
			{"ConnectionID", "in", "A_ARG_TYPE_ConnectionID"},
			{"RcsID", "out", "A_ARG_TYPE_RcsID"},
			{"AVTransportID", "out", "A_ARG_TYPE_AVTransportID"},
			{"ProtocolInfo", "out", "A_ARG_TYPE_ProtocolInfo"},
			{"PeerConnectionManager", "out", "A_ARG_TYPE_ConnectionManager"},
			{"PeerConnectionID", "out", "A_ARG_TYPE_ConnectionID"},
			{"Direction", "out", "A_ARG_TYPE_Direction"},
			{"Status", "out", "A_ARG_TYPE_ConnectionStatus"},
		}},
	}, []scpdVar{
		{"SourceProtocolInfo", "string", true},
		{"SinkProtocolInfo", "string", true},
		{"CurrentConnectionIDs", "string", true},
		{"A_ARG_TYPE_ConnectionID", "i4", false},
		{"A_ARG_TYPE_RcsID", "i4", false},
		{"A_ARG_TYPE_AVTransportID", "i4", false},
		{"A_ARG_TYPE_ProtocolInfo", "string", false},
		{"A_ARG_TYPE_ConnectionManager", "string", false},
		{"A_ARG_TYPE_Direction", "string", false},
		{"A_ARG_TYPE_ConnectionStatus", "string", false},
	})
	_, _ = io.WriteString(w, doc)
}

func extractCallbackURL(hdr string) string {
	s := strings.TrimSpace(hdr)
	if start := strings.IndexByte(s, '<'); start >= 0 {
		if end := strings.IndexByte(s[start+1:], '>'); end > 0 {
			return strings.TrimSpace(s[start+1 : start+1+end])
		}
	}
	return ""
}

func (d *dlnaReceiver) handleEventSub(w http.ResponseWriter, r *http.Request) {
	if strings.EqualFold(r.Method, "UNSUBSCRIBE") {
		sid := strings.TrimSpace(r.Header.Get("SID"))
		d.mu.Lock()
		delete(d.subs, sid)
		d.mu.Unlock()
		w.WriteHeader(http.StatusOK)
		return
	}
	sid := strings.TrimSpace(r.Header.Get("SID"))
	cb := extractCallbackURL(r.Header.Get("CALLBACK"))
	if sid == "" {
		sid = "uuid:" + randomStreamID()
	}
	var sub *genaSub
	d.mu.Lock()
	if existing, ok := d.subs[sid]; ok {
		sub = existing
	} else if cb != "" && len(d.subs) < 32 {
		sub = &genaSub{sid: sid, callback: cb}
		d.subs[sid] = sub
	}
	d.mu.Unlock()

	w.Header().Set("SID", sid)
	w.Header().Set("TIMEOUT", "Second-1800")
	w.WriteHeader(http.StatusOK)

	if sub != nil && cb != "" {
		go d.sendGENANotify(sub)
	}
}

func (d *dlnaReceiver) notifyAllGENA() {
	d.mu.Lock()
	list := make([]*genaSub, 0, len(d.subs))
	for _, s := range d.subs {
		list = append(list, s)
	}
	d.mu.Unlock()
	for _, s := range list {
		go d.sendGENANotify(s)
	}
}

func (d *dlnaReceiver) sendGENANotify(sub *genaSub) {
	if sub == nil || sub.callback == "" {
		return
	}
	d.parent.mu.Lock()
	state := d.parent.playbackState
	d.parent.mu.Unlock()
	if state == "" {
		state = "STOPPED"
	}
	d.mu.Lock()
	uri := d.currentURI
	seq := sub.seq
	sub.seq++
	d.mu.Unlock()

	lastChange := fmt.Sprintf(`<Event xmlns="urn:schemas-upnp-org:metadata-1-0/AVT/"><InstanceID val="0"><TransportState val="%s"/><TransportStatus val="OK"/><AVTransportURI val="%s"/><CurrentTransportActions val="Play,Pause,Stop,Seek"/></InstanceID></Event>`,
		html.EscapeString(state), html.EscapeString(uri))
	body := fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8"?><e:propertyset xmlns:e="urn:schemas-upnp-org:event-1-0"><e:property><LastChange>%s</LastChange></e:property></e:propertyset>`,
		html.EscapeString(lastChange))

	ctx, cancel := context.WithTimeout(d.parent.ctx, 3*time.Second)
	defer cancel()
	req, err := http.NewRequestWithContext(ctx, "NOTIFY", sub.callback, strings.NewReader(body))
	if err != nil {
		return
	}
	req.Header.Set("Content-Type", "text/xml; charset=utf-8")
	req.Header.Set("NT", "upnp:event")
	req.Header.Set("NTS", "upnp:propchange")
	req.Header.Set("SID", sub.sid)
	req.Header.Set("SEQ", strconv.FormatUint(uint64(seq), 10))
	resp, err := (&http.Client{Timeout: 3 * time.Second}).Do(req)
	if err == nil {
		_, _ = io.Copy(io.Discard, resp.Body)
		resp.Body.Close()
	}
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

var didlProtoMIME = regexp.MustCompile(`(?i)protocolInfo="[^"]*:([^:"]+/[^:"]+):`)

func extractDIDLMIME(meta string) string {
	if meta == "" {
		return ""
	}
	if m := didlProtoMIME.FindStringSubmatch(meta); len(m) >= 2 {
		ct := strings.TrimSpace(m[1])
		if ct != "" && ct != "*" && ct != "*/*" {
			return ct
		}
	}
	return ""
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
		d.currentMeta = meta
		d.mu.Unlock()
		d.parent.emitLog("dlna", fmt.Sprintf("SetAVTransportURI depuis %s", senderHost(r)))
		writeSOAPResponse(w, svc, action, "")

	case "SetNextAVTransportURI":
		writeSOAPResponse(w, svc, action, "")

	case "Play":
		d.mu.Lock()
		uri := d.pendingURI
		meta := d.pendingMeta
		d.pendingURI = ""
		prevID := d.streamID
		d.mu.Unlock()
		if uri != "" {
			title := extractDIDLTitle(meta)
			if title == "" {
				title = titleFromURL(uri, "DLNA Media")
			}
			ctype := extractDIDLMIME(meta)
			if ctype == "" {
				ctype = guessMediaContentType(uri, "video/mp4")
			}
			lowURI := strings.ToLower(uri)
			live := strings.Contains(lowURI, ".m3u8") || strings.HasSuffix(lowURI, ".ts") || strings.Contains(strings.ToLower(ctype), "mp2t")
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
			if prevID != "" {
				d.parent.clearIncomingStream(prevID, "replaced")
			}
			d.mu.Lock()
			d.streamID = stream.ID
			d.mu.Unlock()
			d.parent.emitLog("dlna", fmt.Sprintf("Lecture DLNA: %s (%s)", title, ctype))
			d.parent.setIncomingStream(stream)
		} else {
			d.parent.emitControl("play", nil)
		}
		d.notifyAllGENA()
		writeSOAPResponse(w, svc, action, "")

	case "Pause":
		d.parent.emitControl("pause", nil)
		d.notifyAllGENA()
		writeSOAPResponse(w, svc, action, "")

	case "Stop":
		d.mu.Lock()
		sid := d.streamID
		d.streamID = ""
		d.pendingURI = ""
		d.mu.Unlock()
		if sid != "" {
			d.parent.clearIncomingStream(sid, "sender_stopped")
		} else {
			d.parent.clearIncomingStream("", "sender_stopped")
		}
		d.notifyAllGENA()
		writeSOAPResponse(w, svc, action, "")

	case "Seek":
		target := xmlTagValue(body, "Target")
		if sec, ok := parseHMS(target); ok {
			d.parent.emitControl("seek", sec)
		}
		writeSOAPResponse(w, svc, action, "")

	case "GetTransportInfo":
		d.mu.Lock()
		hasDLNA := d.streamID != ""
		d.mu.Unlock()
		d.parent.mu.Lock()
		state := d.parent.playbackState
		d.parent.mu.Unlock()
		if !hasDLNA || state == "" {
			state = "STOPPED"
		}
		writeSOAPResponse(w, svc, action, fmt.Sprintf(
			"<CurrentTransportState>%s</CurrentTransportState><CurrentTransportStatus>OK</CurrentTransportStatus><CurrentSpeed>1</CurrentSpeed>",
			state))

	case "GetPositionInfo":
		d.mu.Lock()
		uri := d.currentURI
		meta := d.currentMeta
		d.mu.Unlock()
		d.parent.mu.Lock()
		pos, dur := d.parent.positionSec, d.parent.durationSec
		d.parent.mu.Unlock()
		writeSOAPResponse(w, svc, action, fmt.Sprintf(
			"<Track>1</Track><TrackDuration>%s</TrackDuration><TrackMetaData>%s</TrackMetaData><TrackURI>%s</TrackURI><RelTime>%s</RelTime><AbsTime>%s</AbsTime><RelCount>0</RelCount><AbsCount>0</AbsCount>",
			formatHMS(dur), html.EscapeString(meta), html.EscapeString(uri), formatHMS(pos), formatHMS(pos)))

	case "GetMediaInfo":
		d.mu.Lock()
		uri := d.currentURI
		meta := d.currentMeta
		d.mu.Unlock()
		writeSOAPResponse(w, svc, action, fmt.Sprintf(
			"<NrTracks>1</NrTracks><MediaDuration>00:00:00</MediaDuration><CurrentURI>%s</CurrentURI><CurrentURIMetaData>%s</CurrentURIMetaData><NextURI></NextURI><NextURIMetaData></NextURIMetaData><PlayMedium>NETWORK</PlayMedium><RecordMedium>NOT_IMPLEMENTED</RecordMedium><WriteStatus>NOT_IMPLEMENTED</WriteStatus>",
			html.EscapeString(uri), html.EscapeString(meta)))

	case "GetDeviceCapabilities":
		writeSOAPResponse(w, svc, action, "<PlayMedia>NETWORK</PlayMedia><RecMedia>NOT_IMPLEMENTED</RecMedia><RecQualityModes>NOT_IMPLEMENTED</RecQualityModes>")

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
		sink := strings.Join([]string{
			"http-get:*:video/mp4:*",
			"http-get:*:video/mp2t:*",
			"http-get:*:video/x-matroska:*",
			"http-get:*:video/webm:*",
			"http-get:*:video/mpeg:*",
			"http-get:*:video/quicktime:*",
			"http-get:*:application/vnd.apple.mpegurl:*",
			"http-get:*:audio/mpeg:*",
			"http-get:*:audio/mp4:*",
			"http-get:*:audio/aac:*",
			"http-get:*:audio/flac:*",
			"http-get:*:audio/ogg:*",
			"http-get:*:audio/wav:*",
			"http-get:*:image/jpeg:*",
			"http-get:*:image/png:*",
		}, ",")
		writeSOAPResponse(w, svc, action, "<Source></Source><Sink>"+sink+"</Sink>")
	case "GetCurrentConnectionIDs":
		writeSOAPResponse(w, svc, action, "<ConnectionIDs>0</ConnectionIDs>")
	case "GetCurrentConnectionInfo":
		writeSOAPResponse(w, svc, action, "<RcsID>0</RcsID><AVTransportID>0</AVTransportID><ProtocolInfo></ProtocolInfo><PeerConnectionManager></PeerConnectionManager><PeerConnectionID>-1</PeerConnectionID><Direction>Input</Direction><Status>OK</Status>")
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
