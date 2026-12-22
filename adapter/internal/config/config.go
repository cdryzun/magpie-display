package config

import (
	"errors"
	"flag"
	"io"
	"os"
	"runtime"
	"strings"
	"time"
)

const (
	// DefaultURL points to a local Magpie instance over loopback HTTP.
	DefaultURL = "http://127.0.0.1:3425"

	// DefaultInterval is the default upstream polling interval.
	DefaultInterval = 5 * time.Second

	// MinInterval is the shortest permitted acquisition interval.
	MinInterval = time.Second

	// MaxInterval is the longest permitted acquisition interval.
	MaxInterval = 24 * time.Hour

	// MaxAPIKeyBytes is the maximum length of an upstream Magpie API key.
	MaxAPIKeyBytes = 8192

	// MaxDisplayTokenBytes is the maximum length of a LAN display Bearer token.
	MaxDisplayTokenBytes = 256
)

// Options holds validated CLI flags for magpie-adapter.
type Options struct {
	URL               string
	AllowInsecureHTTP bool
	Port              string
	APIKeyFile        string
	Listen            string
	DisplayTokenFile  string
	Interval          time.Duration
	Duration          time.Duration
	Once              bool
}

// Parse parses and validates CLI arguments. Flag usage and errors are written to stderr.
func Parse(args []string, stderr io.Writer) (Options, error) {
	var opts Options
	fs := flag.NewFlagSet("magpie-adapter", flag.ContinueOnError)
	fs.SetOutput(stderr)

	fs.StringVar(&opts.URL, "url", DefaultURL, "Magpie API origin (HTTPS, or loopback HTTP)")
	fs.BoolVar(&opts.AllowInsecureHTTP, "allow-insecure-http", false, "allow plain HTTP for non-loopback LAN Magpie origins")
	fs.StringVar(&opts.Port, "port", "", "serial device path, e.g. /dev/ttyUSB0 (stdout only when empty)")
	fs.StringVar(&opts.APIKeyFile, "api-key-file", "", "read upstream API key from a mode-600 file instead of MAGPIE_API_KEY")
	fs.StringVar(&opts.Listen, "listen", "", "LAN snapshot HTTP listen address, e.g. :3470 (disabled when empty)")
	fs.StringVar(&opts.DisplayTokenFile, "display-token-file", "", "read LAN display token from a mode-600 file instead of MAGPIE_DISPLAY_TOKEN")
	fs.DurationVar(&opts.Interval, "interval", DefaultInterval, "acquisition interval, from 1s to 24h")
	fs.DurationVar(&opts.Duration, "duration", 0, "optional maximum run duration, e.g. 1m")
	fs.BoolVar(&opts.Once, "once", false, "emit one JSON frame to stdout without opening the serial device")

	if err := fs.Parse(args); err != nil {
		return opts, err
	}
	if fs.NArg() != 0 {
		return opts, errors.New("unexpected positional arguments")
	}
	if opts.Interval < MinInterval || opts.Interval > MaxInterval {
		return opts, errors.New("interval must be between 1s and 24h")
	}
	if opts.Duration < 0 {
		return opts, errors.New("duration must not be negative")
	}
	return opts, nil
}

// ReadProtectedFile reads a regular secret file bounded to MaxAPIKeyBytes.
// On Unix systems, group and other permission bits must be zero (mode 0600 or stricter).
func ReadProtectedFile(path string) (string, error) {
	file, err := os.Open(path)
	if err != nil {
		return "", errors.New("cannot open protected key file")
	}
	defer file.Close()

	info, err := file.Stat()
	if err != nil || !info.Mode().IsRegular() {
		return "", errors.New("protected key file must be a regular file")
	}
	if runtime.GOOS != "windows" && info.Mode().Perm()&0o077 != 0 {
		return "", errors.New("protected key file must not be accessible to group or others (use mode 600)")
	}

	data, err := io.ReadAll(io.LimitReader(file, MaxAPIKeyBytes+1))
	if err != nil || len(data) > MaxAPIKeyBytes {
		return "", errors.New("cannot read protected key file or file exceeds 8192 bytes")
	}
	return string(data), nil
}

// LoadAPIKey loads and validates the upstream Magpie API key from filePath (if set) or envValue.
func LoadAPIKey(filePath, envValue string) (string, error) {
	value, err := loadSecret(filePath, envValue, MaxAPIKeyBytes)
	if err != nil {
		if errors.Is(err, errInvalidSecret) {
			return "", errors.New("set MAGPIE_API_KEY or provide a valid --api-key-file")
		}
		return "", err
	}
	return value, nil
}

// LoadDisplayToken loads and validates the LAN snapshot Bearer token from filePath (if set) or envValue.
func LoadDisplayToken(filePath, envValue string) (string, error) {
	value, err := loadSecret(filePath, envValue, MaxDisplayTokenBytes)
	if err != nil {
		if errors.Is(err, errInvalidSecret) {
			return "", errors.New("set MAGPIE_DISPLAY_TOKEN or provide --display-token-file when --listen is enabled")
		}
		return "", err
	}
	return value, nil
}

var errInvalidSecret = errors.New("invalid secret")

func loadSecret(filePath, envValue string, maxLen int) (string, error) {
	raw := envValue
	if filePath != "" {
		content, err := ReadProtectedFile(filePath)
		if err != nil {
			return "", err
		}
		raw = content
	}
	value := strings.TrimSpace(raw)
	if value == "" || len(value) > maxLen || strings.ContainsAny(value, "\r\n\x00") {
		return "", errInvalidSecret
	}
	return value, nil
}
