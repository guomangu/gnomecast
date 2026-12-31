// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"errors"
	"fmt"
	"testing"
)

func TestPlaybackCodes(t *testing.T) {
	for _, tc := range []struct {
		err  error
		want string
	}{
		{errPlayRejected, "PLAY_REJECTED"},
		{errPlayTimeout, "PLAY_TIMEOUT"},
		{errPlayFailed, "PLAY_FAILED"},
		{errHTTPHeadOnly, "HTTP_HEAD_ONLY"},
		{errHTTPRejected, "HTTP_REJECTED"},
		{errHTTPNoData, "HTTP_NO_DATA"},
		{errHTTPPlaylistOnly, "HTTP_PLAYLIST_ONLY"},
		{errHTTPInterrupted, "HTTP_INTERRUPTED"},
		{errHTTPUnreachable, "HTTP_UNREACHABLE"},
		{errPair, "AIRPLAY_AUTH_REQUIRED"},
		{errCapture, "CAPTURE_FAILED"},
		{errRoute, "UNSUPPORTED_ROUTE"},
		{errors.New("invalid reply"), "PLAYBACK_FAILED"},
	} {
		if got := playbackCode(fmt.Errorf("http://example.invalid/private?token=secret: %w", tc.err), true); got != tc.want {
			t.Fatalf("got %s want %s", got, tc.want)
		}
	}
	if playbackCode(errPair, false) != "PAIRING_REJECTED" {
		t.Fatal("wrong pairing code")
	}
}
