// SPDX-License-Identifier: MIT
// Linux-only supplement to the pinned Go2TV screencast capture package.
package capture

import (
	"errors"
	"go2tv.app/screencast/internal/pipewire"
	"strings"
	"sync"
	"syscall"
)

type remote struct {
	fd       int
	node     uint32
	consumed bool
	monitor  bool
	software bool
	encoder  string
	economy  bool
	fill     bool
	gate     *pipewire.WindowGate
}

var binding struct {
	sync.Mutex
	current *remote
}

// BindPortal takes ownership of a connected PipeWire descriptor on success.
// Exactly one capture.Open can consume it. Call release even on startup failure.
// GTK remains the sole owner of the desktop portal session.
func BindPortal(fd int, node uint32) (release func(), err error) {
	return BindPortalWithFit(fd, node, false)
}

// DesktopFilter crops around the centre before the normal encoder size cap.
// Even multiples keep 4:2:0 output exactly 16:9, including in encoder probes.
func DesktopFilter(base string) string {
	binding.Lock()
	defer binding.Unlock()
	if binding.current != nil && binding.current.economy {
		// Replace the pinned pipeline cap, preserving its fps and even rounding.
		const normal = "scale='min(1920,iw)':'min(1080,ih)':force_original_aspect_ratio=decrease,scale=trunc(iw/2)*2:trunc(ih/2)*2"
		const low = "scale='min(1280,iw)':'min(720,ih)':force_original_aspect_ratio=decrease:force_divisible_by=2:flags=bilinear:threads=2"
		if strings.Contains(base, normal) {
			base = strings.Replace(base, normal, low, 1)
		} else {
			base = low + "," + base
		}
	}
	if binding.current == nil || !binding.current.fill {
		return base
	}
	// ResizeWindow anchors the filled area at floor((canvas - region)/2).
	// FFmpeg's implicit centring can round an odd remainder up by one pixel.
	return "crop='if(lt(min(iw/32,ih/18),1),iw,trunc(min(iw/32,ih/18))*32)':'if(lt(min(iw/32,ih/18),1),ih,trunc(min(iw/32,ih/18))*18)':x=trunc((iw-ow)/2):y=trunc((ih-oh)/2):exact=1,setsar=1," + base
}

// BindPortalWithFit scopes the requested framing to this grant.
func BindPortalWithFit(fd int, node uint32, fill bool) (release func(), err error) {
	return BindPortalWithWindow(fd, node, fill, false)
}

func BindPortalWithWindow(fd int, node uint32, fill, window bool) (func(), error) {
	return BindPortalWithEconomy(fd, node, fill, window, false)
}

// BindPortalWithEconomy limits the encoded desktop size for this grant only.
func BindPortalWithEconomy(fd int, node uint32, fill, window, economy bool) (func(), error) {
	return BindPortalWithEncoder(fd, node, fill, window, economy, false)
}

// BindPortalWithEncoder keeps the selection policy scoped to this one grant.
func BindPortalWithEncoder(fd int, node uint32, fill, window, economy, software bool) (func(), error) {
	return BindPortalWithAudio(fd, node, fill, window, economy, software, "")
}

// BindPortalWithAudio adds optional PipeWire audio target routing to the grant.
func BindPortalWithAudio(fd int, node uint32, fill, window, economy, software bool, audioDevice string) (func(), error) {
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
	r := &remote{fd: fd, node: node, fill: fill, economy: economy, software: software}
	if window {
		r.gate = &pipewire.WindowGate{}
	}
	binding.current = r
	pipewire.FillWindow.Store(fill)
	pipewire.SetAudioTarget(audioDevice)
	return func() {
		binding.Lock()
		defer binding.Unlock()
		if binding.current == r {
			r.gate.Stop()
			binding.current = nil
			pipewire.FillWindow.Store(false)
			pipewire.SetAudioTarget("")
			if !r.consumed {
				syscall.Close(fd)
			}
		}
	}, nil
}

func takeRemote() (int, uint32, *pipewire.WindowGate, error) {
	binding.Lock()
	defer binding.Unlock()
	r := binding.current
	if r == nil || r.consumed {
		return -1, 0, nil, ErrNoStreams
	}
	r.consumed = true
	return r.fd, r.node, r.gate, nil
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

// DesktopEncoderOptions returns a grant-bound callback. A late probe cannot
// overwrite the next session's codec or disclose a device path in a label.
func DesktopEncoderOptions() (bool, func(string)) {
	binding.Lock()
	defer binding.Unlock()
	grant := binding.current
	return grant != nil && grant.software, func(codec string) {
		binding.Lock()
		defer binding.Unlock()
		if grant == nil || binding.current != grant {
			return
		}
		switch codec {
		case "libx264", "libopenh264", "h264_vaapi", "h264_qsv", "h264_nvenc", "h264_v4l2m2m":
			grant.encoder = codec
		default:
			grant.encoder = ""
		}
	}
}

func DesktopEncoder() string {
	binding.Lock()
	defer binding.Unlock()
	if binding.current == nil {
		return ""
	}
	return binding.current.encoder
}
