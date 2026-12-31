// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"context"
	"encoding/xml"
	"fmt"
	"io"
	"net/http"
	"strings"
	"time"

	"go2tv.app/go2tv/v3/soapcalls"
)

type dlnaSeekTransport interface {
	dlnaTransport
	SeekSoapCallContext(context.Context, string) error
}

func dlnaActionsAllowSeek(data []byte) bool {
	var response struct {
		Actions string `xml:"Body>GetCurrentTransportActionsResponse>Actions"`
	}
	if xml.Unmarshal(data, &response) != nil {
		return false
	}
	for _, action := range strings.Split(response.Actions, ",") {
		if strings.EqualFold(strings.TrimSpace(action), "Seek") {
			return true
		}
	}
	return false
}

// Use only the validated AVTransport endpoint, without following redirects.
func dlnaAllowsSeek(ctx context.Context, client *http.Client, control string) bool {
	const body = `<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" s:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body><u:GetCurrentTransportActions xmlns:u="urn:schemas-upnp-org:service:AVTransport:1"><InstanceID>0</InstanceID></u:GetCurrentTransportActions></s:Body></s:Envelope>`
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, control, strings.NewReader(body))
	if err != nil {
		return false
	}
	req.Header.Set("Content-Type", `text/xml; charset="utf-8"`)
	req.Header.Set("SOAPAction", `"urn:schemas-upnp-org:service:AVTransport:1#GetCurrentTransportActions"`)
	resp, err := client.Do(req)
	if err != nil {
		return false
	}
	defer resp.Body.Close()
	const limit = 32768
	data, err := io.ReadAll(io.LimitReader(resp.Body, limit+1))
	return err == nil && resp.StatusCode == http.StatusOK && len(data) <= limit && dlnaActionsAllowSeek(data)
}

func dlnaPosition(ctx context.Context, tv dlnaTransport, uri string) (pos, total int64, replaced bool) {
	info, err := tv.GetPositionInfoContext(ctx)
	if err != nil || info.TrackURI == "" {
		return -1, -1, false
	}
	if info.TrackURI != uri {
		return -1, -1, true
	}
	p, d := trackTime(info.RelTime), trackTime(info.TrackDuration)
	pos, total = -1, -1
	if p >= 0 {
		pos = p.Milliseconds()
	}
	if d >= time.Millisecond {
		total = d.Milliseconds()
		if pos > total {
			pos = -1
		}
	}
	return pos, total, false
}

func seekDLNA(ctx context.Context, tv dlnaSeekTransport, uri string, target int64, paused bool) (pos, total int64, replaced bool) {
	if ctx.Err() != nil || target < 0 {
		return -1, -1, false
	}
	state, err := tv.GetTransportInfoContext(ctx)
	if err != nil || len(state) == 0 || (state[0] == "PAUSED_PLAYBACK") != paused || (state[0] != "PLAYING" && state[0] != "PAUSED_PLAYBACK") {
		return -1, -1, false
	}
	pos, total, replaced = dlnaPosition(ctx, tv, uri)
	if pos < 0 || target >= total || ctx.Err() != nil {
		return -1, -1, replaced
	}
	clock := fmt.Sprintf("%02d:%02d:%02d", target/3600000, target/60000%60, target/1000%60)
	if target%1000 != 0 {
		clock += fmt.Sprintf(".%03d", target%1000)
	}
	if tv.SeekSoapCallContext(ctx, clock) != nil {
		return -1, -1, false
	}
	check, cancel := context.WithTimeout(ctx, 1500*time.Millisecond)
	defer cancel()
	restored := false
	for check.Err() == nil {
		status, e := tv.GetTransportInfoContext(check)
		if e != nil || len(status) == 0 {
			break
		}
		pos, total, replaced = dlnaPosition(check, tv, uri)
		if replaced || check.Err() != nil {
			return -1, -1, replaced
		}
		if state[0] == "PAUSED_PLAYBACK" && status[0] == "PLAYING" && !restored && pos >= 0 {
			if tv.PlayPauseStopSoapCallContext(check, "Pause") != nil {
				break
			}
			restored = true
			continue
		}
		if status[0] == state[0] && pos >= 0 && total > target && pos-target <= 1500 && target-pos <= 1500 {
			return pos, total, false
		}
		select {
		case <-check.Done():
		case <-time.After(150 * time.Millisecond):
		}
	}
	return -1, -1, false
}
