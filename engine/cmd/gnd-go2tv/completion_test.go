// SPDX-License-Identifier: GPL-3.0-or-later
package main

import "testing"

func TestReceiverTrackEnd(t *testing.T) {
	for _, tc := range []struct {
		duration, position, uri string
		ok                      bool
	}{
		{"00:00:04", "0:00:04.000", "", true},
		{"00:00:04", "00:00:04", "current", true},
		{"00:00:04", "00:00:04", "other", false},
		{"00:00:04", "00:00:03.999", "current", false},
		{"00:00:04", "00:00:00", "", false},
		{"00:00:00", "00:00:00", "", false},
		{"NOT_IMPLEMENTED", "NOT_IMPLEMENTED", "", false},
		{"00:60:00", "00:60:00", "", false},
	} {
		if got := atTrackEnd(tc.duration, tc.position, tc.uri, "current"); got != tc.ok {
			t.Errorf("%+v: %v", tc, got)
		}
	}
}
