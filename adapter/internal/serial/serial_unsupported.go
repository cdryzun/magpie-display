//go:build !darwin && !linux

package serial

import (
	"context"
	"errors"
	"io"
	"log"
)

var errUnsupportedOS = errors.New("serial mode supports Darwin and Linux only")

// Port is a stub serial handle on platforms without POSIX serial support.
type Port struct{}

var _ io.WriteCloser = (*Port)(nil)

// Open returns an unsupported-platform error on non-Darwin/Linux operating systems.
func Open(context.Context, string) (*Port, error) {
	return nil, errUnsupportedOS
}

// Write always fails on unsupported platforms.
func (*Port) Write([]byte) (int, error) {
	return 0, errUnsupportedOS
}

// Close always returns nil on unsupported platforms.
func (*Port) Close() error {
	return nil
}

// Telemetry always fails on unsupported platforms.
func (*Port) Telemetry(context.Context, *log.Logger) error {
	return errUnsupportedOS
}
