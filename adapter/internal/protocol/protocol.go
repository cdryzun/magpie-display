package protocol

import (
	"encoding/json"
	"errors"
	"fmt"
	"math"
	"strings"
	"time"
)

const (
	// MaxFrameBytes is the maximum encoded NDJSON line length including trailing LF.
	MaxFrameBytes = 768

	// MaxQuotaLabelBytes is the maximum printable ASCII length of Frame.Quota.
	MaxQuotaLabelBytes = 40

	// MaxScopeLabelBytes is the maximum printable ASCII length of Frame.Scope.
	MaxScopeLabelBytes = 32

	// VersionV1 is the 13-field NDJSON serial wire version.
	VersionV1 = 1

	// VersionV3 is the 19-field NDJSON LAN snapshot wire version.
	VersionV3 = 3

	neverAcquiredBaseAgeSeconds = 60.0
)

// DisplayRow is a sanitized name/value row rendered on the Agents and Providers pages.
type DisplayRow struct {
	Name  string `json:"name"`
	Value string `json:"value"`
}

// Snapshot holds today's aggregate usage counters and display metadata acquired from Magpie.
type Snapshot struct {
	Agents      []DisplayRow
	Providers   []DisplayRow
	Calls       uint64
	Errors      uint64
	Input       uint64
	Output      uint64
	Cache       uint64
	Reason      uint64
	TTFT        uint32
	CostMicros  uint64
	Retries     uint64
	Sessions    uint64
	Unpriced    uint64
	Timed       uint64
	SpeedTenths uint32
	Quota       string
	Scope       string
}

// Frame is the versioned wire contract exchanged with the display over serial (v1) or HTTP (v3).
type Frame struct {
	Agents      []DisplayRow `json:"-"`
	Providers   []DisplayRow `json:"-"`
	Version     int          `json:"v"`
	Seq         uint32       `json:"seq"`
	Age         uint32       `json:"age"`
	OK          bool         `json:"ok"`
	Calls       uint64       `json:"calls"`
	Errors      uint64       `json:"errors"`
	Input       uint64       `json:"input"`
	Output      uint64       `json:"output"`
	Cache       uint64       `json:"cache"`
	Reason      uint64       `json:"reason"`
	TTFT        uint32       `json:"ttft"`
	Quota       string       `json:"quota"`
	Scope       string       `json:"scope"`
	CostMicros  uint64       `json:"cost_usd_micros,omitempty"`
	Retries     uint64       `json:"retries,omitempty"`
	Sessions    uint64       `json:"sessions,omitempty"`
	Unpriced    uint64       `json:"unpriced,omitempty"`
	SpeedTenths uint32       `json:"speed_tenths,omitempty"`
	Timed       uint64       `json:"timed,omitempty"`
}

type wireV1 struct {
	Version int    `json:"v"`
	Seq     uint32 `json:"seq"`
	Age     uint32 `json:"age"`
	OK      bool   `json:"ok"`
	Calls   uint64 `json:"calls"`
	Errors  uint64 `json:"errors"`
	Input   uint64 `json:"input"`
	Output  uint64 `json:"output"`
	Cache   uint64 `json:"cache"`
	Reason  uint64 `json:"reason"`
	TTFT    uint32 `json:"ttft"`
	Quota   string `json:"quota"`
	Scope   string `json:"scope"`
}

type wireV3 struct {
	Version     int    `json:"v"`
	Seq         uint32 `json:"seq"`
	Age         uint32 `json:"age"`
	OK          bool   `json:"ok"`
	Calls       uint64 `json:"calls"`
	Errors      uint64 `json:"errors"`
	Input       uint64 `json:"input"`
	Output      uint64 `json:"output"`
	Cache       uint64 `json:"cache"`
	Reason      uint64 `json:"reason"`
	TTFT        uint32 `json:"ttft"`
	Quota       string `json:"quota"`
	Scope       string `json:"scope"`
	CostMicros  uint64 `json:"cost_usd_micros"`
	Retries     uint64 `json:"retries"`
	Sessions    uint64 `json:"sessions"`
	Unpriced    uint64 `json:"unpriced"`
	SpeedTenths uint32 `json:"speed_tenths"`
	Timed       uint64 `json:"timed"`
}

// ASCIILabel truncates value to at most limit printable ASCII bytes (replacing
// non-printable or non-ASCII runes with '?') and returns "--" when empty.
func ASCIILabel(value string, limit int) string {
	if limit <= 0 {
		return "--"
	}
	var b strings.Builder
	b.Grow(min(len(value), limit))
	for _, r := range value {
		if b.Len() == limit {
			break
		}
		if r < 32 || r > 126 {
			r = '?'
		}
		b.WriteByte(byte(r))
	}
	trimmed := strings.TrimSpace(b.String())
	if trimmed == "" {
		return "--"
	}
	return trimmed
}

// Encode validates the frame, sanitizes its labels, and serializes it as a single
// LF-terminated ASCII JSON line bounded by MaxFrameBytes.
func (f Frame) Encode() ([]byte, error) {
	if (f.Version != VersionV1 && f.Version != VersionV3) || f.Errors > f.Calls {
		return nil, errors.New("invalid frame version or counters")
	}

	quota := ASCIILabel(f.Quota, MaxQuotaLabelBytes)
	scope := ASCIILabel(f.Scope, MaxScopeLabelBytes)

	var payload any
	switch f.Version {
	case VersionV1:
		payload = wireV1{
			Version: VersionV1,
			Seq:     f.Seq,
			Age:     f.Age,
			OK:      f.OK,
			Calls:   f.Calls,
			Errors:  f.Errors,
			Input:   f.Input,
			Output:  f.Output,
			Cache:   f.Cache,
			Reason:  f.Reason,
			TTFT:    f.TTFT,
			Quota:   quota,
			Scope:   scope,
		}
	case VersionV3:
		payload = wireV3{
			Version:     VersionV3,
			Seq:         f.Seq,
			Age:         f.Age,
			OK:          f.OK,
			Calls:       f.Calls,
			Errors:      f.Errors,
			Input:       f.Input,
			Output:      f.Output,
			Cache:       f.Cache,
			Reason:      f.Reason,
			TTFT:        f.TTFT,
			Quota:       quota,
			Scope:       scope,
			CostMicros:  f.CostMicros,
			Retries:     f.Retries,
			Sessions:    f.Sessions,
			Unpriced:    f.Unpriced,
			SpeedTenths: f.SpeedTenths,
			Timed:       f.Timed,
		}
	}

	data, err := json.Marshal(payload)
	if err != nil {
		return nil, fmt.Errorf("encode frame: %w", err)
	}
	data = append(data, '\n')
	if len(data) > MaxFrameBytes {
		return nil, fmt.Errorf("frame exceeds %d bytes", MaxFrameBytes)
	}
	return data, nil
}

// Tracker maintains monotonic sequence numbers, staleness age, and last-known-good
// snapshot retention across acquisition attempts. Its zero value is ready to use.
type Tracker struct {
	created time.Time
	updated time.Time
	seq     uint32
	last    Snapshot
}

// Next advances the tracker for an acquisition attempt at now. On success (fetchErr == nil),
// snapshot becomes the last-known-good reading and age resets to 0. On failure, the previous
// snapshot is retained and age continues advancing (starting at 60s if never acquired).
func (t *Tracker) Next(now time.Time, snapshot Snapshot, fetchErr error) Frame {
	if t.created.IsZero() {
		t.created = now
	}
	if fetchErr == nil {
		t.last = snapshot
		t.updated = now
	}
	t.seq++

	var elapsed float64
	if t.updated.IsZero() {
		elapsed = neverAcquiredBaseAgeSeconds + now.Sub(t.created).Seconds()
	} else {
		elapsed = now.Sub(t.updated).Seconds()
	}
	elapsed = math.Max(0, math.Min(math.MaxUint32, elapsed))

	return Frame{
		Agents:      t.last.Agents,
		Providers:   t.last.Providers,
		Version:     VersionV1,
		Seq:         t.seq,
		Age:         uint32(elapsed),
		OK:          fetchErr == nil,
		Calls:       t.last.Calls,
		Errors:      t.last.Errors,
		Input:       t.last.Input,
		Output:      t.last.Output,
		Cache:       t.last.Cache,
		Reason:      t.last.Reason,
		TTFT:        t.last.TTFT,
		Quota:       t.last.Quota,
		Scope:       t.last.Scope,
		CostMicros:  t.last.CostMicros,
		Retries:     t.last.Retries,
		Sessions:    t.last.Sessions,
		Unpriced:    t.last.Unpriced,
		SpeedTenths: t.last.SpeedTenths,
		Timed:       t.last.Timed,
	}
}
