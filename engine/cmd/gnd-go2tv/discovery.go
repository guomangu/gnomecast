package main

import (
	"bufio"
	"bytes"
	"context"
	"encoding/xml"
	"errors"
	"io"
	"net"
	"net/http"
	"net/url"
	"slices"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
	"unicode"
	"unicode/utf8"

	"github.com/miekg/dns"
	"go2tv.app/go2tv/v3/airplay"
	"golang.org/x/net/ipv4"
)

const renderer = "urn:schemas-upnp-org:device:MediaRenderer:"
const castService = "_googlecast._tcp.local."
const airService = "_airplay._tcp.local."

type route struct {
	Protocol    string `json:"protocol"`
	Device      string `json:"device"`
	Interface   string `json:"interface"`
	Location    string `json:"location"`
	Name        string `json:"name"`
	AudioOnly   bool   `json:"audio_only"`
	AirPlay1    bool   `json:"airplay1,omitempty"`
	AirPlay1HLS bool   `json:"airplay1_hls,omitempty"`
}
type announcement struct {
	route
	ttl uint32
}
type entry struct {
	route
	expires time.Time
}
type shelf map[[3]string]entry

func (s shelf) update(a announcement, now time.Time) message {
	key := [3]string{a.Protocol, a.Device, a.Interface}
	old, exists := s[key]
	kind := "device_added"
	if a.ttl == 0 {
		if !exists {
			return nil
		}
		delete(s, key)
		kind = "device_removed"
		a.route = old.route
	} else {
		if !exists && len(s) >= 256 {
			return nil
		}
		// Never revert a resolved DLNA friendly name back to its raw UUID on SSDP refresh.
		if exists && a.Protocol == "dlna" && a.Name == a.Device && old.route.Location == a.Location && old.route.Name != old.route.Device {
			a.Name = old.route.Name
		}
		s[key] = entry{a.route, now.Add(time.Duration(min(a.ttl, 3600)) * time.Second)}
		if exists {
			if old.route == a.route {
				return nil
			}
			kind = "device_changed"
		}
	}
	return message{"v": 1, "event": kind, "route": a.route}
}
func safeText(s string) bool {
	return len(s) > 0 && len(s) <= 512 && utf8.ValidString(s) && strings.IndexFunc(s, unicode.IsControl) < 0
}

// unescapeDNSLabel decodes DNS-SD decimal escapes (\032 -> ' ', UTF-8 byte
// sequences) and backslash escapes produced by miekg/dns.
func unescapeDNSLabel(s string) string {
	if !strings.ContainsRune(s, '\\') {
		return s
	}
	out := make([]byte, 0, len(s))
	for i := 0; i < len(s); i++ {
		if s[i] == '\\' && i+1 < len(s) {
			if i+3 < len(s) && s[i+1] >= '0' && s[i+1] <= '9' && s[i+2] >= '0' && s[i+2] <= '9' && s[i+3] >= '0' && s[i+3] <= '9' {
				v := int(s[i+1]-'0')*100 + int(s[i+2]-'0')*10 + int(s[i+3]-'0')
				if v <= 255 {
					out = append(out, byte(v))
					i += 3
					continue
				}
			}
			i++
			out = append(out, s[i])
			continue
		}
		out = append(out, s[i])
	}
	decoded := strings.TrimSpace(string(out))
	if safeText(decoded) {
		return decoded
	}
	return s
}

func parseUPnPFriendlyName(body []byte) string {
	var desc struct {
		Device struct {
			FriendlyName string `xml:"friendlyName"`
			ModelName    string `xml:"modelName"`
		} `xml:"device"`
	}
	if err := xml.Unmarshal(body, &desc); err != nil {
		return ""
	}
	if name := strings.TrimSpace(desc.Device.FriendlyName); safeText(name) {
		return name
	}
	if model := strings.TrimSpace(desc.Device.ModelName); safeText(model) {
		return model
	}
	return ""
}

func fetchDLNAName(ctx context.Context, loc string, expectedIP net.IP) string {
	u, err := url.Parse(loc)
	if err != nil || u.Scheme != "http" || u.User != nil {
		return ""
	}
	if expectedIP != nil && !expectedIP.Equal(net.ParseIP(u.Hostname())) {
		return ""
	}
	reqCtx, cancel := context.WithTimeout(ctx, 2*time.Second)
	defer cancel()
	req, err := http.NewRequestWithContext(reqCtx, http.MethodGet, loc, nil)
	if err != nil {
		return ""
	}
	client := &http.Client{
		Timeout: 2 * time.Second,
		CheckRedirect: func(*http.Request, []*http.Request) error {
			return http.ErrUseLastResponse
		},
	}
	resp, err := client.Do(req)
	if err != nil {
		return ""
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return ""
	}
	body, err := io.ReadAll(io.LimitReader(resp.Body, 64<<10))
	if err != nil {
		return ""
	}
	return parseUPnPFriendlyName(body)
}

func ssdp(packet []byte, source net.IP, iface string) []announcement {
	resp, err := http.ReadResponse(bufio.NewReader(bytes.NewReader(packet)), nil)
	if err != nil {
		return nil
	}
	defer resp.Body.Close()
	if resp.StatusCode != 200 || !strings.HasPrefix(resp.Header.Get("ST"), renderer) {
		return nil
	}
	if strings.Contains(resp.Header.Get("Server"), "Gnomecast/") {
		return nil
	}
	id, _, _ := strings.Cut(resp.Header.Get("USN"), "::")
	if !strings.HasPrefix(id, "uuid:") || len(id) <= 5 || !safeText(id) {
		return nil
	}
	loc := resp.Header.Get("Location")
	u, err := url.Parse(loc)
	if err != nil || !safeText(loc) || u.Scheme != "http" || u.User != nil || !source.Equal(net.ParseIP(u.Hostname())) {
		return nil
	}
	ttl := uint64(120)
	for _, part := range strings.Split(resp.Header.Get("Cache-Control"), ",") {
		k, v, _ := strings.Cut(strings.TrimSpace(part), "=")
		if strings.EqualFold(strings.TrimSpace(k), "max-age") {
			ttl, err = strconv.ParseUint(strings.TrimSpace(v), 10, 32)
			if err != nil {
				return nil
			}
		}
	}
	return []announcement{{route{Protocol: "dlna", Device: id, Interface: iface, Location: loc, Name: id}, uint32(ttl)}}
}

type fragment struct {
	srv               *dns.SRV
	txt               *dns.TXT
	first, expiry     time.Time
	conflict, removed bool
}
type fragments map[[3]string]*fragment

// Legacy /play does not perform AirPlay 2 pairing. Never use it to retry
// a rejected session. Treat malformed access-control hints as protected too.
func legacyProtected(fields map[string]string) bool {
	const required = airplay.FlagPINRequired | airplay.FlagPasswordRequired | airplay.FlagOneTimePairingRequired
	for _, key := range []string{"flags", "sf"} {
		if raw, ok := fields[key]; ok {
			flags, err := strconv.ParseUint(strings.TrimSpace(raw), 0, 64)
			if err != nil || flags&required != 0 {
				return true
			}
		}
	}
	for _, key := range []string{"pw", "acl", "act", "pin", "passwordrequired"} {
		if value, ok := fields[key]; ok {
			switch strings.ToLower(strings.TrimSpace(value)) {
			case "false", "no", "0":
			default:
				return true
			}
		}
	}
	return false
}

func mdns(packet []byte, source net.IP, iface string) []announcement {
	return make(fragments).merge(packet, source, iface, time.Now())
}

// Each probe owns one cache, accessed only by its receive loop.
func (cache fragments) merge(packet []byte, source net.IP, iface string, now time.Time) []announcement {
	var msg dns.Msg
	if msg.Unpack(packet) != nil || !msg.Response || msg.Truncated || msg.Rcode != dns.RcodeSuccess {
		return nil
	}
	for k, f := range cache {
		if now.Sub(f.first) >= 2*time.Second || !now.Before(f.expiry) {
			delete(cache, k)
		}
	}
	touched := map[[3]string]*fragment{}
	for _, rr := range append(msg.Answer, msg.Extra...) {
		h := rr.Header()
		if h.Class&0x7fff != dns.ClassINET {
			continue
		}
		name := strings.ToLower(h.Name)
		switch rec := rr.(type) {
		case *dns.PTR:
			if name != castService && name != airService || !strings.HasSuffix(strings.ToLower(rec.Ptr), "."+name) {
				continue
			}
			name = strings.ToLower(rec.Ptr)
		case *dns.TXT, *dns.SRV:
		default:
			continue
		}
		if !safeText(name) || !(strings.HasSuffix(name, "."+castService) || strings.HasSuffix(name, "."+airService)) {
			continue
		}
		k := [3]string{iface, source.String(), name}
		f := cache[k]
		if f == nil {
			if len(cache) >= 128 {
				continue
			}
			f = &fragment{first: now, expiry: now.Add(time.Hour)}
			cache[k] = f
		}
		touched[k] = f
		if h.Ttl == 0 {
			f.removed = true
		}
		if end := now.Add(time.Duration(h.Ttl) * time.Second); end.Before(f.expiry) {
			f.expiry = end
		}
		switch rec := rr.(type) {
		case *dns.TXT:
			if f.txt != nil && !slices.Equal(f.txt.Txt, rec.Txt) {
				f.conflict = true
			}
			f.txt = rec
		case *dns.SRV:
			if f.srv != nil && (f.srv.Port != rec.Port || !strings.EqualFold(f.srv.Target, rec.Target)) {
				f.conflict = true
			}
			f.srv = rec
		}
	}
	var found []announcement
	for k, f := range touched {
		if f.removed {
			delete(cache, k)
		}
		srv, txt, key := f.srv, f.txt, k[2]
		if srv == nil || txt == nil || srv.Port == 0 || srv.Target == "." {
			continue
		}
		fields := map[string]string{}
		for _, field := range txt.Txt {
			k, v, _ := strings.Cut(field, "=")
			k = strings.ToLower(strings.TrimSpace(k))
			if old, exists := fields[k]; exists && old != v {
				f.conflict = true
			}
			fields[k] = v
		}
		if fields["gnomecast"] == "1" || strings.EqualFold(fields["md"], "Gnomecast") {
			continue
		}
		r := route{Interface: iface, Location: net.JoinHostPort(source.String(), strconv.Itoa(int(srv.Port)))}
		switch {
		case strings.HasSuffix(key, "."+castService):
			r.Protocol = "cast"
			r.Device = fields["id"]
			r.Name = strings.TrimSpace(fields["fn"])
			if !safeText(r.Name) {
				r.Name = unescapeDNSLabel(srv.Hdr.Name[:len(key)-len(castService)-1])
			}
			ca, err := strconv.ParseUint(fields["ca"], 10, 32)
			r.AudioOnly = err == nil && ca&1 == 0
		case strings.HasSuffix(key, "."+airService):
			r.Protocol = "airplay"
			r.Device = fields["deviceid"]
			r.Name = unescapeDNSLabel(srv.Hdr.Name[:len(key)-len(airService)-1])
			info, err := airplay.ParseTXT(fields)
			if err == nil {
				switch info.Family() {
				case airplay.FamilyV2Audio, airplay.FamilyLegacyAudio:
					r.AudioOnly = true
				case airplay.FamilyLegacyVideo:
					if legacyProtected(fields) || info.Features.Has(airplay.FeatureSystemPairing) || info.Features.Has(airplay.FeatureHKAccessControl) {
						// Revoke a previously advertised open route instead of treating it as V2.
						if safeText(r.Device) {
							found = append(found, announcement{route: r, ttl: 0})
						}
						continue
					}
					r.AirPlay1 = true
					r.AirPlay1HLS = info.Features.Has(4)
				}
			}
		default:
			continue
		}
		if f.conflict || !safeText(r.Device) {
			continue
		}
		if !safeText(r.Name) {
			r.Name = r.Device
		}
		ttl := uint32((f.expiry.Sub(now) + time.Second - 1) / time.Second)
		found = append(found, announcement{r, ttl})
	}
	return found
}

type probe struct {
	conn interface {
		SetDeadline(time.Time) error
		WriteTo([]byte, *ipv4.ControlMessage, net.Addr) (int, error)
		ReadFrom([]byte) (int, *ipv4.ControlMessage, net.Addr, error)
		Close() error
	}
	index       int
	name        string
	destination *net.UDPAddr
	query       []byte
	decode      func([]byte, net.IP, string) []announcement
}

func openProbe(iface *net.Interface, ip net.IP, isDNS bool) (*probe, error) {
	sock, err := net.ListenUDP("udp4", &net.UDPAddr{IP: ip})
	if err != nil {
		return nil, err
	}
	c := ipv4.NewPacketConn(sock)
	if err = c.SetMulticastInterface(iface); err == nil {
		err = c.SetControlMessage(ipv4.FlagInterface, true)
	}
	if err != nil {
		c.Close()
		return nil, err
	}
	p := &probe{conn: c, index: iface.Index, name: iface.Name}
	if isDNS {
		p.destination = &net.UDPAddr{IP: net.IPv4(224, 0, 0, 251), Port: 5353}
		cache := make(fragments)
		p.decode = func(packet []byte, source net.IP, iface string) []announcement {
			return cache.merge(packet, source, iface, time.Now())
		}
		var m dns.Msg
		for _, name := range []string{castService, airService} {
			m.Question = append(m.Question, dns.Question{Name: name, Qtype: dns.TypePTR, Qclass: dns.ClassINET})
		}
		p.query, err = m.Pack()
		if err == nil {
			err = c.SetMulticastTTL(255)
		}
		if err != nil {
			c.Close()
			return nil, err
		}
	} else {
		p.destination = &net.UDPAddr{IP: net.IPv4(239, 255, 255, 250), Port: 1900}
		p.decode = ssdp
		p.query = []byte("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: " + renderer + "1\r\n\r\n")
	}
	return p, nil
}

// Each probe retries independently. The channel belongs to this discovery
// generation, so stopping a scan also discards its queued status changes.
func superviseProbe(ctx context.Context, iface, kind string, retry time.Duration, open func() (*probe, error), out chan<- announcement, status chan<- message) {
	lastState, lastCode := "", ""
	report := func(err error) {
		state, code := "active", ""
		switch {
		case errors.Is(err, syscall.EPERM):
			state, code = "blocked", "EPERM"
		case errors.Is(err, syscall.EACCES):
			state, code = "blocked", "EACCES"
		case err != nil:
			state, code = "unavailable", "IO"
		}
		if ctx.Err() != nil || state == lastState && code == lastCode {
			return
		}
		lastState, lastCode = state, code
		select {
		case status <- message{"v": 1, "event": "discovery_status", "interface": iface, "probe": kind, "state": state, "code": code}:
		case <-ctx.Done():
		}
	}
	if retry <= 0 {
		retry = time.Second
	}
	delay := retry
	readFailure := false
	for ctx.Err() == nil {
		p, err := open()
		if err == nil {
			closeSocket := sync.OnceFunc(func() { p.conn.Close() })
			interrupt := context.AfterFunc(ctx, closeSocket)
			err = p.listen(ctx, out, func(read bool) {
				// After a failed read, a successful write alone cannot prove recovery.
				if read {
					readFailure = false
					delay = retry
				}
				if !readFailure {
					report(nil)
				}
			}, &readFailure)
			interrupt()
			closeSocket()
		}
		if ctx.Err() != nil {
			return
		}
		report(err)
		select {
		case <-ctx.Done():
			return
		case <-time.After(delay):
		}
		delay = min(2*delay, 8*retry)
	}
}

func (p *probe) listen(ctx context.Context, out chan<- announcement, healthy func(bool), readFailure *bool) error {
	buf := make([]byte, 16385)
	var next time.Time
	for ctx.Err() == nil {
		if !time.Now().Before(next) {
			next = time.Now().Add(7 * time.Second)
			if err := p.conn.SetDeadline(next); err != nil {
				return err
			}
			if _, err := p.conn.WriteTo(p.query, nil, p.destination); err != nil {
				return err
			}
			healthy(false)
		}
		n, cm, addr, err := p.conn.ReadFrom(buf)
		if err != nil {
			var e net.Error
			if errors.As(err, &e) && e.Timeout() && !time.Now().Before(next) {
				healthy(true)
				continue
			}
			*readFailure = true
			return err
		}
		healthy(true)
		peer, ok := addr.(*net.UDPAddr)
		if !ok || n < 0 || n >= len(buf) || cm == nil || cm.IfIndex != p.index {
			continue
		}
		if peer.IP.IsLoopback() || peer.IP.IsMulticast() || peer.IP.IsUnspecified() {
			continue
		}
		for _, a := range p.decode(buf[:n], peer.IP, p.name) {
			select {
			case out <- a:
			case <-ctx.Done():
				return ctx.Err()
			}
		}
	}
	return ctx.Err()
}

func discover(ctx context.Context, name string) (<-chan announcement, <-chan message, func()) {
	interfaces, err := net.Interfaces()
	if err != nil {
		return nil, nil, nil
	}
	child, cancel := context.WithCancel(ctx)
	raw := make(chan announcement, 32)
	out := make(chan announcement, 32)
	status := make(chan message, 32)
	var group sync.WaitGroup
	count := 0
	for _, iface := range interfaces {
		if name != "" && iface.Name != name || iface.Flags&net.FlagLoopback != 0 ||
			iface.Flags&(net.FlagUp|net.FlagMulticast) != (net.FlagUp|net.FlagMulticast) {
			continue
		}
		addrs, _ := iface.Addrs()
		for _, addr := range addrs {
			ip, _, err := net.ParseCIDR(addr.String())
			if err != nil || ip.To4() == nil {
				continue
			}
			for _, kind := range []string{"mdns", "ssdp"} {
				count++
				group.Go(func() {
					superviseProbe(child, iface.Name, kind, 2*time.Second, func() (*probe, error) {
						return openProbe(&iface, ip, kind == "mdns")
					}, raw, status)
				})
			}
			break
		}
		if count >= 32 {
			break
		}
	}
	if count == 0 {
		cancel()
		return nil, nil, nil
	}
	// Resolve DLNA UPnP <friendlyName> asynchronously so devices display their
	// human-readable name instead of raw uuid:... identifiers.
	var nameMu sync.Mutex
	names := make(map[string]string)
	inFlight := make(map[string]bool)
	group.Go(func() {
		for {
			select {
			case <-child.Done():
				return
			case a := <-raw:
				if a.Protocol == "dlna" && a.ttl > 0 && a.Name == a.Device && a.Location != "" {
					nameMu.Lock()
					cached, hasCached := names[a.Location]
					busy := inFlight[a.Location]
					if !hasCached && !busy && len(names) < 256 {
						inFlight[a.Location] = true
						ann := a
						group.Go(func() {
							var expectedIP net.IP
							if u, err := url.Parse(ann.Location); err == nil {
								expectedIP = net.ParseIP(u.Hostname())
							}
							friendly := fetchDLNAName(child, ann.Location, expectedIP)
							nameMu.Lock()
							delete(inFlight, ann.Location)
							if friendly != "" && len(names) < 256 {
								names[ann.Location] = friendly
							}
							nameMu.Unlock()
							if friendly != "" {
								ann.Name = friendly
								select {
								case out <- ann:
								case <-child.Done():
								}
							}
						})
					}
					nameMu.Unlock()
					if hasCached && safeText(cached) {
						a.Name = cached
					}
				}
				select {
				case out <- a:
				case <-child.Done():
					return
				}
			}
		}
	})
	return out, status, func() { cancel(); group.Wait() }
}
