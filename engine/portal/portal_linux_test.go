// SPDX-License-Identifier: MIT
package capture

import (
	"errors"
	"go2tv.app/screencast/internal/pipewire"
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

func TestWindowRegion(t *testing.T) {
	// Padded rows with a contrasting colour outside a 4:3 window.
	frame := make([]byte, 28*5)
	for y := 1; y <= 3; y++ {
		for x := 1; x <= 4; x++ {
			frame[y*28+x*4] = 123
		}
	}
	for _, bad := range [][4]int{{-1, 0, 1, 1}, {4, 0, 3, 1}, {0, 3, 1, 3}, {0, 0, 1, 0}} {
		if data, _, _, _ := pipewire.WindowRegion(frame, 6, 5, 28, bad[0], bad[1], bad[2], bad[3]); data != nil {
			t.Fatal("invalid crop accepted")
		}
	}
	view, w, h, pitch := pipewire.WindowRegion(frame, 6, 5, 28, 1, 1, 4, 3)
	for _, fill := range []bool{true, false} {
		dst := make([]byte, 32*18*4)
		pipewire.ResizeWindow(dst, 32, 18, view, w, h, pitch, true, fill)
		for i := 0; i < 32*18; i++ {
			expected := byte(123)
			if !fill && (i%32 < 4 || i%32 >= 28) {
				expected = 0
			}
			if dst[i*4+2] != expected || dst[i*4] != 0 {
				t.Fatalf("fill=%t pixel=%d", fill, i)
			}
		}
	}
}
