package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unicode/utf8"
)

const maxSubtitle = 8 << 20

var errSubtitle = errors.New("subtitle unavailable")

type subtitleSpec struct {
	Track  int    `json:"track,omitempty"`
	Path   string `json:"path,omitempty"`
	Offset int    `json:"offset_ms"`
	Burn   bool   `json:"burn"`
}

func subtitleFormat(path string) string {
	switch strings.ToLower(filepath.Ext(path)) {
	case ".srt":
		return "srt"
	case ".vtt":
		return "webvtt"
	case ".ass", ".ssa":
		return "ass"
	}
	return ""
}

func parseSubtitle(raw json.RawMessage) (*subtitleSpec, error) {
	var fields map[string]json.RawMessage
	if json.Unmarshal(raw, &fields) != nil {
		return nil, errSubtitle
	}
	var sub subtitleSpec
	for key, value := range fields {
		if string(value) == "null" {
			return nil, errSubtitle
		}
		switch key {
		case "track":
			if json.Unmarshal(value, &sub.Track) != nil || sub.Track < 1 || sub.Track > 64 {
				return nil, errSubtitle
			}
		case "path":
			if json.Unmarshal(value, &sub.Path) != nil || !filepath.IsAbs(sub.Path) || strings.ContainsRune(sub.Path, 0) || subtitleFormat(sub.Path) == "" {
				return nil, errSubtitle
			}
		case "burn":
			if string(value) != "true" {
				return nil, errSubtitle
			}
			sub.Burn = true
		case "offset_ms":
			if json.Unmarshal(value, &sub.Offset) != nil || sub.Offset < -600000 || sub.Offset > 600000 {
				return nil, errSubtitle
			}
		default:
			return nil, errSubtitle
		}
	}
	if !sub.Burn || (sub.Track == 0) == (sub.Path == "") {
		return nil, errSubtitle
	}
	return &sub, nil
}

func readSubtitle(path string) ([]byte, error) {
	f, err := os.OpenFile(path, os.O_RDONLY|syscall.O_NONBLOCK|syscall.O_NOFOLLOW, 0)
	if err != nil {
		return nil, errSubtitle
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil || !st.Mode().IsRegular() || st.Size() > maxSubtitle {
		return nil, errSubtitle
	}
	data, err := io.ReadAll(io.LimitReader(f, maxSubtitle+1))
	if err != nil || len(data) == 0 || len(data) > maxSubtitle || !utf8.Valid(data) || bytes.IndexByte(data, 0) >= 0 {
		return nil, errSubtitle
	}
	return data, nil
}

// Force the external demuxer and pipe protocol. Only the bounded ASS output
// reaches libass, whose filename is independent of both input paths.
func (sub subtitleSpec) extract(ctx context.Context, media *os.File, format string) ([]byte, error) {
	probe, cancel := context.WithTimeout(ctx, 60*time.Second)
	defer cancel()
	flags := []string{"-nostdin", "-v", "error", "-xerror"}
	var input []byte
	index := 0
	if sub.Path != "" {
		data, err := readSubtitle(sub.Path)
		if err != nil {
			return nil, err
		}
		input = data
		flags = append(flags, "-protocol_whitelist", "pipe", "-f", subtitleFormat(sub.Path), "-i", "pipe:0")
	} else {
		index = sub.Track - 1
		flags = append(flags, "-protocol_whitelist", "file", "-format_whitelist", localFormats, "-i", "/proc/self/fd/3")
	}
	flags = append(flags, "-map", "0:s:"+strconv.Itoa(index), "-map_metadata", "-1", "-abort_on", "empty_output_stream", "-c:s", format, "-f", format, "pipe:1")
	cmd := exec.CommandContext(probe, "ffmpeg", flags...)
	if input != nil {
		cmd.Stdin = bytes.NewReader(input)
	} else {
		cmd.ExtraFiles = []*os.File{media}
	}
	out := &mediaOutput{limit: maxSubtitle}
	cmd.Stdout = out
	if runMediaTool(probe, cmd) != nil || !utf8.Valid(out.buf.Bytes()) {
		return nil, errSubtitle
	}
	return out.buf.Bytes(), nil
}
func (sub subtitleSpec) renderInput(ctx context.Context, media *os.File, dir string) (*os.File, error) {
	data, err := sub.extract(ctx, media, "ass")
	if err != nil || !bytes.Contains(data, []byte("\nDialogue:")) {
		return nil, errSubtitle
	}
	file, err := os.CreateTemp(dir, "subtitle-")
	if err != nil {
		return nil, errSubtitle
	}
	if _, err = file.Write(data); err != nil {
		file.Close()
		return nil, errSubtitle
	}
	return file, nil
}

// Move the video clock only while evaluating text cues. Restore it before
// encoding so that audio and video retain their relative timing.
func (sub subtitleSpec) filter() string {
	return fmt.Sprintf("settb=AVTB,setpts=PTS-(%d*1000),ass=filename=/proc/self/fd/4,setpts=PTS+(%d*1000)", sub.Offset, sub.Offset)
}
