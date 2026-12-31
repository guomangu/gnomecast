package main

import (
	"context"
	"net"
	"os"
	"reflect"
	"syscall"
	"testing"
	"time"

	"golang.org/x/net/ipv4"
)

type simulatedProbeConn struct {
	failure error
	closed  chan struct{}
}

func (c *simulatedProbeConn) SetDeadline(time.Time) error { return nil }
func (c *simulatedProbeConn) WriteTo(b []byte, _ *ipv4.ControlMessage, _ net.Addr) (int, error) {
	if c.failure != nil {
		return 0, &net.OpError{Op: "write", Net: "udp4", Err: os.NewSyscallError("sendto", c.failure)}
	}
	return len(b), nil
}
func (c *simulatedProbeConn) ReadFrom([]byte) (int, *ipv4.ControlMessage, net.Addr, error) {
	<-c.closed
	return 0, nil, nil, net.ErrClosed
}
func (c *simulatedProbeConn) Close() error { close(c.closed); return nil }

func launchSimulatedProbe(t *testing.T, kind string, retry time.Duration, failures ...error) <-chan message {
	t.Helper()
	ctx, cancel := context.WithCancel(t.Context())
	status := make(chan message, 8)
	done := make(chan struct{})
	go func() {
		defer close(done)
		superviseProbe(ctx, "wlo1", kind, retry, func() (*probe, error) {
			conn := &simulatedProbeConn{closed: make(chan struct{})}
			if len(failures) > 0 {
				conn.failure = failures[0]
				failures = failures[1:]
			}
			return &probe{conn: conn, name: "wlo1", query: []byte("test")}, nil
		}, nil, status)
	}()
	t.Cleanup(func() {
		cancel()
		select {
		case <-done:
		case <-time.After(2 * time.Second):
			t.Errorf("%s did not stop during retry or read", kind)
		}
	})
	return status
}

func expectProbeStatus(t *testing.T, ch <-chan message, kind, state, code string) {
	t.Helper()
	want := message{"v": 1, "event": "discovery_status", "interface": "wlo1", "probe": kind, "state": state, "code": code}
	select {
	case got := <-ch:
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("got %v, want %v", got, want)
		}
	case <-time.After(2 * time.Second):
		t.Fatalf("missing %v", want)
	}
}

func TestDiscoveryWritePermissionRecovery(t *testing.T) {
	ch := launchSimulatedProbe(t, "mdns", time.Millisecond, syscall.EPERM, syscall.EPERM, syscall.EACCES)
	expectProbeStatus(t, ch, "mdns", "blocked", "EPERM")
	expectProbeStatus(t, ch, "mdns", "blocked", "EACCES")
	expectProbeStatus(t, ch, "mdns", "active", "")
}

func TestDiscoveryPartialBlockAndCancelRetry(t *testing.T) {
	for _, kind := range []string{"mdns", "ssdp"} {
		t.Run(kind, func(t *testing.T) {
			other := "mdns"
			if kind == "mdns" {
				other = "ssdp"
			}
			blocked := launchSimulatedProbe(t, kind, time.Hour, syscall.EACCES)
			expectProbeStatus(t, blocked, kind, "blocked", "EACCES")
			active := launchSimulatedProbe(t, other, time.Hour)
			expectProbeStatus(t, active, other, "active", "")
			// Cleanup must interrupt both the hour-long retry and a blocked read.
		})
	}
}
