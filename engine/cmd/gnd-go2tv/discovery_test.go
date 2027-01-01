package main

import (
	"context"
	"github.com/miekg/dns"
	"net"
	"net/http"
	"net/http/httptest"
	"testing"
	"time"
)

func TestSSDPLease(t *testing.T) {
	raw := []byte("HTTP/1.1 200 OK\r\nST: " + renderer + "1\r\nUSN: uuid:test::" + renderer + "1\r\nLOCATION: http://192.0.2.1:9000/d.xml\r\nCACHE-CONTROL: max-age=30\r\n\r\n")
	if len(ssdp(raw, net.ParseIP("192.0.2.2"), "en0")) != 0 {
		t.Fatal("accepted different host")
	}
	list := ssdp(raw, net.ParseIP("192.0.2.1"), "en0")
	if len(list) != 1 || list[0].ttl != 30 || list[0].Device != "uuid:test" {
		t.Fatal(list)
	}
	a := list[0]
	cache := make(shelf)
	now := time.Unix(0, 0)
	if cache.update(a, now)["event"] != "device_added" || cache.update(a, now) != nil {
		t.Fatal(cache)
	}
	a.Name = "new"
	if cache.update(a, now)["event"] != "device_changed" {
		t.Fatal(cache)
	}
	a.Interface = "en1"
	if cache.update(a, now)["event"] != "device_added" {
		t.Fatal(cache)
	}
	a.ttl = 0
	if cache.update(a, now)["event"] != "device_removed" || len(cache) != 1 {
		t.Fatal(cache)
	}
}

func TestMDNSIdentity(t *testing.T) {
	for _, tc := range []struct{ service, protocol, key string }{{castService, "cast", "id"}, {airService, "airplay", "deviceid"}} {
		name := "TV." + tc.service
		msg := dns.Msg{}
		msg.Response = true
		msg.Answer = []dns.RR{&dns.PTR{Hdr: dns.RR_Header{Name: tc.service, Rrtype: dns.TypePTR, Class: 1, Ttl: 7}, Ptr: name}}
		msg.Extra = []dns.RR{
			&dns.SRV{Hdr: dns.RR_Header{Name: name, Rrtype: dns.TypeSRV, Class: 1, Ttl: 60}, Port: 8009, Target: "tv.local."},
			&dns.TXT{Hdr: dns.RR_Header{Name: name, Rrtype: dns.TypeTXT, Class: 1, Ttl: 90}, Txt: []string{tc.key + "=A0b", "fn=TV", "ca=4"}},
		}
		raw, err := msg.Pack()
		if err != nil {
			t.Fatal(err)
		}
		found := mdns(raw, net.ParseIP("192.0.2.1"), "en1")
		if len(found) != 1 || found[0].Device != "A0b" || found[0].Protocol != tc.protocol || found[0].ttl != 7 || found[0].Location != "192.0.2.1:8009" || found[0].AudioOnly != (tc.protocol == "cast") {
			t.Fatal(found)
		}
	}
}

func TestSplitRecords(t *testing.T) {
	packet := func(rr dns.RR) []byte {
		msg := dns.Msg{Answer: []dns.RR{rr}}
		msg.Response = true
		raw, err := msg.Pack()
		if err != nil {
			t.Fatal(err)
		}
		return raw
	}
	name := "Room." + castService
	txt := &dns.TXT{Hdr: dns.RR_Header{Name: name, Rrtype: dns.TypeTXT, Class: 1, Ttl: 12}, Txt: []string{"id=one"}}
	srv := &dns.SRV{Hdr: dns.RR_Header{Name: name, Rrtype: dns.TypeSRV, Class: 1, Ttl: 60}, Port: 8009, Target: "room.local."}
	now := time.Unix(0, 0)
	ip := net.ParseIP("192.0.2.1")
	c := make(fragments)
	c.merge(packet(txt), ip, "en0", now)
	if len(c.merge(packet(srv), ip, "en1", now)) != 0 || len(c.merge(packet(srv), net.ParseIP("192.0.2.2"), "en0", now)) != 0 {
		t.Fatal("cross-route merge")
	}
	got := c.merge(packet(srv), ip, "en0", now.Add(time.Second))
	if len(got) != 1 || got[0].ttl != 11 {
		t.Fatal(got)
	}
	srv.Hdr.Ttl = 0
	got = c.merge(packet(srv), ip, "en0", now.Add(time.Second))
	if len(got) != 1 || got[0].ttl != 0 {
		t.Fatal("missing goodbye", got)
	}
	srv.Hdr.Ttl = 60
	clear(c)
	c.merge(packet(srv), ip, "en0", now)
	if len(c.merge(packet(txt), ip, "en0", now.Add(3*time.Second))) != 0 {
		t.Fatal("late fragment")
	}
	clear(c)
	c.merge(packet(txt), ip, "en0", now)
	txt.Txt = []string{"id=two"}
	c.merge(packet(txt), ip, "en0", now)
	if len(c.merge(packet(srv), ip, "en0", now)) != 0 {
		t.Fatal("ambiguous identity")
	}
}

func legacyPacket(t *testing.T, fields ...string) []byte {
	t.Helper()
	name := "Salon." + airService
	msg := dns.Msg{MsgHdr: dns.MsgHdr{Response: true}, Answer: []dns.RR{
		&dns.SRV{Hdr: dns.RR_Header{Name: name, Rrtype: dns.TypeSRV, Class: 1, Ttl: 90}, Port: 7000, Target: "tv.local."},
		&dns.TXT{Hdr: dns.RR_Header{Name: name, Rrtype: dns.TypeTXT, Class: 1, Ttl: 90}, Txt: append([]string{"deviceid=synthetic"}, fields...)},
	}}
	data, err := msg.Pack()
	if err != nil {
		t.Fatal(err)
	}
	return data
}

func TestAirPlayFamilies(t *testing.T) {
	for _, tc := range []struct {
		name               string
		fields             []string
		legacy, hls, audio bool
	}{
		{"freebox", []string{"features=0x12BFFEBB", "flags=0x44", "vv=2", "model=AppleTV3,2", "srcvers=220.68"}, true, true, false},
		{"legacy-no-hls", []string{"features=0x1"}, true, false, false},
		{"mixed-v2", []string{"features=0x11,0x10000", "flags=0x8"}, false, false, false},
		{"speaker", []string{"features=0x200,0x40"}, false, false, true},
		{"legacy-speaker", []string{"features=0x200"}, false, false, true},
		{"missing", nil, false, false, false},
		{"invalid", []string{"features=bad!"}, false, false, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			list := mdns(legacyPacket(t, tc.fields...), net.ParseIP("192.0.2.2"), "test0")
			if len(list) != 1 {
				t.Fatal(list)
			}
			a := list[0]
			if a.ttl == 0 || a.Location != "192.0.2.2:7000" || a.AirPlay1 != tc.legacy || a.AirPlay1HLS != tc.hls || a.AudioOnly != tc.audio {
				t.Fatal(a)
			}
		})
	}
}

func TestProtectedAirPlayWithdraws(t *testing.T) {
	for _, protection := range []string{"flags=0x8", "sf=0x80", "flags=0x200", "flags=bad", "pw=true", "acl=1", "act=2", "pin=1"} {
		t.Run(protection, func(t *testing.T) {
			cache := make(shelf)
			now := time.Unix(100, 0)
			fragmentsCache := make(fragments)
			for i, raw := range [][]byte{legacyPacket(t, "features=0x11"), legacyPacket(t, "features=0x11", protection)} {
				list := fragmentsCache.merge(raw, net.ParseIP("192.0.2.2"), "test0", now)
				if len(list) != 1 {
					t.Fatal(list)
				}
				if event := cache.update(list[0], now)["event"]; event != []string{"device_added", "device_removed"}[i] {
					t.Fatal(event)
				}
			}
			if len(cache) != 0 {
				t.Fatal("protected route remained selectable")
			}
		})
	}
}

func TestFriendlyNameResolution(t *testing.T) {
	if got := unescapeDNSLabel(`Freebox\032Player\032Salon`); got != "Freebox Player Salon" {
		t.Fatalf("unescapeDNSLabel = %q", got)
	}
	if got := unescapeDNSLabel(`T\195\169l\195\169vision`); got != "Télévision" {
		t.Fatalf("unescapeDNSLabel UTF-8 = %q", got)
	}

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/xml")
		_, _ = w.Write([]byte(`<?xml version="1.0"?><root><device><friendlyName>  Freebox Player  </friendlyName><modelName>FBX6</modelName></device></root>`))
	}))
	defer srv.Close()

	if got := fetchDLNAName(context.Background(), srv.URL, net.ParseIP("127.0.0.1")); got != "Freebox Player" {
		t.Fatalf("fetchDLNAName = %q", got)
	}
	if got := fetchDLNAName(context.Background(), srv.URL, net.ParseIP("192.0.2.99")); got != "" {
		t.Fatalf("fetchDLNAName accepted wrong host: %q", got)
	}

	// Verify shelf preserves resolved friendly name when a periodic SSDP refresh arrives with raw UUID.
	cache := make(shelf)
	now := time.Unix(100, 0)
	base := announcement{route: route{Protocol: "dlna", Device: "uuid:abc", Interface: "en0", Location: srv.URL, Name: "uuid:abc"}, ttl: 60}
	if ev := cache.update(base, now); ev == nil || ev["event"] != "device_added" {
		t.Fatalf("expected device_added, got %v", ev)
	}
	named := base
	named.Name = "Freebox Player"
	if ev := cache.update(named, now); ev == nil || ev["event"] != "device_changed" {
		t.Fatalf("expected device_changed, got %v", ev)
	}
	if ev := cache.update(base, now.Add(5*time.Second)); ev != nil {
		t.Fatalf("SSDP refresh reverted friendly name: %v", ev)
	}
}
