package main

import (
	"context"
	"os"
	"path/filepath"
	"testing"
)

func TestAdaptFixtures(t *testing.T) {
	root := os.Getenv("GND_MEDIA_FIXTURES")
	if root == "" {
		t.Skip("set GND_MEDIA_FIXTURES to the generated local samples")
	}
	for _, sample := range []string{"mire été.mp4", "muet.mp4", "deux pistes.mkv", "test.webm", "mire.png", "mire.jpg", "test.flac", "tronqué.webm"} {
		t.Run(sample, func(t *testing.T) {
			var r request
			r.Route.Protocol = "cast"
			r.Source.Path = filepath.Join(root, sample)
			path, clean, err := prepareFile(context.Background(), r)
			if sample == "tronqué.webm" {
				if err == nil {
					clean()
					t.Fatal("accepted truncated input")
				}
				return
			}
			if err != nil {
				t.Fatal(err)
			}
			defer clean()
			if (path == r.Source.Path) != (filepath.Ext(sample) == ".mp4") {
				t.Fatalf("unexpected choice for %q", sample)
			}
			f, err := os.Open(path)
			if err != nil {
				t.Fatal(err)
			}
			defer f.Close()
			info, err := inspectFile(context.Background(), f)
			if err != nil {
				t.Fatal(err)
			}
			if len(info.Streams) == 0 {
				t.Fatal("no tracks")
			}
			for _, s := range info.Streams {
				if s.Codec != "aac" && s.Codec != "h264" {
					t.Fatalf("unexpected codec %s", s.Codec)
				}
			}
			clean()
			if path != r.Source.Path {
				if _, err := os.Stat(path); !os.IsNotExist(err) {
					t.Fatal("temporary file retained")
				}
			}
		})
	}
}
