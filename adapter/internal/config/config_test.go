package config

import (
	"errors"
	"flag"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"
)

func TestParse(t *testing.T) {
	t.Parallel()

	t.Run("defaults", func(t *testing.T) {
		t.Parallel()
		opts, err := Parse(nil, io.Discard)
		if err != nil {
			t.Fatalf("Parse(nil) error = %v", err)
		}
		if opts.URL != DefaultURL {
			t.Errorf("URL = %q, want %q", opts.URL, DefaultURL)
		}
		if opts.AllowInsecureHTTP {
			t.Error("AllowInsecureHTTP = true, want false")
		}
		if opts.Interval != DefaultInterval {
			t.Errorf("Interval = %v, want %v", opts.Interval, DefaultInterval)
		}
		if opts.Port != "" || opts.Listen != "" || opts.Once || opts.Duration != 0 {
			t.Errorf("unexpected non-zero defaults: %+v", opts)
		}
	})

	t.Run("valid flags", func(t *testing.T) {
		t.Parallel()
		args := []string{
			"--url", "http://192.0.2.10:3425",
			"--allow-insecure-http",
			"--port", "/dev/ttyUSB0",
			"--api-key-file", "/tmp/key",
			"--listen", ":3470",
			"--display-token-file", "/tmp/tok",
			"--interval", "3s",
			"--duration", "1m",
			"--once",
		}
		opts, err := Parse(args, io.Discard)
		if err != nil {
			t.Fatalf("Parse(valid) error = %v", err)
		}
		if opts.URL != "http://192.0.2.10:3425" || !opts.AllowInsecureHTTP || opts.Port != "/dev/ttyUSB0" ||
			opts.APIKeyFile != "/tmp/key" || opts.Listen != ":3470" || opts.DisplayTokenFile != "/tmp/tok" ||
			opts.Interval != 3*time.Second || opts.Duration != time.Minute || !opts.Once {
			t.Fatalf("parsed opts mismatch: %+v", opts)
		}
	})

	t.Run("interval boundaries", func(t *testing.T) {
		t.Parallel()
		for _, arg := range []string{"--interval=1s", "--interval=24h"} {
			if _, err := Parse([]string{arg}, io.Discard); err != nil {
				t.Errorf("Parse(%q) unexpected error: %v", arg, err)
			}
		}
	})

	t.Run("invalid arguments", func(t *testing.T) {
		t.Parallel()
		cases := [][]string{
			{"--interval=0"},
			{"--interval=500ms"},
			{"--interval=25h"},
			{"--duration=-1s"},
			{"positional"},
			{"--unknown-flag"},
		}
		for _, args := range cases {
			if _, err := Parse(args, io.Discard); err == nil {
				t.Errorf("Parse(%v) succeeded, want error", args)
			}
		}
	})

	t.Run("help flag", func(t *testing.T) {
		t.Parallel()
		if _, err := Parse([]string{"--help"}, io.Discard); !errors.Is(err, flag.ErrHelp) {
			t.Fatalf("Parse(--help) err = %v, want flag.ErrHelp", err)
		}
	})
}

func TestLoadAPIKey(t *testing.T) {
	t.Parallel()

	key, err := LoadAPIKey("", "  fixture-key\n")
	if err != nil || key != "fixture-key" {
		t.Fatalf("LoadAPIKey(env) = %q, %v", key, err)
	}

	for _, bad := range []string{"", "   ", "a\nb", "a\rb", "a\x00b", strings.Repeat("a", MaxAPIKeyBytes+1)} {
		if _, err := LoadAPIKey("", bad); err == nil {
			t.Errorf("LoadAPIKey accepted invalid value len=%d", len(bad))
		}
	}

	dir := t.TempDir()
	path := filepath.Join(dir, "api-key")
	if err := os.WriteFile(path, []byte("file-key\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	if key, err := LoadAPIKey(path, "env-key"); err != nil || key != "file-key" {
		t.Fatalf("LoadAPIKey(file) = %q, %v", key, err)
	}

	if runtime.GOOS != "windows" {
		for _, mode := range []os.FileMode{0o644, 0o640, 0o604} {
			if err := os.Chmod(path, mode); err != nil {
				t.Fatal(err)
			}
			if _, err := LoadAPIKey(path, ""); err == nil {
				t.Errorf("LoadAPIKey accepted mode %#o", mode)
			}
		}
		if err := os.Chmod(path, 0o600); err != nil {
			t.Fatal(err)
		}
	}

	if _, err := LoadAPIKey(dir, ""); err == nil {
		t.Error("LoadAPIKey accepted directory")
	}
	if _, err := LoadAPIKey(filepath.Join(dir, "missing"), ""); err == nil {
		t.Error("LoadAPIKey accepted missing file")
	}

	if err := os.WriteFile(path, []byte(strings.Repeat("a", MaxAPIKeyBytes+1)), 0o600); err != nil {
		t.Fatal(err)
	}
	if _, err := LoadAPIKey(path, ""); err == nil {
		t.Error("LoadAPIKey accepted oversized file")
	}
}

func TestLoadDisplayToken(t *testing.T) {
	t.Parallel()

	token, err := LoadDisplayToken("", "  lan-token\n")
	if err != nil || token != "lan-token" {
		t.Fatalf("LoadDisplayToken(env) = %q, %v", token, err)
	}

	for _, bad := range []string{"", "a\nb", "a\x00b", strings.Repeat("t", MaxDisplayTokenBytes+1)} {
		if _, err := LoadDisplayToken("", bad); err == nil {
			t.Errorf("LoadDisplayToken accepted invalid token len=%d", len(bad))
		}
	}

	dir := t.TempDir()
	path := filepath.Join(dir, "display-token")
	if err := os.WriteFile(path, []byte("file-token\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	if token, err := LoadDisplayToken(path, "env-token"); err != nil || token != "file-token" {
		t.Fatalf("LoadDisplayToken(file) = %q, %v", token, err)
	}

	if runtime.GOOS != "windows" {
		if err := os.Chmod(path, 0o644); err != nil {
			t.Fatal(err)
		}
		if _, err := LoadDisplayToken(path, ""); err == nil {
			t.Error("LoadDisplayToken accepted world-readable file")
		}
	}
}
