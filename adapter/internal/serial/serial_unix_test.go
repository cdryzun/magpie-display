//go:build darwin || linux

package serial

import (
	"bytes"
	"context"
	"errors"
	"io"
	"log"
	"os"
	"strings"
	"syscall"
	"testing"
	"time"
)

func pipeFD(t *testing.T) (int, int) {
	t.Helper()
	fds := make([]int, 2)
	if err := syscall.Pipe(fds); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		_ = syscall.Close(fds[0])
		_ = syscall.Close(fds[1])
	})
	if err := syscall.SetNonblock(fds[0], true); err != nil {
		t.Fatal(err)
	}
	if err := syscall.SetNonblock(fds[1], true); err != nil {
		t.Fatal(err)
	}
	return fds[0], fds[1]
}

func TestNonblockingWrites(t *testing.T) {
	t.Parallel()

	readFD, writeFD := pipeFD(t)
	port := Port{fd: writeFD, ctx: context.Background()}

	data := []byte("bounded frame\n")
	if n, err := port.Write(data); err != nil || n != len(data) {
		t.Fatalf("Write = (%d, %v)", n, err)
	}
	buf := make([]byte, 100)
	if n, err := syscall.Read(readFD, buf); err != nil || !bytes.Equal(buf[:n], data) {
		t.Fatalf("Read = (%d, %v)", n, err)
	}

	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	port.ctx = ctx
	if _, err := port.Write(data); !errors.Is(err, context.Canceled) {
		t.Fatalf("cancelled write err = %v", err)
	}

	port.ctx = context.Background()
	port.fd = -1
	if _, err := port.Write(data); err == nil {
		t.Error("invalid fd write succeeded")
	}
	if err := port.Close(); err == nil {
		t.Error("invalid fd close succeeded")
	}

	port.fd = writeFD
	timeoutCtx, stop := context.WithTimeout(context.Background(), 30*time.Millisecond)
	defer stop()
	port.ctx = timeoutCtx
	if _, err := port.Write(make([]byte, 1<<20)); !errors.Is(err, context.DeadlineExceeded) {
		t.Fatalf("full pipe timeout err = %v", err)
	}
}

func TestTelemetrySanitizationAndCancellation(t *testing.T) {
	t.Parallel()

	readFD, writeFD := pipeFD(t)
	port := Port{fd: readFD, ctx: context.Background()}

	raw := "status\x1b[31m ready\r\n" + strings.Repeat("x", 300) + "\n\nheap=32768\n"
	if _, err := syscall.Write(writeFD, []byte(raw)); err != nil {
		t.Fatal(err)
	}

	var output bytes.Buffer
	logger := log.New(&output, "", 0)
	ctx, stop := context.WithTimeout(context.Background(), 50*time.Millisecond)
	defer stop()
	if err := port.Telemetry(ctx, logger); !errors.Is(err, context.DeadlineExceeded) {
		t.Fatalf("Telemetry err = %v, want DeadlineExceeded", err)
	}

	logged := output.String()
	if strings.Contains(logged, "\x1b") || strings.Contains(logged, strings.Repeat("x", 100)) || !strings.Contains(logged, "heap=32768") {
		t.Fatalf("unexpected telemetry log: %q", logged)
	}

	port.fd = -1
	if err := port.Telemetry(context.Background(), log.New(io.Discard, "", 0)); err == nil {
		t.Error("invalid telemetry fd succeeded")
	}

	cancelled, cancelNow := context.WithCancel(context.Background())
	cancelNow()
	if err := port.Telemetry(cancelled, logger); !errors.Is(err, context.Canceled) {
		t.Fatalf("cancelled telemetry err = %v", err)
	}
	if err := pause(cancelled); !errors.Is(err, context.Canceled) {
		t.Fatalf("cancelled pause err = %v", err)
	}

	// A zero-byte raw-tty read must still yield to context cancellation.
	devNull, err := os.Open("/dev/null")
	if err != nil {
		t.Fatal(err)
	}
	defer devNull.Close()
	port.fd = int(devNull.Fd())
	ctx, stop = context.WithTimeout(context.Background(), 30*time.Millisecond)
	defer stop()
	if err := port.Telemetry(ctx, log.New(io.Discard, "", 0)); !errors.Is(err, context.DeadlineExceeded) {
		t.Fatalf("zero-byte telemetry err = %v", err)
	}
}
