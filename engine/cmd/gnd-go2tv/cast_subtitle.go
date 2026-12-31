package main

import (
	"bytes"
	"context"
	"fmt"
	"net"
	"net/http"
	"os"
	"strconv"
	"strings"
	"syscall"
	"time"
)

func castWebVTT(ctx context.Context, source sourceSpec) []byte {
	media, err := os.OpenFile(source.Path, os.O_RDONLY|syscall.O_NONBLOCK, 0)
	if err != nil {
		return nil
	}
	defer media.Close()
	st, err := media.Stat()
	if err != nil || !st.Mode().IsRegular() {
		return nil
	}
	info, err := inspectFile(ctx, media)
	if err != nil || strings.HasSuffix(info.Format.Name, "_pipe") {
		return nil
	}
	for _, s := range info.Streams {
		if s.Kind == "video" && s.Disposition.Art == 0 {
			data, err := source.Subtitle.extract(ctx, media, "webvtt")
			if err != nil {
				return nil
			}
			return shiftVTT(data, source.Subtitle.Offset)
		}
	}
	return nil
}

func vttMillis(value string) int64 {
	parts := strings.FieldsFunc(value, func(r rune) bool { return r == ':' || r == '.' })
	if len(parts) != 3 && len(parts) != 4 {
		return -1
	}
	if len(parts) == 3 {
		parts = append([]string{"0"}, parts...)
	}
	var result int64
	for i, p := range parts {
		n, err := strconv.ParseUint(p, 10, 32)
		if err != nil || i > 0 && i < 3 && n >= 60 || i == 3 && len(p) != 3 {
			return -1
		}
		if i == 3 {
			return result*1000 + int64(n)
		}
		result = result*60 + int64(n)
	}
	return -1
}
func vttTime(ms int64) string {
	return fmt.Sprintf("%02d:%02d:%02d.%03d", ms/3600000, ms/60000%60, ms/1000%60, ms%1000)
}

// FFmpeg emits canonical cue blocks, with optional positioning after the end.
func shiftVTT(data []byte, offset int) []byte {
	input, ok := strings.CutPrefix(string(data), "WEBVTT\n\n")
	if !ok {
		return nil
	}
	var out bytes.Buffer
	out.WriteString("WEBVTT\n")
	for block := range strings.SplitSeq(strings.TrimRight(input, "\n"), "\n\n") {
		line, text, ok := strings.Cut(block, "\n")
		if !ok {
			return nil
		}
		from, to, ok := strings.Cut(line, " --> ")
		if !ok {
			return nil
		}
		to, settings, _ := strings.Cut(to, " ")
		a, b := vttMillis(from), vttMillis(to)
		if a < 0 || b <= a {
			return nil
		}
		a += int64(offset)
		b += int64(offset)
		if b <= 0 {
			continue
		}
		if settings != "" {
			settings = " " + settings
		}
		fmt.Fprintf(&out, "\n%s --> %s%s\n%s\n", vttTime(max(a, 0)), vttTime(b), settings, text)
		if out.Len() > maxSubtitle {
			return nil
		}
	}
	if out.Len() <= len("WEBVTT\n") {
		return nil
	}
	return out.Bytes()
}

func castHandler(media http.HandlerFunc, path, subPath, peer string, data []byte) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		host, _, err := net.SplitHostPort(r.RemoteAddr)
		if err != nil || host != peer || (r.RequestURI != path && r.RequestURI != subPath) {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Access-Control-Allow-Origin", "*")
		w.Header().Set("Access-Control-Allow-Methods", "GET, HEAD, OPTIONS")
		w.Header().Set("Access-Control-Allow-Headers", "Range, Content-Type")
		w.Header().Set("Access-Control-Expose-Headers", "Content-Length, Content-Range, Accept-Ranges")
		switch r.Method {
		case "OPTIONS":
			w.WriteHeader(http.StatusNoContent)
			return
		case "GET", "HEAD":
		default:
			w.Header().Set("Allow", "GET, HEAD, OPTIONS")
			w.WriteHeader(http.StatusMethodNotAllowed)
			return
		}
		if r.RequestURI == path {
			media(w, r)
			return
		}
		w.Header().Set("Content-Type", "text/vtt; charset=utf-8")
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("X-Content-Type-Options", "nosniff")
		http.ServeContent(w, r, "", time.Time{}, bytes.NewReader(data))
	}
}
