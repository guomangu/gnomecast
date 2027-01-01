// SPDX-License-Identifier: MIT
package capture

import (
	"bytes"
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"go2tv.app/screencast/internal/pipewire"
	"os/exec"
	"strings"
	"syscall"
	"testing"
	"time"
)

func TestPortalOwnership(t *testing.T) {
	if _, _, _, err := takeRemote(); !errors.Is(err, ErrNoStreams) {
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
	fd, node, _, err := takeRemote()
	if err != nil || fd != socks[0] || node != 42 {
		t.Fatal("wrong portal")
	}
	defer syscall.Close(fd)
	if _, _, _, err := takeRemote(); !errors.Is(err, ErrNoStreams) {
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
	if _, _, _, err := takeRemote(); !errors.Is(err, ErrNoStreams) {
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

// Exercise the actual FFmpeg rounding on a synthetic BGRA window. No portal
// is opened and neither socket is used to request any PipeWire streams.
func TestWindowDesktopFilter(t *testing.T) {
	ffmpeg, err := exec.LookPath("ffmpeg")
	if err != nil {
		t.Skip("ffmpeg unavailable")
	}
	// A 16:9 window inside a contrasting border with 12 bytes of row padding.
	const stride = 18*4 + 12
	frame := bytes.Repeat([]byte{0xfd}, stride*11)
	for y := 0; y < 9; y++ {
		for x := 0; x < 16; x++ {
			i := (y+1)*stride + (x+1)*4
			copy(frame[i:], []byte{byte(x + 1), byte(y + 1), 87, 255})
		}
	}
	view, w, h, pitch := pipewire.WindowRegion(frame, 18, 11, stride, 1, 1, 16, 9)
	if view == nil {
		t.Fatal("window rejected")
	}
	for _, size := range [][2]int{{323, 583}, {1027, 183}} {
		for _, fill := range []bool{true, false} {
			dw, dh := size[0], size[1]
			dimensions := fmt.Sprintf("%dx%d", dw, dh)
			t.Run(fmt.Sprintf("%s/fill=%t", dimensions, fill), func(t *testing.T) {
				socks, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_STREAM, 0)
				if err != nil {
					t.Fatal(err)
				}
				defer syscall.Close(socks[1])
				release, err := BindPortalWithFit(socks[0], 42, fill)
				if err != nil {
					syscall.Close(socks[0])
					t.Fatal(err)
				}
				defer release()
				canvas := make([]byte, dw*dh*4)
				pipewire.ResizeWindow(canvas, dw, dh, view, w, h, pitch, false, pipewire.FillWindow.Load())
				ctx, cancel := context.WithTimeout(t.Context(), 10*time.Second)
				defer cancel()
				cmd := exec.CommandContext(ctx, ffmpeg, "-nostdin", "-v", "error", "-threads", "1", "-f", "rawvideo", "-pixel_format", "bgra", "-video_size", dimensions, "-i", "pipe:0", "-vf", DesktopFilter("null"), "-frames:v", "1", "-threads", "1", "-pix_fmt", "bgra", "-f", "rawvideo", "pipe:1")
				cmd.Stdin = bytes.NewReader(canvas)
				var stderr bytes.Buffer
				cmd.Stderr = &stderr
				got, err := cmd.Output()
				if err != nil {
					t.Fatalf("ffmpeg: %v %s", err, stderr.String())
				}
				ow, oh, tw, th := dw, dh, dw, dh
				if fill {
					unit := min(dw/32, dh/18)
					ow, oh = unit*32, unit*18
					tw, th = ow, oh
				} else if dw*9 < dh*16 {
					th = dw * 9 / 16
				} else {
					tw = dh * 16 / 9
				}
				if len(got) != ow*oh*4 {
					t.Fatalf("got %d bytes for %dx%d", len(got), ow, oh)
				}
				left, top := (ow-tw)/2, (oh-th)/2
				wrong, black := 0, 0
				for y := 0; y < oh; y++ {
					for x := 0; x < ow; x++ {
						var want [4]byte
						if x >= left && x < left+tw && y >= top && y < top+th {
							want = [4]byte{byte((x-left)*16/tw + 1), byte((y-top)*9/th + 1), 87, 255}
						}
						pixel := [4]byte(got[(y*ow+x)*4:])
						if pixel != want {
							wrong++
							if pixel == [4]byte{} {
								black++
							}
						}
					}
				}
				if wrong != 0 {
					t.Fatalf("%d unexpected pixels, including %d black", wrong, black)
				}
			})
		}
	}
}

func TestWindowBlackGate(t *testing.T) {
	bind := func(window bool) (*pipewire.WindowGate, func()) {
		socks, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_STREAM, 0)
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { syscall.Close(socks[1]) })
		release, err := BindPortalWithWindow(socks[0], 42, false, window)
		if err != nil {
			syscall.Close(socks[0])
			t.Fatal(err)
		}
		t.Cleanup(release)
		fd, _, gate, err := takeRemote()
		if err != nil {
			t.Fatal(err)
		}
		syscall.Close(fd)
		return gate, release
	}
	plain, release := bind(false)
	if plain != nil {
		t.Fatal("monitor filtered")
	}
	release()
	gate, revoke := bind(true)
	if gate == nil {
		t.Fatal("missing window gate")
	}
	frames := make(chan byte, 32)
	publish := func(frame []byte) { frames <- frame[4] }
	crop := [4]int{1, 1, 2, 1}
	push := func(value byte) { gate.Push(crop, []byte{0, 0, 0, 255, value, 0, 0, 255}, publish) }
	expect := func(value byte) {
		t.Helper()
		select {
		case got := <-frames:
			if got != value {
				t.Fatalf("got %d, want %d", got, value)
			}
		default:
			t.Fatalf("missing immediate frame %d", value)
		}
	}
	push(0)
	expect(0)
	push(20)
	expect(20)
	push(0)
	push(30)
	expect(30)
	start := time.Now()
	push(0)
	select {
	case got := <-frames:
		if got != 0 || time.Since(start) < 1450*time.Millisecond {
			t.Fatal("black released too early")
		}
	case <-time.After(3 * time.Second):
		t.Fatal("single black frame lost")
	}
	push(0)
	expect(0)
	push(40)
	expect(40)
	push(0)
	crop[0]++
	push(0)
	select {
	case got := <-frames:
		t.Fatalf("crop jitter flashed black frame %d", got)
	case <-time.After(50 * time.Millisecond):
	}
	push(50)
	expect(50)
	push(0)
	revoke()
	gate.Push(crop, []byte{0, 0, 0, 255, 60, 0, 0, 255}, publish)
	gate, _ = bind(true)
	push(0)
	expect(0)
	push(70)
	expect(70)
	push(0)
	gate.Stop()
	select {
	case got := <-frames:
		t.Fatalf("stale frame %d", got)
	case <-time.After(1600 * time.Millisecond):
	}
}

func TestDesktopEconomy(t *testing.T) {
	const base = "fps=25,scale='min(1920,iw)':'min(1080,ih)':force_original_aspect_ratio=decrease,scale=trunc(iw/2)*2:trunc(ih/2)*2"
	for _, tc := range []struct {
		input         string
		fill          bool
		width, height uint32
	}{
		{"2560x1440", false, 1280, 720},
		{"1200x1600", false, 540, 720},
		{"640x480", false, 640, 480},
		{"1600x1200", true, 1280, 720},
		{"640x480", true, 640, 360},
	} {
		t.Run(fmt.Sprintf("%s/fill=%t", tc.input, tc.fill), func(t *testing.T) {
			socks, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_STREAM, 0)
			if err != nil {
				t.Fatal(err)
			}
			defer syscall.Close(socks[1])
			release, err := BindPortalWithEconomy(socks[0], 42, tc.fill, true, true)
			if err != nil {
				syscall.Close(socks[0])
				t.Fatal(err)
			}
			filter := DesktopFilter(base)
			release()
			if strings.Count(filter, "scale=") != 1 || !strings.Contains(filter, "force_divisible_by=2:flags=bilinear:threads=2") || DesktopFilter(base) != base || !strings.Contains(filter, "fps=25,scale='min(1280,iw)':'min(720,ih)'") {
				t.Fatal(filter)
			}
			ffmpeg, err := exec.LookPath("ffmpeg")
			if err != nil {
				t.Skip("ffmpeg unavailable")
			}
			ctx, cancel := context.WithTimeout(t.Context(), 10*time.Second)
			defer cancel()
			cmd := exec.CommandContext(ctx, ffmpeg, "-nostdin", "-v", "error", "-filter_threads", "1", "-f", "lavfi", "-i", "color=size="+tc.input+":rate=25:duration=0.2", "-vf", filter, "-frames:v", "1", "-threads", "1", "-c:v", "bmp", "-f", "image2pipe", "pipe:1")
			var stderr bytes.Buffer
			cmd.Stderr = &stderr
			bmp, err := cmd.Output()
			if err != nil || len(bmp) < 26 || string(bmp[:2]) != "BM" {
				t.Fatalf("ffmpeg: %v %s", err, stderr.String())
			}
			w, h := binary.LittleEndian.Uint32(bmp[18:]), binary.LittleEndian.Uint32(bmp[22:])
			if w != tc.width || h != tc.height {
				t.Fatalf("unexpected dimensions %dx%d", w, h)
			}
		})
	}
}

func TestDesktopEncoderGrant(t *testing.T) {
	bind := func(force bool) func() {
		socks, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_STREAM, 0)
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { syscall.Close(socks[1]) })
		release, err := BindPortalWithEncoder(socks[0], 42, false, false, true, force)
		if err != nil {
			syscall.Close(socks[0])
			t.Fatal(err)
		}
		t.Cleanup(release)
		return release
	}
	release := bind(true)
	force, old := DesktopEncoderOptions()
	if !force {
		t.Fatal("software not forced")
	}
	old("libopenh264")
	if DesktopEncoder() != "libopenh264" {
		t.Fatal("lost encoder")
	}
	release()
	bind(false)
	force, report := DesktopEncoderOptions()
	if force || DesktopEncoder() != "" {
		t.Fatal("inherited previous policy")
	}
	report("h264_vaapi")
	old("libx264")
	if DesktopEncoder() != "h264_vaapi" {
		t.Fatal("stale probe")
	}
	report("h264_vaapi (device)")
	if DesktopEncoder() != "" {
		t.Fatal("exposed label")
	}
}

func TestAudioTargetRouting(t *testing.T) {
	pipewire.SetAudioTarget("")
	if target, sink := pipewire.AudioTarget(); target != "" || !sink {
		t.Fatalf("default: got %q %v", target, sink)
	}
	pipewire.SetAudioTarget("sink:bluez_output.AA_BB.a2dp-sink")
	if target, sink := pipewire.AudioTarget(); target != "bluez_output.AA_BB.a2dp-sink" || !sink {
		t.Fatalf("sink: got %q %v", target, sink)
	}
	pipewire.SetAudioTarget("source:bluez_input.AA_BB.0")
	if target, sink := pipewire.AudioTarget(); target != "bluez_input.AA_BB.0" || sink {
		t.Fatalf("source: got %q %v", target, sink)
	}
	pipewire.SetAudioTarget("")
}
