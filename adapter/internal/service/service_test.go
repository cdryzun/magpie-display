package service

import (
	"bytes"
	"context"
	"encoding/hex"
	"encoding/xml"
	"errors"
	"flag"
	"fmt"
	"io"
	"net/http/httptest"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"

	"github.com/cdryzun/magpie-display/adapter/internal/protocol"
	"github.com/cdryzun/magpie-display/adapter/internal/server"
)

type recordedCmd struct {
	name string
	args []string
}

func testEnv(t *testing.T, goos string, uid int, runner CommandRunner) (Environment, string) {
	t.Helper()
	root := t.TempDir()
	home := filepath.Join(root, "home")
	if err := os.MkdirAll(home, 0o755); err != nil {
		t.Fatal(err)
	}
	return Environment{
		GOOS:           goos,
		UID:            uid,
		HomeDir:        home,
		ExecutablePath: "/usr/local/bin/magpie-adapter",
		Version:        "v1.2.3",
		RootPrefix:     root,
		RunCommand:     runner,
	}, root
}

func TestResolveManager(t *testing.T) {
	t.Parallel()

	t.Run("detects openwrt via openwrt_release", func(t *testing.T) {
		t.Parallel()
		env, root := testEnv(t, "linux", 0, nil)
		if err := os.MkdirAll(filepath.Join(root, "etc"), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(filepath.Join(root, "etc", "openwrt_release"), []byte("DISTRIB_ID='OpenWrt'\n"), 0o644); err != nil {
			t.Fatal(err)
		}
		mgr, err := env.ResolveManager("auto")
		if err != nil || mgr != ManagerOpenWrt {
			t.Fatalf("ResolveManager(auto) = (%q, %v), want openwrt", mgr, err)
		}
	})

	t.Run("detects openwrt via procd", func(t *testing.T) {
		t.Parallel()
		env, root := testEnv(t, "linux", 0, nil)
		if err := os.MkdirAll(filepath.Join(root, "sbin"), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(filepath.Join(root, "sbin", "procd"), []byte{}, 0o755); err != nil {
			t.Fatal(err)
		}
		mgr, err := env.ResolveManager("auto")
		if err != nil || mgr != ManagerOpenWrt {
			t.Fatalf("ResolveManager(auto) = (%q, %v), want openwrt", mgr, err)
		}
	})

	t.Run("detects systemd on linux and launchd on darwin", func(t *testing.T) {
		t.Parallel()
		linuxEnv, _ := testEnv(t, "linux", 1000, nil)
		if mgr, err := linuxEnv.ResolveManager("auto"); err != nil || mgr != ManagerSystemd {
			t.Fatalf("linux auto = (%q, %v), want systemd", mgr, err)
		}
		darwinEnv, _ := testEnv(t, "darwin", 501, nil)
		if mgr, err := darwinEnv.ResolveManager("auto"); err != nil || mgr != ManagerLaunchd {
			t.Fatalf("darwin auto = (%q, %v), want launchd", mgr, err)
		}
	})

	t.Run("explicit and invalid managers", func(t *testing.T) {
		t.Parallel()
		winEnv, _ := testEnv(t, "windows", -1, nil)
		if _, err := winEnv.ResolveManager("auto"); err == nil {
			t.Error("expected error for unsupported OS auto-detection")
		}
		for _, explicit := range []Manager{ManagerSystemd, ManagerOpenWrt, ManagerLaunchd} {
			if mgr, err := winEnv.ResolveManager(string(explicit)); err != nil || mgr != explicit {
				t.Errorf("explicit %q = (%q, %v)", explicit, mgr, err)
			}
		}
		if _, err := winEnv.ResolveManager("sysvinit"); err == nil {
			t.Error("accepted invalid manager")
		}
	})
}

func TestUnitRendering(t *testing.T) {
	t.Parallel()

	spec := RenderSpec{
		BinaryPath:        "/usr/local/bin/magpie-adapter",
		URL:               "http://192.0.2.10:3425",
		Listen:            ":3470",
		Interval:          "3s",
		APIKeyFile:        "/etc/magpie/api-key",
		DisplayTokenFile:  "/etc/magpie/display-token",
		AllowInsecureHTTP: true,
		IsRoot:            true,
		LogPath:           "/var/log/magpie-adapter.log",
	}

	t.Run("systemd root and user", func(t *testing.T) {
		t.Parallel()
		rootUnit := RenderSystemdUnit(spec)
		for _, want := range []string{
			"ExecStart=/usr/local/bin/magpie-adapter --url http://192.0.2.10:3425 --listen :3470 --interval 3s --api-key-file /etc/magpie/api-key --display-token-file /etc/magpie/display-token --allow-insecure-http",
			"ProtectSystem=strict",
			"NoNewPrivileges=true",
			"WantedBy=multi-user.target",
		} {
			if !strings.Contains(rootUnit, want) {
				t.Errorf("root systemd unit missing %q:\n%s", want, rootUnit)
			}
		}

		userSpec := spec
		userSpec.IsRoot = false
		userSpec.AllowInsecureHTTP = false
		userUnit := RenderSystemdUnit(userSpec)
		if strings.Contains(userUnit, "ProtectSystem=strict") || !strings.Contains(userUnit, "WantedBy=default.target") {
			t.Errorf("unexpected user systemd unit:\n%s", userUnit)
		}
	})

	t.Run("openwrt procd", func(t *testing.T) {
		t.Parallel()
		script := RenderOpenWrtInit(spec)
		for _, want := range []string{
			"#!/bin/sh /etc/rc.common",
			"USE_PROCD=1",
			"procd_open_instance",
			"procd_set_param command '/usr/local/bin/magpie-adapter' '--url' 'http://192.0.2.10:3425'",
			"'--allow-insecure-http'",
			"procd_close_instance",
		} {
			if !strings.Contains(script, want) {
				t.Errorf("openwrt script missing %q:\n%s", want, script)
			}
		}
	})

	t.Run("launchd plist valid XML", func(t *testing.T) {
		t.Parallel()
		xmlSpec := spec
		xmlSpec.APIKeyFile = "/etc/magpie/key&<1>"
		plist := RenderLaunchdPlist(xmlSpec)
		if !strings.Contains(plist, launchdLabel) || !strings.Contains(plist, "&amp;&lt;1&gt;") {
			t.Fatalf("plist missing label or escaped XML:\n%s", plist)
		}
		dec := xml.NewDecoder(strings.NewReader(plist))
		for {
			_, err := dec.Token()
			if errors.Is(err, io.EOF) {
				break
			}
			if err != nil {
				t.Fatalf("invalid launchd XML plist: %v\n%s", err, plist)
			}
		}
	})
}

func TestInstallDryRunAndTokenGeneration(t *testing.T) {
	t.Parallel()

	t.Run("dry-run writes nothing and executes nothing", func(t *testing.T) {
		t.Parallel()
		var cmds []recordedCmd
		env, _ := testEnv(t, "linux", 1000, func(_ context.Context, name string, args ...string) ([]byte, error) {
			cmds = append(cmds, recordedCmd{name: name, args: args})
			return nil, nil
		})
		var stdout, stderr bytes.Buffer
		err := RunWithEnv(context.Background(), []string{"install", "--dry-run"}, env, &stdout, &stderr)
		if err != nil {
			t.Fatalf("install --dry-run error = %v", err)
		}
		if len(cmds) != 0 {
			t.Fatalf("dry-run executed commands: %+v", cmds)
		}
		if !strings.Contains(stdout.String(), "dry-run: manager=systemd") || !strings.Contains(stdout.String(), "[Service]") {
			t.Fatalf("unexpected dry-run output:\n%s", stdout.String())
		}
		if env.pathExists(env.defaultDisplayTokenFile()) {
			t.Fatal("dry-run created display token file")
		}
	})

	t.Run("install without api-key generates 0600 token and exits 0 with instructions", func(t *testing.T) {
		t.Parallel()
		var cmds []recordedCmd
		env, _ := testEnv(t, "linux", 0, func(_ context.Context, name string, args ...string) ([]byte, error) {
			cmds = append(cmds, recordedCmd{name: name, args: args})
			return nil, nil
		})
		var stdout, stderr bytes.Buffer
		err := RunWithEnv(context.Background(), []string{"install", "--manager", "systemd"}, env, &stdout, &stderr)
		if err != nil {
			t.Fatalf("install error = %v", err)
		}

		// Verify generated display token is 32 random bytes (64 hex chars) with mode 0600 and never printed.
		tokenPath := env.defaultDisplayTokenFile()
		info, err := os.Stat(tokenPath)
		if err != nil {
			t.Fatalf("display token not created: %v", err)
		}
		if runtime.GOOS != "windows" && info.Mode().Perm() != 0o600 {
			t.Fatalf("display token mode = %#o, want 0600", info.Mode().Perm())
		}
		rawToken, err := os.ReadFile(tokenPath)
		if err != nil {
			t.Fatal(err)
		}
		trimmed := strings.TrimSpace(string(rawToken))
		decoded, err := hex.DecodeString(trimmed)
		if err != nil || len(decoded) != 32 {
			t.Fatalf("display token not 32 random hex bytes: len=%d err=%v", len(decoded), err)
		}
		if strings.Contains(stdout.String(), trimmed) {
			t.Fatal("install output leaked raw display token")
		}
		if !strings.Contains(stdout.String(), "magpie-adapter server restart") {
			t.Fatalf("expected restart instructions in output:\n%s", stdout.String())
		}

		// Unit enabled but NOT restarted since api-key is missing.
		for _, c := range cmds {
			for _, a := range c.args {
				if a == "restart" {
					t.Fatalf("unexpected restart when api-key missing: %+v", cmds)
				}
			}
		}

		// Second install must preserve existing display token untouched.
		if err := RunWithEnv(context.Background(), []string{"install", "--manager", "systemd"}, env, &stdout, &stderr); err != nil {
			t.Fatalf("second install error = %v", err)
		}
		afterToken, err := os.ReadFile(tokenPath)
		if err != nil || string(afterToken) != string(rawToken) {
			t.Fatal("existing display token was overwritten")
		}
	})

	t.Run("install with valid 0600 api-key starts service immediately", func(t *testing.T) {
		t.Parallel()
		var cmds []recordedCmd
		env, _ := testEnv(t, "linux", 0, func(_ context.Context, name string, args ...string) ([]byte, error) {
			cmds = append(cmds, recordedCmd{name: name, args: args})
			return nil, nil
		})
		keyPath := env.defaultAPIKeyFile()
		if err := writeFileAtomic(keyPath, []byte("secret-api-key\n"), 0o700, 0o600); err != nil {
			t.Fatal(err)
		}

		var stdout, stderr bytes.Buffer
		err := RunWithEnv(context.Background(), []string{"install", "--manager", "openwrt"}, env, &stdout, &stderr)
		if err != nil {
			t.Fatalf("openwrt install error = %v", err)
		}
		unitFile, _, _ := env.unitPath(ManagerOpenWrt)
		info, err := os.Stat(unitFile)
		if err != nil {
			t.Fatalf("openwrt init missing: %v", err)
		}
		if runtime.GOOS != "windows" && info.Mode().Perm() != 0o755 {
			t.Fatalf("openwrt init mode = %#o, want 0755", info.Mode().Perm())
		}
		if len(cmds) != 2 || cmds[0].args[0] != "enable" || cmds[1].args[0] != "restart" {
			t.Fatalf("unexpected openwrt commands: %+v", cmds)
		}
		if !strings.Contains(stdout.String(), "service started (openwrt)") {
			t.Fatalf("output = %s", stdout.String())
		}
	})

	t.Run("install with bad-permission api-key warns and does not start", func(t *testing.T) {
		t.Parallel()
		if runtime.GOOS == "windows" {
			t.Skip("POSIX permission bits not enforced on Windows")
		}
		var cmds []recordedCmd
		env, _ := testEnv(t, "darwin", 501, func(_ context.Context, name string, args ...string) ([]byte, error) {
			cmds = append(cmds, recordedCmd{name: name, args: args})
			return nil, nil
		})
		keyPath := env.defaultAPIKeyFile()
		if err := writeFileAtomic(keyPath, []byte("secret-api-key\n"), 0o700, 0o644); err != nil {
			t.Fatal(err)
		}
		var stdout, stderr bytes.Buffer
		err := RunWithEnv(context.Background(), []string{"install", "--manager", "launchd"}, env, &stdout, &stderr)
		if err != nil {
			t.Fatalf("launchd install error = %v", err)
		}
		if len(cmds) != 0 {
			t.Fatalf("launchd started service with unsafe api-key: %+v", cmds)
		}
		if !strings.Contains(stdout.String(), "chmod 600") {
			t.Fatalf("expected chmod 600 warning:\n%s", stdout.String())
		}
	})
}

func TestStatusProbeAgainstSnapshotServer(t *testing.T) {
	t.Parallel()

	const bearer = "probe-secret-token-never-print"
	snapSrv := server.New(bearer)
	ts := httptest.NewServer(snapSrv)
	t.Cleanup(ts.Close)

	listenAddr := strings.TrimPrefix(ts.URL, "http://")

	env, _ := testEnv(t, "linux", 1000, func(_ context.Context, name string, args ...string) ([]byte, error) {
		return []byte("active\n"), nil
	})
	env.HTTPClient = ts.Client()

	unitFile, mode, _ := env.unitPath(ManagerSystemd)
	if err := writeFileAtomic(unitFile, []byte("[Unit]\n"), 0o755, mode); err != nil {
		t.Fatal(err)
	}
	if err := writeFileAtomic(env.defaultDisplayTokenFile(), []byte(bearer+"\n"), 0o700, 0o600); err != nil {
		t.Fatal(err)
	}

	// 1. Before first publish -> warming (HTTP 503), api-key missing.
	var out bytes.Buffer
	if err := RunWithEnv(context.Background(), []string{"status", "--listen", listenAddr}, env, &out, io.Discard); err != nil {
		t.Fatalf("status warming error = %v", err)
	}
	text := out.String()
	for _, want := range []string{
		"binary: /usr/local/bin/magpie-adapter (v1.2.3)",
		"manager: systemd",
		"(active)",
		"api-key-file: " + env.defaultAPIKeyFile() + " (missing)",
		"display-token-file: " + env.defaultDisplayTokenFile() + " (present (0600))",
		"snapshot: warming (HTTP 503)",
	} {
		if !strings.Contains(text, want) {
			t.Errorf("warming status missing %q:\n%s", want, text)
		}
	}
	if strings.Contains(text, bearer) {
		t.Fatal("status output leaked display token")
	}

	// 2. After publish -> live (seq=1 calls=42 age=... ok=true).
	snapSrv.Publish(protocol.Frame{Version: protocol.VersionV1, OK: true, Calls: 42}, time.Now().Add(-4*time.Second))
	out.Reset()
	if err := RunWithEnv(context.Background(), []string{"status", "--listen", listenAddr}, env, &out, io.Discard); err != nil {
		t.Fatalf("status live error = %v", err)
	}
	text = out.String()
	if !strings.Contains(text, "snapshot: live (seq=1 calls=42 age=") || !strings.Contains(text, "ok=true)") {
		t.Fatalf("expected live snapshot reading:\n%s", text)
	}
	if strings.Contains(text, bearer) {
		t.Fatal("live status leaked display token")
	}

	// 3. Wrong token -> unauthorized (HTTP 401).
	if err := writeFileAtomic(env.defaultDisplayTokenFile(), []byte("wrong-token\n"), 0o700, 0o600); err != nil {
		t.Fatal(err)
	}
	out.Reset()
	if err := RunWithEnv(context.Background(), []string{"status", "--listen", listenAddr}, env, &out, io.Discard); err != nil {
		t.Fatalf("status unauthorized error = %v", err)
	}
	if !strings.Contains(out.String(), "snapshot: unauthorized (HTTP 401)") {
		t.Fatalf("expected HTTP 401:\n%s", out.String())
	}

	// 4. Closed server -> unreachable.
	ts.Close()
	out.Reset()
	if err := RunWithEnv(context.Background(), []string{"status", "--listen", listenAddr}, env, &out, io.Discard); err != nil {
		t.Fatalf("status unreachable error = %v", err)
	}
	if !strings.Contains(out.String(), "snapshot: unreachable") {
		t.Fatalf("expected unreachable:\n%s", out.String())
	}
}

func TestRestartAndUninstallPreserveSecrets(t *testing.T) {
	t.Parallel()

	var cmds []recordedCmd
	env, _ := testEnv(t, "darwin", 501, func(_ context.Context, name string, args ...string) ([]byte, error) {
		cmds = append(cmds, recordedCmd{name: name, args: args})
		if len(args) > 0 && args[0] == "print" {
			return []byte("state = running\n"), nil
		}
		return nil, nil
	})

	// Restart before install fails cleanly.
	if err := RunWithEnv(context.Background(), []string{"restart"}, env, io.Discard, io.Discard); err == nil {
		t.Fatal("restart succeeded when service not installed")
	}

	// Install with valid key.
	keyPath := env.defaultAPIKeyFile()
	tokenPath := env.defaultDisplayTokenFile()
	if err := writeFileAtomic(keyPath, []byte("my-key\n"), 0o700, 0o600); err != nil {
		t.Fatal(err)
	}
	if err := RunWithEnv(context.Background(), []string{"install"}, env, io.Discard, io.Discard); err != nil {
		t.Fatalf("launchd install error = %v", err)
	}

	// Dry-run restart and uninstall do not execute commands.
	cmds = nil
	if err := RunWithEnv(context.Background(), []string{"restart", "--dry-run"}, env, io.Discard, io.Discard); err != nil {
		t.Fatal(err)
	}
	if err := RunWithEnv(context.Background(), []string{"uninstall", "--dry-run"}, env, io.Discard, io.Discard); err != nil {
		t.Fatal(err)
	}
	if len(cmds) != 0 {
		t.Fatalf("dry-run executed commands: %+v", cmds)
	}

	// Real restart executes print -> bootout -> bootstrap -> kickstart.
	if err := RunWithEnv(context.Background(), []string{"restart"}, env, io.Discard, io.Discard); err != nil {
		t.Fatalf("launchd restart error = %v", err)
	}
	if len(cmds) < 3 {
		t.Fatalf("expected launchctl restart sequence, got %+v", cmds)
	}

	// Real uninstall removes plist but preserves both secret files.
	unitFile, _, _ := env.unitPath(ManagerLaunchd)
	var out bytes.Buffer
	if err := RunWithEnv(context.Background(), []string{"uninstall"}, env, &out, io.Discard); err != nil {
		t.Fatalf("launchd uninstall error = %v", err)
	}
	if env.pathExists(unitFile) {
		t.Fatal("uninstall did not remove plist")
	}
	if !env.pathExists(keyPath) || !env.pathExists(tokenPath) {
		t.Fatal("uninstall deleted secret files")
	}
}

func TestServerSubcommandValidation(t *testing.T) {
	t.Parallel()

	env, _ := testEnv(t, "linux", 1000, nil)
	if err := RunWithEnv(context.Background(), nil, env, io.Discard, io.Discard); err == nil {
		t.Error("accepted missing subcommand")
	}
	if err := RunWithEnv(context.Background(), []string{"--help"}, env, io.Discard, io.Discard); !errors.Is(err, flag.ErrHelp) {
		t.Errorf("--help err = %v, want flag.ErrHelp", err)
	}
	if err := RunWithEnv(context.Background(), []string{"bogus"}, env, io.Discard, io.Discard); err == nil {
		t.Error("accepted bogus subcommand")
	}

	badInstall := [][]string{
		{"install", "--interval=100ms"},
		{"install", "--listen=not-a-hostport"},
		{"install", "--url=http://example.com"},
		{"install", "--manager=invalid"},
		{"install", "extra-arg"},
	}
	for _, args := range badInstall {
		if err := RunWithEnv(context.Background(), args, env, io.Discard, io.Discard); err == nil {
			t.Errorf("RunWithEnv(%v) succeeded, want error", args)
		}
	}

	// Verify openwrt & systemd uninstall paths execute cleanly too.
	for _, mgr := range []Manager{ManagerSystemd, ManagerOpenWrt} {
		var seen []string
		e, _ := testEnv(t, "linux", 0, func(_ context.Context, name string, args ...string) ([]byte, error) {
			seen = append(seen, fmt.Sprintf("%s %s", name, strings.Join(args, " ")))
			return nil, nil
		})
		unit, mode, _ := e.unitPath(mgr)
		if err := writeFileAtomic(unit, []byte("test"), 0o755, mode); err != nil {
			t.Fatal(err)
		}
		if err := RunWithEnv(context.Background(), []string{"uninstall", "--manager", string(mgr)}, e, io.Discard, io.Discard); err != nil {
			t.Fatalf("uninstall %s error = %v", mgr, err)
		}
		if e.pathExists(unit) || len(seen) == 0 {
			t.Fatalf("uninstall %s failed: exists=%t cmds=%v", mgr, e.pathExists(unit), seen)
		}
	}
}
