//go:build darwin || linux

package serial

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"log"
	"os/exec"
	"runtime"
	"syscall"
	"time"

	"github.com/cdryzun/magpie-display/adapter/internal/protocol"
)

const (
	writeTimeout        = 2 * time.Second
	configureTimeout    = 3 * time.Second
	retryPause          = 20 * time.Millisecond
	maxTelemetryLineLen = 256
)

// Port represents an open POSIX non-blocking serial device configured at 115200 8N1.
type Port struct {
	fd  int
	ctx context.Context
}

var _ io.WriteCloser = (*Port)(nil)

// Open validates, opens, and configures a POSIX serial device at 115200 8N1 raw mode.
func Open(ctx context.Context, path string) (*Port, error) {
	if err := ValidatePort(path); err != nil {
		return nil, err
	}
	args, err := ConfigureArgs(runtime.GOOS, path)
	if err != nil {
		return nil, err
	}

	fd, err := syscall.Open(path, syscall.O_RDWR|syscall.O_NOCTTY|syscall.O_NONBLOCK|syscall.O_CLOEXEC, 0)
	if err != nil {
		return nil, fmt.Errorf("open serial port: %w", err)
	}
	port := &Port{fd: fd, ctx: ctx}

	configCtx, cancel := context.WithTimeout(ctx, configureTimeout)
	defer cancel()
	// Keeping the fd open while applying -hupcl prevents close-induced DTR resets.
	if err := exec.CommandContext(configCtx, "stty", args...).Run(); err != nil {
		closeErr := port.Close()
		return nil, errors.Join(fmt.Errorf("configure serial port: %w", err), closeErr)
	}
	return port, nil
}

// Close closes the underlying file descriptor.
func (p *Port) Close() error {
	return syscall.Close(p.fd)
}

func pause(ctx context.Context) error {
	timer := time.NewTimer(retryPause)
	defer timer.Stop()
	select {
	case <-ctx.Done():
		return ctx.Err()
	case <-timer.C:
		return nil
	}
}

// Write writes data to the serial port with non-blocking retries bounded by writeTimeout.
func (p *Port) Write(data []byte) (int, error) {
	ctx, cancel := context.WithTimeout(p.ctx, writeTimeout)
	defer cancel()

	total := 0
	for total < len(data) {
		if err := ctx.Err(); err != nil {
			return total, err
		}
		n, err := syscall.Write(p.fd, data[total:])
		if n > 0 {
			total += n
		}
		if err != nil && !errors.Is(err, syscall.EAGAIN) && !errors.Is(err, syscall.EINTR) {
			return total, err
		}
		if total < len(data) {
			if err := pause(ctx); err != nil {
				return total, err
			}
		}
	}
	return total, nil
}

// Telemetry continuously reads sanitized device log lines from the serial port until
// ctx is cancelled or a fatal read error occurs. Lines longer than 256 bytes are dropped.
func (p *Port) Telemetry(ctx context.Context, logger *log.Logger) error {
	buf := make([]byte, maxTelemetryLineLen)
	line := make([]byte, 0, maxTelemetryLineLen)
	dropping := false

	for {
		if err := ctx.Err(); err != nil {
			return err
		}
		n, err := syscall.Read(p.fd, buf)
		if n > 0 {
			for _, b := range buf[:n] {
				switch {
				case b == '\n':
					if !dropping && len(bytes.TrimSpace(line)) > 0 {
						logger.Printf("device: %s", protocol.ASCIILabel(string(line), maxTelemetryLineLen))
					}
					line = line[:0]
					dropping = false
				case !dropping:
					if len(line) == maxTelemetryLineLen {
						line = line[:0]
						dropping = true
					} else {
						line = append(line, b)
					}
				}
			}
		}
		if err != nil && !errors.Is(err, syscall.EAGAIN) && !errors.Is(err, syscall.EINTR) {
			return fmt.Errorf("read device telemetry: %w", err)
		}
		if err != nil || n == 0 {
			// Raw TTY descriptors may return 0 bytes without EOF; yield so cancellation is responsive.
			if err := pause(ctx); err != nil {
				return err
			}
		}
	}
}
