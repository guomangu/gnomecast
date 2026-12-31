package main

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestSubtitleIPC(t *testing.T) {
	for _, raw := range []string{`null`, `{}`, `{"burn":true,"track":0}`, `{"burn":true,"track":65}`, `{"burn":true,"track":1,"path":"/a.srt"}`, `{"track":1}`, `{"burn":false,"track":1}`, `{"burn":true,"path":"relative.srt"}`, `{"burn":true,"path":"/a.m3u"}`, `{"burn":true,"track":1,"offset_ms":600001}`, `{"burn":true,"track":1,"offset_ms":null}`} {
		var src sourceSpec
		if json.Unmarshal([]byte(`{"kind":"file","subtitle":`+raw+"}"), &src) == nil {
			t.Fatal(raw)
		}
	}
	var s sourceSpec
	if json.Unmarshal([]byte(`{"kind":"desktop","subtitle":{"track":1,"burn":true}}`), &s) == nil {
		t.Fatal("desktop")
	}
	if json.Unmarshal([]byte(`{"kind":"file","subtitle":{"track":64,"burn":true,"offset_ms":-600000}}`), &s) != nil || s.Subtitle == nil || s.Subtitle.Offset != -600000 {
		t.Fatal(s)
	}
	for _, ext := range []string{"SRT", "vtt", "Ass", "ssa"} {
		if json.Unmarshal([]byte(`{"kind":"file","subtitle":{"path":"/a:b,evil.`+ext+`","burn":true}}`), &s) != nil || strings.Contains(s.Subtitle.filter(), "evil") {
			t.Fatal(ext)
		}
	}
}

func TestSubtitleBounds(t *testing.T) {
	dir := t.TempDir()
	name := filepath.Join(dir, "x.srt")
	for _, data := range [][]byte{{255}, {0}, []byte("text")} {
		if err := os.WriteFile(name, data, 0600); err != nil {
			t.Fatal(err)
		}
		if len(data) > 1 {
			if err := os.Truncate(name, maxSubtitle+1); err != nil {
				t.Fatal(err)
			}
		}
		if _, err := readSubtitle(name); err == nil {
			t.Fatal("invalid file")
		}
	}
	if _, err := readSubtitle(dir); err == nil {
		t.Fatal("directory")
	}
}

func TestSubtitleFixtures(t *testing.T) {
	root := os.Getenv("GND_MEDIA_FIXTURES")
	if root == "" {
		t.Skip("set GND_MEDIA_FIXTURES")
	}
	ctx := context.Background()
	var r request
	r.Route.Protocol = "dlna"
	r.Source = sourceSpec{Kind: "file", Path: filepath.Join(root, "deux pistes.mkv"), AudioTrack: 2}
	for _, sub := range []*subtitleSpec{{Burn: true, Track: 1, Offset: -250}, {Burn: true, Path: filepath.Join(root, "légendes.srt"), Offset: 500}, {Burn: true, Track: 64}} {
		r.Source.Subtitle = sub
		dest, cleanup, err := prepareFile(ctx, r)
		defer cleanup()
		if sub.Track == 64 {
			if !errors.Is(err, errSubtitle) {
				t.Fatal(err)
			}
			continue
		}
		if err != nil {
			t.Fatal(err)
		}
		f, err := os.Open(dest)
		if err != nil {
			t.Fatal(err)
		}
		info, err := inspectFile(ctx, f)
		f.Close()
		if err != nil || len(info.Streams) != 2 || info.Streams[0].Codec != "h264" || info.Streams[1].Kind != "audio" {
			t.Fatal(info.Streams, err)
		}
		cleanup()
		if _, err := os.Stat(filepath.Dir(dest)); !os.IsNotExist(err) {
			t.Fatal("retained temporary directory")
		}
	}
}
