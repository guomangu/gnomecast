// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"errors"
	"regexp"
	"time"
)

// An ambiguous receiver stop closes the current item without advancing a queue.
var errUnconfirmedEnd = errors.New("receiver stopped without end-of-track evidence")

var trackClock = regexp.MustCompile(`^([0-9]{1,6}):([0-5][0-9]):([0-5][0-9](?:\.[0-9]{1,9})?)$`)

func trackTime(value string) time.Duration {
	parts := trackClock.FindStringSubmatch(value)
	if parts == nil {
		return -1
	}
	d, err := time.ParseDuration(parts[1] + "h" + parts[2] + "m" + parts[3] + "s")
	if err != nil {
		return -1
	}
	return d
}

func atTrackEnd(duration, position, reportedURI, mediaURL string) bool {
	if reportedURI != "" && reportedURI != mediaURL {
		return false
	}
	total := trackTime(duration)
	return total > 0 && trackTime(position) == total
}
