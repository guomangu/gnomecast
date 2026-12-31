package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"syscall"
	"time"
)

// Probe only self-contained formats. Never follow network or playlist references.
const localFormats = "mov,mp4,m4a,3gp,3g2,mj2,matroska,webm,avi,mpegts,mpeg,flac,mp3,wav,ogg,aac,asf,png_pipe,jpeg_pipe,webp_pipe,bmp_pipe,gif"

type trackInfo struct {
	Codec       string `json:"codec_name"`
	Kind        string `json:"codec_type"`
	Pixel       string `json:"pix_fmt"`
	Profile     string `json:"profile"`
	Level       int    `json:"level"`
	Channels    int    `json:"channels"`
	Width       int    `json:"width"`
	Height      int    `json:"height"`
	Disposition struct {
		Art int `json:"attached_pic"`
	} `json:"disposition"`
}
type mediaInfo struct {
	Streams []trackInfo `json:"streams"`
	Format  struct {
		Name string `json:"format_name"`
	} `json:"format"`
}

// Linux delivers Pdeathsig when the creating thread exits. Keep that OS
// thread alive through Wait so Go cannot retire it during a long conversion.
// CommandContext handles cancellation (including IPC EOF) on a separate goroutine.
func runMediaTool(ctx context.Context, cmd *exec.Cmd) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	cmd.SysProcAttr = &syscall.SysProcAttr{Pdeathsig: syscall.SIGKILL}
	cmd.WaitDelay = 500 * time.Millisecond
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	err := cmd.Run()
	if ctx.Err() != nil {
		return ctx.Err()
	}
	return err
}

// Let Cmd.Wait own the pipe readers so WaitDelay also bounds a stuck writer.
type mediaOutput struct {
	buf   bytes.Buffer
	limit int
}

func (b *mediaOutput) Write(data []byte) (int, error) {
	if len(data) > b.limit-b.buf.Len() {
		return 0, errors.New("media tool output too large")
	}
	return b.buf.Write(data)
}

func encoderList(ctx context.Context) (string, error) {
	query, cancel := context.WithTimeout(ctx, 10*time.Second)
	defer cancel()
	cmd := exec.CommandContext(query, "ffmpeg", "-hide_banner", "-encoders")
	output := &mediaOutput{limit: 1024 * 1024}
	cmd.Stdout = output
	if err := runMediaTool(query, cmd); err != nil {
		return "", err
	}
	return output.buf.String(), nil
}

func inspectFile(ctx context.Context, file *os.File) (mediaInfo, error) {
	probe, cancel := context.WithTimeout(ctx, 10*time.Second)
	defer cancel()
	cmd := exec.CommandContext(probe, "ffprobe", "-v", "error", "-protocol_whitelist", "file", "-format_whitelist", localFormats,
		"-show_entries", "stream=codec_type,codec_name,pix_fmt,profile,level,channels,width,height:stream_disposition=attached_pic:format=format_name",
		"-of", "json", "/proc/self/fd/3")
	cmd.ExtraFiles = []*os.File{file}
	var result mediaInfo
	output := &mediaOutput{limit: 256 * 1024}
	cmd.Stdout = output
	if err := runMediaTool(probe, cmd); err != nil {
		return result, err
	}
	if json.Unmarshal(output.buf.Bytes(), &result) != nil {
		return mediaInfo{}, errors.New("unsupported media")
	}
	return result, nil
}

var errAudioTrack = errors.New("audio track unavailable")

// Direct MP4/MP3 when compatible. Otherwise preserve each compatible track
// independently and use a finite, private seekable MP4 for the receiver.
func conversion(info mediaInfo, ext string, track int, audioOnly bool) (args []string, suffix string) {
	return planConversion(info, ext, track, audioOnly, nil)
}
func planConversion(info mediaInfo, ext string, track int, audioOnly bool, sub *subtitleSpec) (args []string, suffix string) {
	var v, a trackInfo
	ordinal := 0
	for _, s := range info.Streams {
		if !audioOnly && s.Kind == "video" && s.Disposition.Art == 0 && v.Codec == "" {
			v = s
		}
		if s.Kind == "audio" {
			ordinal++
			if ordinal == max(track, 1) {
				a = s
			}
		}
	}
	if track > 0 && (a.Codec == "" || a.Codec == "unknown") {
		return nil, ""
	}
	if sub != nil && (v.Codec == "" || strings.HasSuffix(info.Format.Name, "_pipe")) {
		return nil, ""
	}
	still := strings.HasSuffix(info.Format.Name, "_pipe")
	videoOK := sub == nil && v.Codec == "h264" && v.Pixel == "yuv420p" && v.Level <= 42 && v.Width <= 1920 && v.Height <= 1080
	audioOK := a.Codec == "aac" && a.Channels <= 2
	if v.Codec == "" && a.Codec == "" {
		return nil, ""
	}
	if v.Codec == "" && a.Codec == "mp3" {
		if track > 0 {
			return []string{"-map", "0:a:" + strconv.Itoa(track-1), "-c:a", "copy"}, ".mp3"
		}
		if ext == ".mp3" {
			return nil, ""
		}
	}
	if track == 0 && (ext == ".mp4" || ext == ".m4a" || ext == ".m4v") && (videoOK || v.Codec == "") && (audioOK || a.Codec == "") {
		return nil, ""
	}
	suffix = ".mp4"
	if v.Codec != "" {
		args = append(args, "-map", "0:V:0")
		if videoOK {
			args = append(args, "-c:v", "copy")
		} else {
			filter := "scale=w='min(iw,1920)':h='min(ih,1080)':force_original_aspect_ratio=decrease:force_divisible_by=2,format=yuv420p"
			if sub != nil {
				filter += "," + sub.filter()
			}
			if still {
				filter += ",tpad=stop_mode=clone:stop_duration=30"
			}
			args = append(args, "-vf", filter, "-c:v", "libx264", "-threads", "2")
		}
	} else {
		suffix = ".m4a"
	}
	if a.Codec != "" {
		args = append(args, "-map", "0:a:"+strconv.Itoa(max(track, 1)-1))
		if audioOK {
			args = append(args, "-c:a", "copy")
		} else {
			args = append(args, "-c:a", "aac", "-ac", "2", "-b:a", "160k")
		}
	}
	return args, suffix
}

func prepareFile(ctx context.Context, r request) (string, func(), error) {
	path, cleanup, err := prepareMedia(ctx, r)
	if err != nil && ctx.Err() == nil && r.Source.Subtitle != nil && !errors.Is(err, errAudioTrack) {
		err = errors.Join(errSubtitle, err)
	} else if err != nil && r.Source.AudioTrack != 0 && ctx.Err() == nil {
		err = errors.Join(errAudioTrack, err)
	}
	return path, cleanup, err
}

func prepareMedia(ctx context.Context, r request) (string, func(), error) {
	track := r.Source.AudioTrack
	sub := r.Source.Subtitle
	path := r.Source.Path
	noop := func() {}
	if ctx.Err() != nil {
		return "", noop, ctx.Err()
	}
	if sub == nil && track == 0 && (r.Route.Protocol == "dlna" || r.Route.AudioOnly) {
		return path, noop, nil
	}
	f, err := os.OpenFile(path, os.O_RDONLY|syscall.O_NONBLOCK, 0)
	if err != nil {
		return "", noop, err
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil || !st.Mode().IsRegular() {
		return "", noop, errors.New("not a regular file")
	}
	ext := strings.ToLower(filepath.Ext(path))
	info, err := inspectFile(ctx, f)
	if err != nil {
		// Missing ffprobe must not disable direct playback of common files.
		if sub == nil && track == 0 && errors.Is(err, exec.ErrNotFound) && (ext == ".mp4" || ext == ".m4a" || ext == ".mp3") {
			return path, noop, nil
		}
		return "", noop, err
	}
	if sub != nil && track > 0 {
		count := 0
		for _, stream := range info.Streams {
			if stream.Kind == "audio" {
				count++
			}
		}
		if track > count {
			return "", noop, errAudioTrack
		}
	}
	args, suffix := planConversion(info, ext, track, r.Route.AudioOnly, sub)
	if len(args) == 0 {
		if sub != nil {
			return "", noop, errSubtitle
		}
		if track != 0 {
			return "", noop, errAudioTrack
		}
		if len(info.Streams) == 0 {
			return "", noop, errors.New("empty media")
		}
		return path, noop, nil
	}
	dir, err := os.MkdirTemp("", "gnd-media-")
	if err != nil {
		return "", noop, err
	}
	cleanup := func() { os.RemoveAll(dir) }
	var space syscall.Statfs_t
	if syscall.Statfs(dir, &space) != nil || space.Bavail*uint64(space.Bsize) < 256<<20 {
		cleanup()
		return "", noop, errors.New("insufficient temporary space")
	}
	limit := space.Bavail * uint64(space.Bsize) * 3 / 4
	dest := filepath.Join(dir, "play"+suffix)
	flags := []string{"-nostdin", "-v", "error", "-protocol_whitelist", "file", "-format_whitelist", localFormats, "-i", "/proc/self/fd/3", "-map_metadata", "-1", "-map_chapters", "-1"}
	for i, arg := range args {
		if arg != "libx264" {
			continue
		}
		encoders, err := encoderList(ctx)
		if err != nil {
			cleanup()
			return "", noop, errors.New("encoder query failed")
		}
		if strings.Contains(encoders, " libx264 ") {
			args = append(args, "-preset", "veryfast", "-crf", "21")
		} else if strings.Contains(encoders, " libopenh264 ") {
			args[i] = "libopenh264"
			args = append(args, "-b:v", "3M")
		} else {
			cleanup()
			return "", noop, errors.New("H.264 encoder unavailable")
		}
		break
	}
	flags = append(flags, args...)
	if track != 0 || sub != nil {
		flags = append(flags, "-abort_on", "empty_output_stream", "-xerror")
	}
	if suffix != ".mp3" {
		flags = append(flags, "-movflags", "+faststart")
	}
	flags = append(flags, "-fs", strconv.FormatUint(limit, 10), dest)
	cmd := exec.CommandContext(ctx, "ffmpeg", flags...)
	cmd.ExtraFiles = []*os.File{f}
	if sub != nil {
		text, err := sub.renderInput(ctx, f, dir)
		if err != nil {
			cleanup()
			return "", noop, err
		}
		defer text.Close()
		cmd.ExtraFiles = append(cmd.ExtraFiles, text)
	}
	if runMediaTool(ctx, cmd) != nil {
		cleanup()
		return "", noop, errors.New("conversion failed")
	}
	out, err := os.Stat(dest)
	if err != nil || out.Size() == 0 || uint64(out.Size())+8<<20 >= limit {
		cleanup()
		return "", noop, errors.New("conversion incomplete")
	}
	return dest, cleanup, nil
}
