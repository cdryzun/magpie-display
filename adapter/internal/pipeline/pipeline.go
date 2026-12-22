package pipeline

import (
	"context"
	"errors"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"time"

	"github.com/cdryzun/magpie-display/adapter/internal/config"
	"github.com/cdryzun/magpie-display/adapter/internal/protocol"
	"github.com/cdryzun/magpie-display/adapter/internal/serial"
	"github.com/cdryzun/magpie-display/adapter/internal/server"
	"github.com/cdryzun/magpie-display/adapter/internal/upstream"
)

const (
	httpReadHeaderTimeout = 5 * time.Second
	httpShutdownTimeout   = 2 * time.Second
)

// Fetcher acquires the current Magpie usage snapshot.
type Fetcher interface {
	Fetch(ctx context.Context) (protocol.Snapshot, error)
}

// Env carries environment-supplied secrets injected by the CLI entrypoint.
type Env struct {
	APIKey       string
	DisplayToken string
}

// Stream polls source on interval, encodes each snapshot as a v1 NDJSON frame,
// writes it to output, and notifies any non-nil hooks. When once is true, Stream
// emits one frame and returns the acquisition error (if any).
func Stream(
	ctx context.Context,
	source Fetcher,
	interval time.Duration,
	once bool,
	output io.Writer,
	logger *log.Logger,
	hooks ...func(protocol.Frame),
) error {
	if interval <= 0 {
		return errors.New("interval must be positive")
	}

	ticker := time.NewTicker(interval)
	defer ticker.Stop()

	var tracker protocol.Tracker
	for {
		if err := ctx.Err(); err != nil {
			return err
		}

		snapshot, fetchErr := source.Fetch(ctx)
		if err := ctx.Err(); err != nil {
			return err
		}

		frame := tracker.Next(time.Now(), snapshot, fetchErr)
		data, err := frame.Encode()
		if err != nil {
			return err
		}
		if n, err := output.Write(data); err != nil {
			return fmt.Errorf("write frame: %w", err)
		} else if n != len(data) {
			return io.ErrShortWrite
		}

		for _, hook := range hooks {
			if hook != nil {
				hook(frame)
			}
		}

		if fetchErr != nil {
			logger.Printf("acquisition failed: %v", fetchErr)
		}
		if once {
			return fetchErr
		}

		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-ticker.C:
		}
	}
}

// Run parses CLI arguments, wires the upstream client, optional LAN HTTP snapshot server,
// and optional serial port, then executes the acquisition stream loop until completion or shutdown.
func Run(ctx context.Context, args []string, env Env, stdout, stderr io.Writer) (resultErr error) {
	opts, err := config.Parse(args, stderr)
	if err != nil {
		return err
	}

	apiKey, err := config.LoadAPIKey(opts.APIKeyFile, env.APIKey)
	if err != nil {
		return err
	}

	source, err := upstream.NewClient(
		opts.URL,
		apiKey,
		upstream.WithAllowInsecureHTTP(opts.AllowInsecureHTTP),
		upstream.WithDisplayMode(opts.Listen != ""),
	)
	if err != nil {
		return err
	}

	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	if opts.Duration > 0 {
		var stop context.CancelFunc
		ctx, stop = context.WithTimeout(ctx, opts.Duration)
		defer stop()
	}

	logger := log.New(stderr, "", 0)

	var snapshots *server.SnapshotServer
	if opts.Listen != "" {
		token, err := config.LoadDisplayToken(opts.DisplayTokenFile, env.DisplayToken)
		if err != nil {
			return err
		}

		ln, err := net.Listen("tcp", opts.Listen)
		if err != nil {
			return fmt.Errorf("snapshot listener: %w", err)
		}

		snapshots = server.New(token)
		httpServer := &http.Server{
			Handler:           snapshots,
			ReadHeaderTimeout: httpReadHeaderTimeout,
		}

		serveDone := make(chan struct{})
		var serveErr error
		go func() {
			defer close(serveDone)
			err := httpServer.Serve(ln)
			if err != nil && !errors.Is(err, http.ErrServerClosed) {
				serveErr = err
				logger.Print(err)
				cancel()
			}
		}()

		defer func() {
			shutdownCtx, stop := context.WithTimeout(context.Background(), httpShutdownTimeout)
			defer stop()
			if err := httpServer.Shutdown(shutdownCtx); err != nil && !errors.Is(err, context.DeadlineExceeded) {
				resultErr = errors.Join(resultErr, fmt.Errorf("snapshot listener shutdown: %w", err))
			}
			<-serveDone
			if serveErr != nil {
				if errors.Is(resultErr, context.Canceled) || errors.Is(resultErr, context.DeadlineExceeded) {
					resultErr = nil
				}
				resultErr = errors.Join(resultErr, fmt.Errorf("snapshot listener: %w", serveErr))
			}
		}()
	}

	output := stdout
	if opts.Port != "" && !opts.Once {
		port, err := serial.Open(ctx, opts.Port)
		if err != nil {
			return err
		}
		output = port

		telemetryCtx, stopTelemetry := context.WithCancel(ctx)
		telemetryDone := make(chan error, 1)
		go func() {
			readErr := port.Telemetry(telemetryCtx, logger)
			if readErr != nil && !errors.Is(readErr, context.Canceled) && !errors.Is(readErr, context.DeadlineExceeded) {
				logger.Print(readErr)
				cancel()
			}
			telemetryDone <- readErr
		}()

		defer func() {
			stopTelemetry()
			readErr := <-telemetryDone
			if errors.Is(readErr, context.Canceled) || errors.Is(readErr, context.DeadlineExceeded) {
				readErr = nil
			}
			closeErr := port.Close()
			if readErr != nil || closeErr != nil {
				// Preserve device failures even when they triggered context cancellation.
				if errors.Is(resultErr, context.Canceled) || errors.Is(resultErr, context.DeadlineExceeded) {
					resultErr = nil
				}
				resultErr = errors.Join(resultErr, readErr, closeErr)
			}
		}()
	}

	var publish func(protocol.Frame)
	if snapshots != nil {
		publish = func(frame protocol.Frame) {
			snapshots.Publish(frame, time.Now())
		}
	}

	return Stream(ctx, source, opts.Interval, opts.Once, output, logger, publish)
}
