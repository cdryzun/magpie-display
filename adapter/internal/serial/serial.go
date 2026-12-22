package serial

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

// ConfigureArgs returns the portable stty arguments for 115200 8N1 raw mode without
// HUPCL on the specified GOOS (darwin or linux).
func ConfigureArgs(goos, path string) ([]string, error) {
	var flag string
	switch goos {
	case "darwin":
		flag = "-f"
	case "linux":
		flag = "-F"
	default:
		return nil, errors.New("serial mode supports Darwin and Linux only")
	}
	return []string{
		flag, path,
		"raw", "115200", "cs8", "-parenb", "-cstopb",
		"-echo", "clocal", "-hupcl", "-ixon", "-ixoff",
	}, nil
}

// ValidatePort verifies that path is a direct, syntactically safe /dev USB/UART
// character device path.
func ValidatePort(path string) error {
	if filepath.Dir(path) != "/dev" || filepath.Clean(path) != path {
		return errors.New("serial port must be a direct /dev device path")
	}
	base := filepath.Base(path)
	for _, r := range base {
		valid := (r >= 'a' && r <= 'z') || (r >= 'A' && r <= 'Z') || (r >= '0' && r <= '9') || strings.ContainsRune("._-", r)
		if !valid {
			return errors.New("serial port contains invalid characters")
		}
	}
	hasAllowedPrefix := strings.HasPrefix(base, "cu.") ||
		strings.HasPrefix(base, "tty.") ||
		strings.HasPrefix(base, "ttyUSB") ||
		strings.HasPrefix(base, "ttyACM") ||
		strings.HasPrefix(base, "ttyS")
	if !hasAllowedPrefix {
		return errors.New("serial port must name a USB/UART device")
	}

	info, err := os.Stat(path)
	if err != nil {
		return fmt.Errorf("stat serial port: %w", err)
	}
	if info.Mode()&os.ModeCharDevice == 0 {
		return errors.New("serial port is not a character device")
	}
	return nil
}
