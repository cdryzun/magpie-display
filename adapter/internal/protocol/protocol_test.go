package protocol

import (
	"bytes"
	"encoding/json"
	"errors"
	"math"
	"strings"
	"testing"
	"time"
)

func TestASCIILabel(t *testing.T) {
	t.Parallel()

	tests := []struct {
		name  string
		input string
		limit int
		want  string
	}{
		{"empty", "", 40, "--"},
		{"whitespace", "   \t  ", 40, "?"},
		{"spaces only", "    ", 40, "--"},
		{"zero limit", "hello", 0, "--"},
		{"printable", "50.0% left", 40, "50.0% left"},
		{"truncated", "abcdefghij", 5, "abcde"},
		{"non-ascii and ctrl", "中文\x00\n\x1b[31m", 32, "?????[31m"},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			t.Parallel()
			if got := ASCIILabel(tt.input, tt.limit); got != tt.want {
				t.Errorf("ASCIILabel(%q, %d) = %q, want %q", tt.input, tt.limit, got, tt.want)
			}
		})
	}
}

func TestFrameEncodeV1AndV3(t *testing.T) {
	t.Parallel()

	t.Run("v1 bounds and 13 fields", func(t *testing.T) {
		t.Parallel()
		for _, label := range []string{
			strings.Repeat(`"`, 100),
			strings.Repeat(`\`, 100),
			strings.Repeat("<>&", 100),
			"中文\x00\n\x1b[31m",
		} {
			frame := Frame{
				Version:     VersionV1,
				Seq:         math.MaxUint32,
				Age:         math.MaxUint32,
				Calls:       math.MaxUint64,
				Errors:      math.MaxUint64,
				Input:       math.MaxUint64,
				Output:      math.MaxUint64,
				Cache:       math.MaxUint64,
				Reason:      math.MaxUint64,
				TTFT:        math.MaxUint32,
				Quota:       label,
				Scope:       label,
				CostMicros:  999,
				Retries:     5,
				Sessions:    3,
				Unpriced:    1,
				SpeedTenths: 450,
				Timed:       10,
			}
			data, err := frame.Encode()
			if err != nil {
				t.Fatalf("Encode(v1) error = %v", err)
			}
			if len(data) > MaxFrameBytes || data[len(data)-1] != '\n' || bytes.Count(data, []byte{'\n'}) != 1 {
				t.Fatalf("bad frame framing: len=%d", len(data))
			}
			for _, b := range data {
				if b > 127 || (b < 32 && b != '\n') {
					t.Fatalf("non-ASCII byte %d in encoded frame", b)
				}
			}

			var raw map[string]json.RawMessage
			if err := json.Unmarshal(data, &raw); err != nil {
				t.Fatal(err)
			}
			if len(raw) != 13 {
				t.Fatalf("v1 field count = %d, want 13: %s", len(raw), data)
			}

			var decoded Frame
			if err := json.Unmarshal(data, &decoded); err != nil {
				t.Fatal(err)
			}
			if len(decoded.Quota) > MaxQuotaLabelBytes || len(decoded.Scope) > MaxScopeLabelBytes {
				t.Fatalf("label exceeded bounds: quota=%d scope=%d", len(decoded.Quota), len(decoded.Scope))
			}
			if decoded.Input != math.MaxUint64 {
				t.Fatalf("lost uint64 precision: got %d", decoded.Input)
			}
		}
	})

	t.Run("v3 always serializes 19 fields including zeros", func(t *testing.T) {
		t.Parallel()
		frame := Frame{
			Version:    VersionV3,
			Seq:        42,
			OK:         true,
			Calls:      12,
			Errors:     1,
			CostMicros: 1234567,
			Quota:      "80.0% left",
			Scope:      "alpha/weekly",
		}
		data, err := frame.Encode()
		if err != nil {
			t.Fatalf("Encode(v3) error = %v", err)
		}
		if len(data) > MaxFrameBytes || data[len(data)-1] != '\n' {
			t.Fatalf("bad v3 framing: len=%d", len(data))
		}
		var raw map[string]json.RawMessage
		if err := json.Unmarshal(data, &raw); err != nil {
			t.Fatal(err)
		}
		if len(raw) != 19 {
			t.Fatalf("v3 field count = %d, want 19: %s", len(raw), data)
		}
		if string(raw["v"]) != "3" || string(raw["speed_tenths"]) != "0" || string(raw["cost_usd_micros"]) != "1234567" {
			t.Fatalf("unexpected v3 fields: %s", data)
		}
	})

	t.Run("validation errors", func(t *testing.T) {
		t.Parallel()
		if _, err := (Frame{}).Encode(); err == nil {
			t.Error("accepted version 0")
		}
		if _, err := (Frame{Version: 2}).Encode(); err == nil {
			t.Error("accepted version 2")
		}
		if _, err := (Frame{Version: VersionV1, Calls: 1, Errors: 2}).Encode(); err == nil {
			t.Error("accepted errors > calls")
		}
		oversize := Frame{
			Version:     VersionV3,
			Seq:         math.MaxUint32,
			Age:         math.MaxUint32,
			Calls:       math.MaxUint64,
			Errors:      math.MaxUint64,
			Input:       math.MaxUint64,
			Output:      math.MaxUint64,
			Cache:       math.MaxUint64,
			Reason:      math.MaxUint64,
			TTFT:        math.MaxUint32,
			CostMicros:  math.MaxUint64,
			Retries:     math.MaxUint64,
			Sessions:    math.MaxUint64,
			Unpriced:    math.MaxUint64,
			SpeedTenths: math.MaxUint32,
			Timed:       math.MaxUint64,
			Quota:       strings.Repeat("<>&", 40),
			Scope:       strings.Repeat("<>&", 40),
		}
		if _, err := oversize.Encode(); err == nil {
			t.Error("accepted frame exceeding 768 bytes")
		}
	})
}

func TestTrackerFreshStaleAndClamping(t *testing.T) {
	t.Parallel()

	now := time.Unix(100000, 0)
	var tracker Tracker
	failure := errors.New("fixture failure")

	first := tracker.Next(now, Snapshot{}, failure)
	if first.OK || first.Age != 60 || first.Seq != 1 || first.Version != VersionV1 {
		t.Fatalf("first = %+v", first)
	}

	second := tracker.Next(now.Add(15*time.Second), Snapshot{}, failure)
	if second.OK || second.Age != 75 || second.Seq != 2 {
		t.Fatalf("second = %+v", second)
	}

	snap := Snapshot{
		Calls:      15,
		Input:      math.MaxUint64,
		CostMicros: 500000,
		Quota:      "50.0% left",
		Scope:      "provider/window",
		Agents:     []DisplayRow{{Name: "agent-a", Value: "15 calls"}},
	}
	okFrame := tracker.Next(now.Add(20*time.Second), snap, nil)
	if !okFrame.OK || okFrame.Age != 0 || okFrame.Seq != 3 || okFrame.CostMicros != 500000 {
		t.Fatalf("okFrame = %+v", okFrame)
	}

	stale := tracker.Next(now.Add(86*time.Second), Snapshot{Calls: 1}, failure)
	if stale.OK || stale.Age != 66 || stale.Calls != 15 || stale.Input != math.MaxUint64 || stale.Quota != "50.0% left" {
		t.Fatalf("stale = %+v", stale)
	}

	backwards := tracker.Next(now, Snapshot{}, failure)
	if backwards.Age != 0 {
		t.Fatalf("backwards age = %d, want 0", backwards.Age)
	}

	tracker.seq = math.MaxUint32
	clamped := tracker.Next(now.Add(time.Duration(math.MaxUint32+100)*time.Second), Snapshot{}, failure)
	if clamped.Seq != 0 || clamped.Age != math.MaxUint32 {
		t.Fatalf("clamped = %+v", clamped)
	}
}
