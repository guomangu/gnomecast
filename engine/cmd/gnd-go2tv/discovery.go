package main

import (
	"bufio"
	"bytes"
	"context"
	"net"
	"net/http"
	"net/url"
	"slices"
	"strconv"
	"strings"
	"sync"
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
	Protocol  string `json:"protocol"`
	Device    string `json:"device"`
	Interface string `json:"interface"`
	Location  string `json:"location"`
	Name      string `json:"name"`
	AudioOnly bool   `json:"audio_only"`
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

func ssdp(packet []byte, source net.IP, iface string) []announcement {
	resp, err := http.ReadResponse(bufio.NewReader(bytes.NewReader(packet)), nil)
	if err != nil {
		return nil
	}
	defer resp.Body.Close()
	if resp.StatusCode != 200 || !strings.HasPrefix(resp.Header.Get("ST"), renderer) {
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
	return []announcement{{route{"dlna", id, iface, loc, id, false}, uint32(ttl)}}
}

type fragment struct {
	srv               *dns.SRV
	txt               *dns.TXT
	first, expiry     time.Time
	conflict, removed bool
}
type fragments map[[3]string]*fragment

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
		if f.conflict || srv == nil || txt == nil || srv.Port == 0 || srv.Target == "." {
			continue
		}
		fields := map[string]string{}
		for _, field := range txt.Txt {
			k, v, _ := strings.Cut(field, "=")
			k = strings.ToLower(k)
			if old, exists := fields[k]; exists && old != v {
				f.conflict = true
			}
			fields[k] = v
		}
		r := route{Interface: iface, Location: net.JoinHostPort(source.String(), strconv.Itoa(int(srv.Port)))}
		switch {
		case strings.HasSuffix(key, "."+castService):
			r.Protocol = "cast"
			r.Device = fields["id"]
			r.Name = fields["fn"]
			ca, err := strconv.ParseUint(fields["ca"], 10, 32)
			r.AudioOnly = err == nil && ca&1 == 0
		case strings.HasSuffix(key, "."+airService):
			r.Protocol = "airplay"
			r.Device = fields["deviceid"]
			r.Name = srv.Hdr.Name[:len(key)-len(airService)-1]
			info, err := airplay.ParseTXT(fields)
			r.AudioOnly = err == nil && info.Family() == airplay.FamilyV2Audio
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
	conn        *ipv4.PacketConn
	index       int
	name        string
	destination *net.UDPAddr
	query       []byte
	decode      func([]byte, net.IP, string) []announcement
}

func openProbe(iface *net.Interface, ip net.IP, isDNS bool) *probe {
	sock, err := net.ListenUDP("udp4", &net.UDPAddr{IP: ip})
	if err != nil {
		return nil
	}
	c := ipv4.NewPacketConn(sock)
	if c.SetMulticastInterface(iface) != nil || c.SetControlMessage(ipv4.FlagInterface, true) != nil {
		c.Close()
		return nil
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
		if err != nil || c.SetMulticastTTL(255) != nil {
			c.Close()
			return nil
		}
	} else {
		p.destination = &net.UDPAddr{IP: net.IPv4(239, 255, 255, 250), Port: 1900}
		p.decode = ssdp
		p.query = []byte("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: " + renderer + "1\r\n\r\n")
	}
	return p
}

func (p *probe) listen(ctx context.Context, out chan<- announcement) {
	defer p.conn.Close()
	buf := make([]byte, 16385)
	var next time.Time
	for ctx.Err() == nil {
		if !time.Now().Before(next) {
			next = time.Now().Add(7 * time.Second)
			p.conn.SetDeadline(next)
			if _, err := p.conn.WriteTo(p.query, nil, p.destination); err != nil {
				return
			}
		}
		n, cm, addr, err := p.conn.ReadFrom(buf)
		if err != nil {
			if e, ok := err.(net.Error); ok && e.Timeout() {
				continue
			}
			return
		}
		if n >= len(buf) || cm == nil || cm.IfIndex != p.index {
			continue
		}
		peer := addr.(*net.UDPAddr)
		if peer.IP.IsLoopback() || peer.IP.IsMulticast() || peer.IP.IsUnspecified() {
			continue
		}
		for _, a := range p.decode(buf[:n], peer.IP, p.name) {
			select {
			case out <- a:
			case <-ctx.Done():
				return
			}
		}
	}
}

func discover(ctx context.Context, name string) (<-chan announcement, func()) {
	interfaces, err := net.Interfaces()
	if err != nil {
		return nil, nil
	}
	var probes []*probe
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
			for _, isDNS := range []bool{true, false} {
				if p := openProbe(&iface, ip, isDNS); p != nil {
					probes = append(probes, p)
				}
			}
			break
		}
		if len(probes) >= 32 {
			break
		}
	}
	if len(probes) == 0 {
		return nil, nil
	}
	child, cancel := context.WithCancel(ctx)
	out := make(chan announcement, 32)
	var group sync.WaitGroup
	for _, p := range probes {
		group.Go(func() { p.listen(child, out) })
	}
	return out, func() {
		cancel()
		for _, p := range probes {
			p.conn.Close()
		}
		group.Wait()
	}
}
