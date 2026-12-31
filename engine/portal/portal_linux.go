// SPDX-License-Identifier: MIT
// Linux-only supplement to the pinned Go2TV screencast capture package.
package capture

import (
	"errors"
	"sync"
	"syscall"
)

type remote struct {
	fd       int
	node     uint32
	consumed bool
	monitor  bool
}

var binding struct {
	sync.Mutex
	current *remote
}

// BindPortal takes ownership of a connected PipeWire descriptor on success.
// Exactly one capture.Open can consume it. Call release even on startup failure.
// GTK remains the sole owner of the desktop portal session.
func BindPortal(fd int, node uint32) (release func(), err error) {
	if fd < 3 || node == 0 || node == ^uint32(0) {
		return nil, ErrInvalidOptions
	}
	peer, err := syscall.Getpeername(fd)
	if err != nil {
		return nil, err
	}
	if _, ok := peer.(*syscall.SockaddrUnix); !ok {
		return nil, ErrInvalidOptions
	}
	kind, err := syscall.GetsockoptInt(fd, syscall.SOL_SOCKET, syscall.SO_TYPE)
	if err != nil || kind != syscall.SOCK_STREAM {
		return nil, ErrInvalidOptions
	}
	binding.Lock()
	defer binding.Unlock()
	if binding.current != nil {
		return nil, errors.New("portal already bound")
	}
	syscall.CloseOnExec(fd)
	r := &remote{fd: fd, node: node}
	binding.current = r
	return func() {
		binding.Lock()
		defer binding.Unlock()
		if binding.current == r {
			binding.current = nil
			if !r.consumed {
				syscall.Close(fd)
			}
		}
	}, nil
}

func takeRemote() (int, uint32, error) {
	binding.Lock()
	defer binding.Unlock()
	r := binding.current
	if r == nil || r.consumed {
		return -1, 0, ErrNoStreams
	}
	r.consumed = true
	return r.fd, r.node, nil
}

func setMonitor(active bool) {
	binding.Lock()
	defer binding.Unlock()
	if binding.current != nil {
		binding.current.monitor = active
	}
}

// HasMonitor reports whether the current capture opened an audio input.
// It does not guarantee that non-silent samples have arrived.
func HasMonitor() bool {
	binding.Lock()
	defer binding.Unlock()
	return binding.current != nil && binding.current.monitor
}
