package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"os/signal"
	"runtime"
	"syscall"

	"github.com/cdryzun/magpie-display/adapter/internal/pipeline"
	"github.com/cdryzun/magpie-display/adapter/internal/service"
)

var version = "dev"

func runCLI(ctx context.Context, args []string, ver string, env pipeline.Env, stdout, stderr io.Writer) error {
	if len(args) > 0 {
		switch args[0] {
		case "version", "--version", "-version":
			fmt.Fprintf(stdout, "magpie-adapter %s (%s/%s)\n", ver, runtime.GOOS, runtime.GOARCH)
			return nil
		case "server":
			return service.Run(ctx, args[1:], ver, stdout, stderr)
		}
	}
	return pipeline.Run(ctx, args, env, stdout, stderr)
}

func main() {
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	env := pipeline.Env{
		APIKey:       os.Getenv("MAGPIE_API_KEY"),
		DisplayToken: os.Getenv("MAGPIE_DISPLAY_TOKEN"),
	}
	err := runCLI(ctx, os.Args[1:], version, env, os.Stdout, os.Stderr)
	if err != nil &&
		!errors.Is(err, context.Canceled) &&
		!errors.Is(err, context.DeadlineExceeded) &&
		!errors.Is(err, flag.ErrHelp) {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
