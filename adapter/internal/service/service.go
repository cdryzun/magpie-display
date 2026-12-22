package service

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"time"

	"github.com/cdryzun/magpie-display/adapter/internal/config"
	"github.com/cdryzun/magpie-display/adapter/internal/protocol"
	"github.com/cdryzun/magpie-display/adapter/internal/upstream"
)

const (
	// DefaultListen is the default LAN snapshot server listen address for installed services.
	DefaultListen = ":3470"

	// DefaultServiceInterval is the default polling interval for installed services.
	DefaultServiceInterval = 3 * time.Second

	displayTokenRandomBytes = 32
	probeTimeout            = 2 * time.Second
)

// Manager identifies the host service supervisor.
type Manager string

const (
	ManagerAuto    Manager = "auto"
	ManagerSystemd Manager = "systemd"
	ManagerOpenWrt Manager = "openwrt"
	ManagerLaunchd Manager = "launchd"
)

// CommandRunner executes an external service management command and returns combined output.
type CommandRunner func(ctx context.Context, name string, args ...string) ([]byte, error)

// Environment injects host OS details for deterministic testing.
type Environment struct {
	GOOS           string
	UID            int
	HomeDir        string
	ExecutablePath string
	Version        string
	RootPrefix     string // optional test root prefix for system paths like /etc/systemd/system
	HTTPClient     *http.Client
	Stat           func(string) (os.FileInfo, error)
	RunCommand     CommandRunner
}

// DefaultEnvironment returns the live host Environment.
func DefaultEnvironment(version string) Environment {
	exe, err := os.Executable()
	if err != nil {
		exe = "magpie-adapter"
	} else if resolved, rerr := filepath.EvalSymlinks(exe); rerr == nil {
		exe = resolved
	}
	home, _ := os.UserHomeDir()
	return Environment{
		GOOS:           runtime.GOOS,
		UID:            os.Geteuid(),
		HomeDir:        home,
		ExecutablePath: exe,
		Version:        version,
		HTTPClient:     &http.Client{Timeout: probeTimeout},
		Stat:           os.Stat,
		RunCommand:     defaultRunCommand,
	}
}

func defaultRunCommand(ctx context.Context, name string, args ...string) ([]byte, error) {
	return exec.CommandContext(ctx, name, args...).CombinedOutput()
}

func (e Environment) withDefaults() Environment {
	if e.GOOS == "" {
		e.GOOS = runtime.GOOS
	}
	if e.Stat == nil {
		e.Stat = os.Stat
	}
	if e.RunCommand == nil {
		e.RunCommand = defaultRunCommand
	}
	if e.HTTPClient == nil {
		e.HTTPClient = &http.Client{Timeout: probeTimeout}
	}
	if e.ExecutablePath == "" {
		e.ExecutablePath = "magpie-adapter"
	}
	if e.Version == "" {
		e.Version = "dev"
	}
	return e
}

func (e Environment) isRoot() bool {
	return e.GOOS != "windows" && e.UID == 0
}

func (e Environment) sysPath(abs string) string {
	if e.RootPrefix == "" {
		return abs
	}
	return filepath.Join(e.RootPrefix, strings.TrimPrefix(abs, "/"))
}

func (e Environment) defaultSecretDir() string {
	if e.isRoot() {
		return e.sysPath("/etc/magpie")
	}
	if e.HomeDir != "" {
		return filepath.Join(e.HomeDir, ".config", "magpie-display")
	}
	return e.sysPath("/etc/magpie")
}

func (e Environment) defaultAPIKeyFile() string {
	return filepath.Join(e.defaultSecretDir(), "api-key")
}

func (e Environment) defaultDisplayTokenFile() string {
	return filepath.Join(e.defaultSecretDir(), "display-token")
}

func (e Environment) unitPath(mgr Manager) (string, os.FileMode, error) {
	switch mgr {
	case ManagerSystemd:
		if e.isRoot() {
			return e.sysPath(filepath.Join("/etc/systemd/system", systemdServiceName)), 0o644, nil
		}
		if e.HomeDir == "" {
			return "", 0, errors.New("cannot determine home directory for user systemd unit")
		}
		return filepath.Join(e.HomeDir, ".config", "systemd", "user", systemdServiceName), 0o644, nil
	case ManagerOpenWrt:
		return e.sysPath(filepath.Join("/etc/init.d", openwrtServiceName)), 0o755, nil
	case ManagerLaunchd:
		if e.isRoot() {
			return e.sysPath(filepath.Join("/Library/LaunchDaemons", launchdLabel+".plist")), 0o644, nil
		}
		if e.HomeDir == "" {
			return "", 0, errors.New("cannot determine home directory for launchd agent")
		}
		return filepath.Join(e.HomeDir, "Library", "LaunchAgents", launchdLabel+".plist"), 0o644, nil
	default:
		return "", 0, fmt.Errorf("unsupported service manager %q", mgr)
	}
}

func (e Environment) launchdDomain() string {
	if e.isRoot() {
		return "system"
	}
	return fmt.Sprintf("gui/%d", e.UID)
}

func (e Environment) launchdLogPath() string {
	if e.isRoot() {
		return e.sysPath("/var/log/magpie-adapter.log")
	}
	if e.HomeDir == "" {
		return ""
	}
	return filepath.Join(e.HomeDir, "Library", "Logs", "magpie-adapter.log")
}

func (e Environment) pathExists(path string) bool {
	stat := e.Stat
	if stat == nil {
		stat = os.Stat
	}
	_, err := stat(path)
	return err == nil
}

// ResolveManager parses managerFlag (auto|systemd|openwrt|launchd) and auto-detects when set to auto.
func (e Environment) ResolveManager(managerFlag string) (Manager, error) {
	e = e.withDefaults()
	switch Manager(strings.ToLower(strings.TrimSpace(managerFlag))) {
	case "", ManagerAuto:
		if e.pathExists(e.sysPath("/etc/openwrt_release")) || e.pathExists(e.sysPath("/sbin/procd")) {
			return ManagerOpenWrt, nil
		}
		switch e.GOOS {
		case "darwin":
			return ManagerLaunchd, nil
		case "linux":
			return ManagerSystemd, nil
		default:
			return "", fmt.Errorf("unsupported service manager on %s (supported: systemd, openwrt, launchd)", e.GOOS)
		}
	case ManagerSystemd:
		return ManagerSystemd, nil
	case ManagerOpenWrt:
		return ManagerOpenWrt, nil
	case ManagerLaunchd:
		return ManagerLaunchd, nil
	default:
		return "", fmt.Errorf("invalid --manager %q (must be auto, systemd, openwrt, or launchd)", managerFlag)
	}
}

// Run dispatches `magpie-adapter server <install|status|restart|uninstall>`.
func Run(ctx context.Context, args []string, version string, stdout, stderr io.Writer) error {
	return RunWithEnv(ctx, args, DefaultEnvironment(version), stdout, stderr)
}

// RunWithEnv dispatches `server` subcommands against an explicit Environment.
func RunWithEnv(ctx context.Context, args []string, env Environment, stdout, stderr io.Writer) error {
	env = env.withDefaults()
	if len(args) == 0 || args[0] == "-h" || args[0] == "--help" || args[0] == "help" {
		printServerUsage(stderr)
		if len(args) == 0 {
			return errors.New("missing server subcommand (expected install, status, restart, or uninstall)")
		}
		return flag.ErrHelp
	}

	sub := args[0]
	rest := args[1:]
	switch sub {
	case "install":
		return runInstall(ctx, rest, env, stdout, stderr)
	case "status":
		return runStatus(ctx, rest, env, stdout, stderr)
	case "restart":
		return runRestart(ctx, rest, env, stdout, stderr)
	case "uninstall":
		return runUninstall(ctx, rest, env, stdout, stderr)
	default:
		printServerUsage(stderr)
		return fmt.Errorf("unknown server subcommand %q (expected install, status, restart, or uninstall)", sub)
	}
}

func printServerUsage(w io.Writer) {
	fmt.Fprintln(w, "Usage: magpie-adapter server <install|status|restart|uninstall> [flags]")
}

type secretStatus string

const (
	secretPresent        secretStatus = "present (0600)"
	secretMissing        secretStatus = "missing"
	secretBadPermissions secretStatus = "bad-permissions"
)

func inspectSecretFile(path string, goos string) secretStatus {
	info, err := os.Stat(path)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return secretMissing
		}
		return secretBadPermissions
	}
	if !info.Mode().IsRegular() {
		return secretBadPermissions
	}
	if goos != "windows" && info.Mode().Perm()&0o077 != 0 {
		return secretBadPermissions
	}
	return secretPresent
}

func ensureDisplayToken(path string) (created bool, err error) {
	_, statErr := os.Stat(path)
	if statErr == nil {
		return false, nil
	}
	if !errors.Is(statErr, os.ErrNotExist) {
		return false, fmt.Errorf("stat display token file: %w", statErr)
	}

	raw := make([]byte, displayTokenRandomBytes)
	if _, err := rand.Read(raw); err != nil {
		return false, fmt.Errorf("generate display token: %w", err)
	}
	token := hex.EncodeToString(raw) + "\n"
	if err := writeFileAtomic(path, []byte(token), 0o700, 0o600); err != nil {
		return false, fmt.Errorf("write display token: %w", err)
	}
	return true, nil
}

func writeFileAtomic(path string, data []byte, dirMode, fileMode os.FileMode) error {
	dir := filepath.Dir(path)
	if err := os.MkdirAll(dir, dirMode); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(dir, ".magpie-adapter-*")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	cleanup := true
	defer func() {
		if cleanup {
			_ = os.Remove(tmpName)
		}
	}()

	if err := tmp.Chmod(fileMode); err != nil {
		_ = tmp.Close()
		return err
	}
	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	if err := os.Rename(tmpName, path); err != nil {
		return err
	}
	cleanup = false
	return nil
}

func validateSafePath(path, flagName string) error {
	if strings.TrimSpace(path) == "" || strings.ContainsAny(path, "\r\n\x00") {
		return fmt.Errorf("%s must be a valid non-empty file path", flagName)
	}
	return nil
}

func runInstall(ctx context.Context, args []string, env Environment, stdout, stderr io.Writer) error {
	fs := flag.NewFlagSet("magpie-adapter server install", flag.ContinueOnError)
	fs.SetOutput(stderr)

	var (
		rawURL            string
		listen            string
		interval          time.Duration
		apiKeyFile        string
		displayTokenFile  string
		allowInsecureHTTP bool
		managerFlag       string
		dryRun            bool
	)

	fs.StringVar(&rawURL, "url", config.DefaultURL, "Magpie API origin (HTTPS, or loopback HTTP)")
	fs.StringVar(&listen, "listen", DefaultListen, "LAN snapshot HTTP listen address, e.g. :3470")
	fs.DurationVar(&interval, "interval", DefaultServiceInterval, "acquisition interval, from 1s to 24h")
	fs.StringVar(&apiKeyFile, "api-key-file", env.defaultAPIKeyFile(), "mode-600 file containing the Magpie API key")
	fs.StringVar(&displayTokenFile, "display-token-file", env.defaultDisplayTokenFile(), "mode-600 file containing the LAN display Bearer token")
	fs.BoolVar(&allowInsecureHTTP, "allow-insecure-http", false, "allow plain HTTP for non-loopback LAN Magpie origins")
	fs.StringVar(&managerFlag, "manager", string(ManagerAuto), "service manager: auto, systemd, openwrt, or launchd")
	fs.BoolVar(&dryRun, "dry-run", false, "print rendered service definition and actions without modifying the host")

	if err := fs.Parse(args); err != nil {
		return err
	}
	if fs.NArg() != 0 {
		return errors.New("unexpected positional arguments")
	}
	if interval < config.MinInterval || interval > config.MaxInterval {
		return errors.New("interval must be between 1s and 24h")
	}
	if _, _, err := net.SplitHostPort(listen); err != nil {
		return fmt.Errorf("invalid --listen address %q: %w", listen, err)
	}
	if _, err := upstream.NewClient(rawURL, "validation-placeholder", upstream.WithAllowInsecureHTTP(allowInsecureHTTP)); err != nil {
		return err
	}
	if err := validateSafePath(apiKeyFile, "--api-key-file"); err != nil {
		return err
	}
	if err := validateSafePath(displayTokenFile, "--display-token-file"); err != nil {
		return err
	}

	mgr, err := env.ResolveManager(managerFlag)
	if err != nil {
		return err
	}
	unitFile, unitMode, err := env.unitPath(mgr)
	if err != nil {
		return err
	}

	spec := RenderSpec{
		BinaryPath:        env.ExecutablePath,
		URL:               rawURL,
		Listen:            listen,
		Interval:          interval.String(),
		APIKeyFile:        apiKeyFile,
		DisplayTokenFile:  displayTokenFile,
		AllowInsecureHTTP: allowInsecureHTTP,
		IsRoot:            env.isRoot(),
		LogPath:           env.launchdLogPath(),
	}

	var rendered string
	switch mgr {
	case ManagerSystemd:
		rendered = RenderSystemdUnit(spec)
	case ManagerOpenWrt:
		rendered = RenderOpenWrtInit(spec)
	case ManagerLaunchd:
		rendered = RenderLaunchdPlist(spec)
	}

	keyState := inspectSecretFile(apiKeyFile, env.GOOS)
	tokenState := inspectSecretFile(displayTokenFile, env.GOOS)

	if dryRun {
		fmt.Fprintf(stdout, "dry-run: manager=%s unit=%s mode=%#o\n", mgr, unitFile, unitMode)
		if tokenState == secretMissing {
			fmt.Fprintf(stdout, "dry-run: would generate mode-600 display token at %s\n", displayTokenFile)
		} else {
			fmt.Fprintf(stdout, "dry-run: display-token-file %s (%s)\n", displayTokenFile, tokenState)
		}
		fmt.Fprintf(stdout, "dry-run: api-key-file %s (%s)\n", apiKeyFile, keyState)
		fmt.Fprintf(stdout, "--- %s ---\n%s", unitFile, rendered)
		return nil
	}

	createdToken, err := ensureDisplayToken(displayTokenFile)
	if err != nil {
		return err
	}
	if createdToken {
		fmt.Fprintf(stdout, "generated display token (mode 0600): %s\n", displayTokenFile)
	}

	if err := writeFileAtomic(unitFile, []byte(rendered), 0o755, unitMode); err != nil {
		return fmt.Errorf("write service file %s: %w", unitFile, err)
	}
	fmt.Fprintf(stdout, "installed %s service: %s\n", mgr, unitFile)

	// Enable service definition. On launchd, bootstrap starts RunAtLoad agents immediately,
	// so defer bootstrap until the API key exists.
	if err := enableService(ctx, env, mgr, unitFile, keyState == secretPresent); err != nil {
		return err
	}

	if keyState == secretPresent {
		if err := startOrRestartService(ctx, env, mgr, unitFile); err != nil {
			return err
		}
		fmt.Fprintf(stdout, "service started (%s)\n", mgr)
		return nil
	}

	if keyState == secretBadPermissions {
		fmt.Fprintf(stdout, "warning: %s has unsafe permissions; service was not started\n", apiKeyFile)
		fmt.Fprintf(stdout, "fix permissions and start:\n  chmod 600 %s\n  magpie-adapter server restart\n", shQuote(apiKeyFile))
		return nil
	}

	keyDir := filepath.Dir(apiKeyFile)
	fmt.Fprintf(stdout, "api-key-file missing: %s (service installed but not started)\n", apiKeyFile)
	fmt.Fprintf(stdout, "next steps:\n  mkdir -p %s && chmod 700 %s\n  printf '%%s\\n' '<MAGPIE_API_KEY>' > %s && chmod 600 %s\n  magpie-adapter server restart\n",
		shQuote(keyDir), shQuote(keyDir), shQuote(apiKeyFile), shQuote(apiKeyFile))
	return nil
}

func runStatus(ctx context.Context, args []string, env Environment, stdout, stderr io.Writer) error {
	fs := flag.NewFlagSet("magpie-adapter server status", flag.ContinueOnError)
	fs.SetOutput(stderr)

	var (
		listen           string
		apiKeyFile       string
		displayTokenFile string
		managerFlag      string
	)
	fs.StringVar(&listen, "listen", DefaultListen, "LAN snapshot HTTP listen address to probe")
	fs.StringVar(&apiKeyFile, "api-key-file", env.defaultAPIKeyFile(), "mode-600 file containing the Magpie API key")
	fs.StringVar(&displayTokenFile, "display-token-file", env.defaultDisplayTokenFile(), "mode-600 file containing the LAN display Bearer token")
	fs.StringVar(&managerFlag, "manager", string(ManagerAuto), "service manager: auto, systemd, openwrt, or launchd")

	if err := fs.Parse(args); err != nil {
		return err
	}
	if fs.NArg() != 0 {
		return errors.New("unexpected positional arguments")
	}

	mgr, err := env.ResolveManager(managerFlag)
	if err != nil {
		return err
	}
	unitFile, _, err := env.unitPath(mgr)
	if err != nil {
		return err
	}

	serviceState := queryServiceState(ctx, env, mgr, unitFile)
	keyState := inspectSecretFile(apiKeyFile, env.GOOS)
	tokenState := inspectSecretFile(displayTokenFile, env.GOOS)
	probeResult := probeSnapshot(ctx, env.HTTPClient, listen, displayTokenFile, tokenState)

	fmt.Fprintf(stdout, "binary: %s (%s)\n", env.ExecutablePath, env.Version)
	fmt.Fprintf(stdout, "manager: %s\n", mgr)
	fmt.Fprintf(stdout, "unit: %s (%s)\n", unitFile, serviceState)
	fmt.Fprintf(stdout, "api-key-file: %s (%s)\n", apiKeyFile, keyState)
	fmt.Fprintf(stdout, "display-token-file: %s (%s)\n", displayTokenFile, tokenState)
	fmt.Fprintf(stdout, "snapshot: %s\n", probeResult)
	return nil
}

func runRestart(ctx context.Context, args []string, env Environment, stdout, stderr io.Writer) error {
	fs := flag.NewFlagSet("magpie-adapter server restart", flag.ContinueOnError)
	fs.SetOutput(stderr)

	var (
		managerFlag string
		dryRun      bool
	)
	fs.StringVar(&managerFlag, "manager", string(ManagerAuto), "service manager: auto, systemd, openwrt, or launchd")
	fs.BoolVar(&dryRun, "dry-run", false, "print restart actions without executing them")

	if err := fs.Parse(args); err != nil {
		return err
	}
	if fs.NArg() != 0 {
		return errors.New("unexpected positional arguments")
	}

	mgr, err := env.ResolveManager(managerFlag)
	if err != nil {
		return err
	}
	unitFile, _, err := env.unitPath(mgr)
	if err != nil {
		return err
	}

	if dryRun {
		fmt.Fprintf(stdout, "dry-run: would restart %s service (%s)\n", mgr, unitFile)
		return nil
	}
	if !env.pathExists(unitFile) {
		return fmt.Errorf("service is not installed (%s not found); run 'magpie-adapter server install' first", unitFile)
	}
	if err := startOrRestartService(ctx, env, mgr, unitFile); err != nil {
		return err
	}
	fmt.Fprintf(stdout, "restarted %s service\n", mgr)
	return nil
}

func runUninstall(ctx context.Context, args []string, env Environment, stdout, stderr io.Writer) error {
	fs := flag.NewFlagSet("magpie-adapter server uninstall", flag.ContinueOnError)
	fs.SetOutput(stderr)

	var (
		managerFlag string
		dryRun      bool
	)
	fs.StringVar(&managerFlag, "manager", string(ManagerAuto), "service manager: auto, systemd, openwrt, or launchd")
	fs.BoolVar(&dryRun, "dry-run", false, "print uninstall actions without modifying the host")

	if err := fs.Parse(args); err != nil {
		return err
	}
	if fs.NArg() != 0 {
		return errors.New("unexpected positional arguments")
	}

	mgr, err := env.ResolveManager(managerFlag)
	if err != nil {
		return err
	}
	unitFile, _, err := env.unitPath(mgr)
	if err != nil {
		return err
	}

	if dryRun {
		fmt.Fprintf(stdout, "dry-run: would stop, disable, and remove %s (secret files preserved)\n", unitFile)
		return nil
	}

	switch mgr {
	case ManagerSystemd:
		_, _ = runSystemctl(ctx, env, "disable", "--now", systemdServiceName)
	case ManagerOpenWrt:
		if env.pathExists(unitFile) {
			_, _ = env.RunCommand(ctx, unitFile, "stop")
			_, _ = env.RunCommand(ctx, unitFile, "disable")
		}
	case ManagerLaunchd:
		_, _ = env.RunCommand(ctx, "launchctl", "bootout", env.launchdDomain()+"/"+launchdLabel)
	}

	if err := os.Remove(unitFile); err != nil && !errors.Is(err, os.ErrNotExist) {
		return fmt.Errorf("remove service file %s: %w", unitFile, err)
	}
	if mgr == ManagerSystemd {
		_, _ = runSystemctl(ctx, env, "daemon-reload")
	}
	fmt.Fprintf(stdout, "uninstalled %s service (%s removed; secret files preserved)\n", mgr, unitFile)
	return nil
}

func runSystemctl(ctx context.Context, env Environment, args ...string) ([]byte, error) {
	if !env.isRoot() {
		args = append([]string{"--user"}, args...)
	}
	return env.RunCommand(ctx, "systemctl", args...)
}

func enableService(ctx context.Context, env Environment, mgr Manager, unitFile string, readyToStart bool) error {
	switch mgr {
	case ManagerSystemd:
		if out, err := runSystemctl(ctx, env, "daemon-reload"); err != nil {
			return formatCmdError("systemctl daemon-reload", out, err)
		}
		if out, err := runSystemctl(ctx, env, "enable", systemdServiceName); err != nil {
			return formatCmdError("systemctl enable", out, err)
		}
	case ManagerOpenWrt:
		if out, err := env.RunCommand(ctx, unitFile, "enable"); err != nil {
			return formatCmdError(unitFile+" enable", out, err)
		}
	case ManagerLaunchd:
		// launchd loads + runs on bootstrap; wait for startOrRestartService when ready.
		if !readyToStart {
			return nil
		}
	}
	return nil
}

func startOrRestartService(ctx context.Context, env Environment, mgr Manager, unitFile string) error {
	switch mgr {
	case ManagerSystemd:
		if out, err := runSystemctl(ctx, env, "restart", systemdServiceName); err != nil {
			return formatCmdError("systemctl restart", out, err)
		}
	case ManagerOpenWrt:
		if out, err := env.RunCommand(ctx, unitFile, "restart"); err != nil {
			return formatCmdError(unitFile+" restart", out, err)
		}
	case ManagerLaunchd:
		domain := env.launchdDomain()
		target := domain + "/" + launchdLabel
		if _, err := env.RunCommand(ctx, "launchctl", "print", target); err == nil {
			_, _ = env.RunCommand(ctx, "launchctl", "bootout", target)
		}
		if out, err := env.RunCommand(ctx, "launchctl", "bootstrap", domain, unitFile); err != nil {
			return formatCmdError("launchctl bootstrap", out, err)
		}
		if out, err := env.RunCommand(ctx, "launchctl", "kickstart", "-k", target); err != nil {
			return formatCmdError("launchctl kickstart", out, err)
		}
	}
	return nil
}

func queryServiceState(ctx context.Context, env Environment, mgr Manager, unitFile string) string {
	if !env.pathExists(unitFile) {
		return "not-installed"
	}
	switch mgr {
	case ManagerSystemd:
		out, err := runSystemctl(ctx, env, "is-active", systemdServiceName)
		state := strings.TrimSpace(string(out))
		if err == nil && state != "" {
			return state
		}
		if state != "" {
			return state
		}
		return "stopped"
	case ManagerOpenWrt:
		if _, err := env.RunCommand(ctx, unitFile, "running"); err == nil {
			return "running"
		}
		return "stopped"
	case ManagerLaunchd:
		out, err := env.RunCommand(ctx, "launchctl", "print", env.launchdDomain()+"/"+launchdLabel)
		if err != nil {
			return "stopped"
		}
		text := string(out)
		if strings.Contains(text, "state = running") {
			return "running"
		}
		return "loaded"
	default:
		return "unknown"
	}
}

func formatCmdError(op string, out []byte, err error) error {
	msg := strings.TrimSpace(string(out))
	if msg == "" {
		return fmt.Errorf("%s: %w", op, err)
	}
	return fmt.Errorf("%s: %w (%s)", op, err, msg)
}

func probeURLFromListen(listen string) (string, error) {
	_, port, err := net.SplitHostPort(listen)
	if err != nil || port == "" {
		return "", fmt.Errorf("invalid listen address %q", listen)
	}
	if _, err := strconv.Atoi(port); err != nil {
		return "", fmt.Errorf("invalid port %q", port)
	}
	return "http://127.0.0.1:" + port + "/snapshot", nil
}

func probeSnapshot(ctx context.Context, client *http.Client, listen, tokenFile string, tokenState secretStatus) string {
	probeURL, err := probeURLFromListen(listen)
	if err != nil {
		return "invalid-listen"
	}

	var token string
	if tokenState == secretPresent {
		if loaded, err := config.LoadDisplayToken(tokenFile, ""); err == nil {
			token = loaded
		}
	}

	probeCtx, cancel := context.WithTimeout(ctx, probeTimeout)
	defer cancel()

	req, err := http.NewRequestWithContext(probeCtx, http.MethodGet, probeURL, nil)
	if err != nil {
		return "unreachable"
	}
	if token != "" {
		req.Header.Set("Authorization", "Bearer "+token)
	}

	resp, err := client.Do(req)
	if err != nil {
		return "unreachable"
	}
	defer resp.Body.Close()

	switch resp.StatusCode {
	case http.StatusOK:
		body, err := io.ReadAll(io.LimitReader(resp.Body, protocol.MaxFrameBytes+1))
		if err != nil {
			return "unreadable"
		}
		var frame protocol.Frame
		if err := json.Unmarshal(body, &frame); err != nil {
			return "invalid-json"
		}
		return fmt.Sprintf("live (seq=%d calls=%d age=%ds ok=%t)", frame.Seq, frame.Calls, frame.Age, frame.OK)
	case http.StatusServiceUnavailable:
		return "warming (HTTP 503)"
	case http.StatusUnauthorized:
		return "unauthorized (HTTP 401)"
	default:
		return fmt.Sprintf("error (HTTP %d)", resp.StatusCode)
	}
}
