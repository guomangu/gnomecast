package main

import (
	"github.com/miekg/dns"
	"net"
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
