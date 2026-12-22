package main

import (
	"bytes"
	"context"
	"errors"
	"flag"
	"fmt"
	"io"
	"runtime"
	"testing"

	"github.com/cdryzun/magpie-display/adapter/internal/pipeline"
)

func TestRunCLIVersionAndRouting(t *testing.T) {
	t.Parallel()

	want := fmt.Sprintf("magpie-adapter v0.9.0 (%s/%s)\n", runtime.GOOS, runtime.GOARCH)
	for _, arg := range []string{"version", "--version", "-version"} {
		var out bytes.Buffer
		if err := runCLI(context.Background(), []string{arg}, "v0.9.0", pipeline.Env{}, &out, io.Discard); err != nil {
			t.Fatalf("runCLI(%q) error = %v", arg, err)
		}
		if out.String() != want {
			t.Errorf("runCLI(%q) = %q, want %q", arg, out.String(), want)
		}
	}

	if err := runCLI(context.Background(), []string{"server", "--help"}, "v0.9.0", pipeline.Env{}, io.Discard, io.Discard); !errors.Is(err, flag.ErrHelp) {
		t.Fatalf("runCLI(server --help) = %v, want flag.ErrHelp", err)
	}

	var dryOut bytes.Buffer
	if err := runCLI(context.Background(), []string{"server", "install", "--manager", "systemd", "--dry-run"}, "v0.9.0", pipeline.Env{}, &dryOut, io.Discard); err != nil {
		t.Fatalf("runCLI(server install --dry-run) error = %v", err)
	}

	// Default flag invocation still routes directly to pipeline.Run.
	if err := runCLI(context.Background(), []string{"--help"}, "v0.9.0", pipeline.Env{}, io.Discard, io.Discard); !errors.Is(err, flag.ErrHelp) {
		t.Fatalf("runCLI(--help) = %v, want flag.ErrHelp", err)
	}
}
