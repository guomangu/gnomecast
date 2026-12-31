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

func TestAudioTrackIPC(t *testing.T) {
	for _, test := range []struct {
		data string
		want int
	}{
		{`{"kind":"file"}`, 0}, {`{"kind":"file","audio_track":0}`, 0},
		{`{"kind":"file","audio_track":64}`, 64}, {`{"kind":"desktop","audio_track":0}`, -1},
		{`{"kind":"file","audio_track":65}`, -1}, {`{"kind":"file","audio_track":-1}`, -1},
		{`{"kind":"file","audio_track":null}`, -1}, {`{"kind":"file","audio_track":"1"}`, -1},
		{`{"kind":"file","audio_track":1.5}`, -1}, {`{"kind":"file","audio_track":false}`, -1},
	} {
		var s sourceSpec
		err := json.Unmarshal([]byte(test.data), &s)
		if (err != nil) != (test.want < 0) || err == nil && s.AudioTrack != test.want {
			t.Errorf("%s: got %d, %v", test.data, s.AudioTrack, err)
		}
	}
}

func TestAudioTrackMap(t *testing.T) {
	info := mediaInfo{Streams: []trackInfo{{Kind: "video", Codec: "h264", Pixel: "yuv420p"}, {Kind: "audio", Codec: "flac"}, {Kind: "subtitle"}, {Kind: "audio", Codec: "aac", Channels: 2}}}
	args, suffix := conversion(info, ".mp4", 2, false)
	if strings.Join(args, " ") != "-map 0:V:0 -c:v copy -map 0:a:1 -c:a copy" || suffix != ".mp4" {
		t.Fatal(args, suffix)
	}
	args, suffix = conversion(info, ".mp4", 2, true)
	if strings.Join(args, " ") != "-map 0:a:1 -c:a copy" || suffix != ".m4a" {
		t.Fatal(args, suffix)
	}
	if args, _ := conversion(info, ".mp4", 3, false); len(args) > 0 {
		t.Fatal(args)
	}
}

func TestAudioTrackFixtures(t *testing.T) {
	root := os.Getenv("GND_MEDIA_FIXTURES")
	if root == "" {
		t.Skip("set GND_MEDIA_FIXTURES")
	}
	for _, protocol := range []string{"dlna", "cast", "airplay"} {
		t.Run(protocol, func(t *testing.T) {
			var r request
			r.Route.Protocol = protocol
			r.Route.AudioOnly = protocol == "airplay"
			r.Source = sourceSpec{Kind: "file", Path: filepath.Join(root, "deux pistes.mkv"), AudioTrack: 2}
			ctx := context.Background()
			dest, cleanup, err := prepareFile(ctx, r)
			if err != nil {
				t.Fatal(err)
			}
			defer cleanup()
			if dest == r.Source.Path {
				t.Fatal("direct fallback")
			}
			f, err := os.Open(dest)
			if err != nil {
				t.Fatal(err)
			}
			defer f.Close()
			info, err := inspectFile(ctx, f)
			if err != nil {
				t.Fatal(err)
			}
			audio, video := 0, 0
			for _, s := range info.Streams {
				switch s.Kind {
				case "audio":
					audio++
				case "video":
					video++
				}
			}
			if audio != 1 || (video == 0) != r.Route.AudioOnly {
				t.Fatal(info.Streams)
			}
			cleanup()
			if _, err := os.Stat(dest); !os.IsNotExist(err) {
				t.Fatal("retained temporary file")
			}
			r.Source.AudioTrack = 3
			_, cleanup, err = prepareFile(ctx, r)
			defer cleanup()
			if !errors.Is(err, errAudioTrack) {
				t.Fatal(err)
			}
		})
	}
}
