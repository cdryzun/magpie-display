package serial

import (
	"context"
	"strings"
	"testing"
)

func TestConfigureArgsAndValidatePort(t *testing.T) {
	t.Parallel()

	for _, goos := range []string{"darwin", "linux"} {
		args, err := ConfigureArgs(goos, "/dev/cu.fixture")
		if err != nil {
			t.Fatalf("ConfigureArgs(%q) error = %v", goos, err)
		}
		if goos == "darwin" && args[0] != "-f" {
			t.Fatalf("darwin flag = %q, want -f", args[0])
		}
		if goos == "linux" && args[0] != "-F" {
			t.Fatalf("linux flag = %q, want -F", args[0])
		}
		joined := strings.Join(args, " ")
		if !strings.Contains(joined, "115200 cs8 -parenb -cstopb -echo clocal -hupcl") {
			t.Fatalf("unexpected stty args: %s", joined)
		}
	}

	if _, err := ConfigureArgs("windows", "COM3"); err == nil {
		t.Error("accepted unsupported OS")
	}

	badPaths := []string{
		"/tmp/device",
		"/dev/../dev/ttyUSB0",
		"/dev/ttyUSB0;whoami",
		"/dev/null",
		"/dev/ttyUSB999999999",
	}
	for _, path := range badPaths {
		if err := ValidatePort(path); err == nil {
			t.Errorf("ValidatePort(%q) succeeded, want error", path)
		}
	}

	if _, err := Open(context.Background(), "/invalid"); err == nil {
		t.Error("Open(/invalid) succeeded, want error")
	}
}
