package main

import (
	"bufio"
	"context"
	"errors"
	"io"
	"os"
	"os/exec"
	"testing"
	"time"
)

// The probe's stdout is inherited directly, so EOF proves no process
// still holds it even after the intermediate parent has been killed.
func TestMediaToolLifecycle(t *testing.T) {
	if os.Getenv("GND_TEST_TOOL_PARENT") == "yes" {
		ctx, cancel := context.WithCancel(context.Background())
		defer cancel()
		go func() { _, _ = io.Copy(io.Discard, os.Stdin); cancel() }()
		cmd := exec.CommandContext(ctx, "/bin/sh", "-c", "echo ready; exec sleep 8")
		cmd.Stdout = os.Stdout
		if !errors.Is(runMediaTool(ctx, cmd), context.Canceled) {
			os.Exit(2)
		}
		os.Exit(0)
	}
	for _, mode := range []string{"eof", "parent-killed"} {
		t.Run(mode, func(t *testing.T) {
			ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
			defer cancel()
			cmd := exec.CommandContext(ctx, os.Args[0], "-test.run=^TestMediaToolLifecycle$")
			cmd.Env = append(os.Environ(), "GND_TEST_TOOL_PARENT=yes", "GORACE=atexit_sleep_ms=0")
			in, err := cmd.StdinPipe()
			if err != nil {
				t.Fatal(err)
			}
			defer in.Close()
			rd, wr, err := os.Pipe()
			if err != nil {
				t.Fatal(err)
			}
			defer rd.Close()
			defer wr.Close()
			cmd.Stdout = wr
			if err = cmd.Start(); err != nil {
				t.Fatal(err)
			}
			defer func() {
				if cmd.ProcessState == nil {
					cmd.Process.Kill()
					cmd.Wait()
				}
			}()
			wr.Close()
			rd.SetReadDeadline(time.Now().Add(5 * time.Second))
			b := bufio.NewReader(rd)
			if line, err := b.ReadString('\n'); err != nil || line != "ready\n" {
				t.Fatalf("child readiness: %q %v", line, err)
			}
			if mode == "eof" {
				err = in.Close()
			} else {
				err = cmd.Process.Kill()
			}
			if err != nil {
				t.Fatal(err)
			}
			rd.SetReadDeadline(time.Now().Add(2 * time.Second))
			if _, err = b.ReadByte(); err != io.EOF {
				t.Fatalf("expected prompt child shutdown: %v", err)
			}
			err = cmd.Wait()
			if mode == "eof" && err != nil {
				t.Fatal(err)
			}
			if mode == "parent-killed" && err == nil {
				t.Fatal("parent unexpectedly succeeded")
			}
		})
	}
}

func TestMediaOutputBound(t *testing.T) {
	out := &mediaOutput{limit: 4}
	if _, err := io.Copy(out, io.LimitReader(zeroReader{}, 8)); err == nil || out.buf.Len() > 4 {
		t.Fatal("unbounded tool output")
	}
}

type zeroReader struct{}

func (zeroReader) Read(p []byte) (int, error) { clear(p); return len(p), nil }
