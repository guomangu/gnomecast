package main

import (
	"context"
	"errors"
	"net"
	"net/netip"
	"net/url"
	"strconv"
	"time"
)

var errRoute = errors.New("unsupported receiver route")

func destination(r route) (netip.AddrPort, error) {
	if (r.AirPlay1 && (r.Protocol != "airplay" || r.AudioOnly)) || (r.AirPlay1HLS && !r.AirPlay1) {
		return netip.AddrPort{}, errRoute
	}
	host := r.Location
	switch r.Protocol {
	case "dlna":
		u, err := url.Parse(host)
		if err != nil || u.Scheme != "http" || u.User != nil || u.Fragment != "" {
			return netip.AddrPort{}, errRoute
		}
		host = u.Host
		if u.Port() == "" {
			host += ":80"
		}
	case "cast", "airplay":
		if !safeText(r.Device) {
			return netip.AddrPort{}, errRoute
		}
	default:
		return netip.AddrPort{}, errRoute
	}
	dst, err := netip.ParseAddrPort(host)
	ip := dst.Addr()
	if err != nil || !ip.Is4() || dst.Port() == 0 {
		return netip.AddrPort{}, errRoute
	}
	if ip.String() == "127.0.0.1" && (r.Interface == "" || r.Interface == "lo") {
		return dst, nil
	}
	if !(ip.IsPrivate() || ip.IsLinkLocalUnicast()) || !safeText(r.Interface) || !safeText(r.Device) {
		return netip.AddrPort{}, errRoute
	}
	return dst, nil
}

// A UDP connect asks the kernel for its preferred source without sending data.
func sourceAddress(r route, dst netip.AddrPort) (string, error) {
	if dst.Addr().IsLoopback() {
		return "127.0.0.1", nil
	}
	iface, err := net.InterfaceByName(r.Interface)
	if err != nil || iface.Flags&net.FlagUp == 0 || iface.Flags&(net.FlagLoopback|net.FlagPointToPoint) != 0 {
		return "", errRoute
	}
	sock, err := net.DialUDP("udp4", nil, net.UDPAddrFromAddrPort(dst))
	if err != nil {
		return "", errRoute
	}
	defer sock.Close()
	src := sock.LocalAddr().(*net.UDPAddr).AddrPort().Addr().Unmap()
	addresses, err := iface.Addrs()
	if err != nil || src == dst.Addr() {
		return "", errRoute
	}
	for _, a := range addresses {
		prefix, e := netip.ParsePrefix(a.String())
		if e == nil && prefix.Addr() == src && prefix.Contains(dst.Addr()) {
			return src.String(), nil
		}
	}
	return "", errRoute
}

type challenge struct {
	reply chan string
	ctx   context.Context
}

func askForPIN(ctx context.Context, ch chan<- challenge) (string, error) {
	ctx, cancel := context.WithTimeout(ctx, 90*time.Second)
	defer cancel()
	return waitForPIN(ctx, ch)
}

func waitForPIN(ctx context.Context, ch chan<- challenge) (string, error) {
	q := challenge{make(chan string, 1), ctx}
	select {
	case ch <- q:
	case <-ctx.Done():
		return "", ctx.Err()
	}
	select {
	case pin := <-q.reply:
		return pin, nil
	case <-ctx.Done():
		return "", ctx.Err()
	}
}

func validPIN(pin string) bool {
	if len(pin) != 4 {
		return false
	}
	_, err := strconv.ParseUint(pin, 10, 16)
	return err == nil
}
