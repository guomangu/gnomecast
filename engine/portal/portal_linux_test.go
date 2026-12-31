// SPDX-License-Identifier: MIT
package capture

import (
	"errors"
	"syscall"
	"testing"
)

func TestPortalOwnership(t *testing.T) {
	if _, _, err := takeRemote(); !errors.Is(err, ErrNoStreams) {
		t.Fatal("capture without grant")
	}
	socks, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_STREAM, 0)
	if err != nil {
		t.Fatal(err)
	}
	defer syscall.Close(socks[1])
	if _, err := BindPortal(socks[0], 0); err == nil {
		t.Fatal("invalid node")
	}
	release, err := BindPortal(socks[0], 42)
	if err != nil {
		t.Fatal(err)
	}
	defer release()
	if _, err := BindPortal(socks[1], 7); err == nil {
		t.Fatal("second grant")
	}
	fd, node, err := takeRemote()
	if err != nil || fd != socks[0] || node != 42 {
		t.Fatal("wrong portal")
	}
	defer syscall.Close(fd)
	if _, _, err := takeRemote(); !errors.Is(err, ErrNoStreams) {
		t.Fatal("grant reused")
	}
	release()
	release()
	if _, err := syscall.Getpeername(fd); err != nil {
		t.Fatal("consumed fd closed")
	}
}

func TestPortalCancel(t *testing.T) {
	socks, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_STREAM, 0)
	if err != nil {
		t.Fatal(err)
	}
	defer syscall.Close(socks[1])
	release, err := BindPortal(socks[0], 42)
	if err != nil {
		t.Fatal(err)
	}
	release()
	if _, err := syscall.Getpeername(socks[0]); !errors.Is(err, syscall.EBADF) {
		t.Fatal("grant leaked")
	}
	if _, _, err := takeRemote(); !errors.Is(err, ErrNoStreams) {
		t.Fatal("stale grant")
	}
}
