package service

import (
	"bytes"
	"encoding/xml"
	"fmt"
	"strings"
)

const (
	systemdServiceName = "magpie-adapter.service"
	openwrtServiceName = "magpie-adapter"
	launchdLabel       = "com.cdryzun.magpie-adapter"
)

// RenderSpec contains the validated arguments embedded into a rendered service definition.
type RenderSpec struct {
	BinaryPath        string
	URL               string
	Listen            string
	Interval          string
	APIKeyFile        string
	DisplayTokenFile  string
	AllowInsecureHTTP bool
	IsRoot            bool
	LogPath           string
}

// AdapterArgs builds the CLI flag slice passed to magpie-adapter by the service manager.
func (s RenderSpec) AdapterArgs() []string {
	args := []string{
		"--url", s.URL,
		"--listen", s.Listen,
		"--interval", s.Interval,
		"--api-key-file", s.APIKeyFile,
		"--display-token-file", s.DisplayTokenFile,
	}
	if s.AllowInsecureHTTP {
		args = append(args, "--allow-insecure-http")
	}
	return args
}

// RenderSystemdUnit renders a hardened systemd unit file for system (root) or user mode.
func RenderSystemdUnit(spec RenderSpec) string {
	execParts := make([]string, 0, 1+len(spec.AdapterArgs()))
	execParts = append(execParts, systemdQuote(spec.BinaryPath))
	for _, arg := range spec.AdapterArgs() {
		execParts = append(execParts, systemdQuote(arg))
	}

	var b strings.Builder
	b.WriteString("[Unit]\n")
	b.WriteString("Description=Magpie ESP8266 Display Adapter\n")
	b.WriteString("After=network-online.target\n")
	if spec.IsRoot {
		b.WriteString("Wants=network-online.target\n")
	}
	b.WriteString("\n[Service]\n")
	b.WriteString("Type=simple\n")
	fmt.Fprintf(&b, "ExecStart=%s\n", strings.Join(execParts, " "))
	b.WriteString("Restart=on-failure\n")
	b.WriteString("RestartSec=5\n")
	b.WriteString("NoNewPrivileges=true\n")
	if spec.IsRoot {
		b.WriteString("PrivateTmp=true\n")
		b.WriteString("ProtectSystem=strict\n")
		b.WriteString("ProtectHome=read-only\n")
		b.WriteString("ProtectControlGroups=true\n")
		b.WriteString("ProtectKernelTunables=true\n")
		b.WriteString("ProtectKernelModules=true\n")
	}
	b.WriteString("\n[Install]\n")
	if spec.IsRoot {
		b.WriteString("WantedBy=multi-user.target\n")
	} else {
		b.WriteString("WantedBy=default.target\n")
	}
	return b.String()
}

// RenderOpenWrtInit renders an OpenWrt procd /etc/init.d script.
func RenderOpenWrtInit(spec RenderSpec) string {
	cmdParts := make([]string, 0, 1+len(spec.AdapterArgs()))
	cmdParts = append(cmdParts, shQuote(spec.BinaryPath))
	for _, arg := range spec.AdapterArgs() {
		cmdParts = append(cmdParts, shQuote(arg))
	}

	var b strings.Builder
	b.WriteString("#!/bin/sh /etc/rc.common\n\n")
	b.WriteString("USE_PROCD=1\n")
	b.WriteString("START=95\n")
	b.WriteString("STOP=10\n\n")
	b.WriteString("start_service() {\n")
	b.WriteString("\tprocd_open_instance\n")
	fmt.Fprintf(&b, "\tprocd_set_param command %s\n", strings.Join(cmdParts, " "))
	b.WriteString("\tprocd_set_param respawn 3600 5 5\n")
	b.WriteString("\tprocd_set_param stdout 1\n")
	b.WriteString("\tprocd_set_param stderr 1\n")
	b.WriteString("\tprocd_close_instance\n")
	b.WriteString("}\n")
	return b.String()
}

// RenderLaunchdPlist renders a macOS launchd plist for LaunchDaemons (root) or LaunchAgents (user).
func RenderLaunchdPlist(spec RenderSpec) string {
	var b strings.Builder
	b.WriteString("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n")
	b.WriteString("<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n")
	b.WriteString("<plist version=\"1.0\">\n")
	b.WriteString("<dict>\n")
	b.WriteString("\t<key>Label</key>\n")
	fmt.Fprintf(&b, "\t<string>%s</string>\n", xmlEscape(launchdLabel))
	b.WriteString("\t<key>ProgramArguments</key>\n")
	b.WriteString("\t<array>\n")
	fmt.Fprintf(&b, "\t\t<string>%s</string>\n", xmlEscape(spec.BinaryPath))
	for _, arg := range spec.AdapterArgs() {
		fmt.Fprintf(&b, "\t\t<string>%s</string>\n", xmlEscape(arg))
	}
	b.WriteString("\t</array>\n")
	b.WriteString("\t<key>RunAtLoad</key>\n")
	b.WriteString("\t<true/>\n")
	b.WriteString("\t<key>KeepAlive</key>\n")
	b.WriteString("\t<true/>\n")
	if spec.LogPath != "" {
		b.WriteString("\t<key>StandardOutPath</key>\n")
		fmt.Fprintf(&b, "\t<string>%s</string>\n", xmlEscape(spec.LogPath))
		b.WriteString("\t<key>StandardErrorPath</key>\n")
		fmt.Fprintf(&b, "\t<string>%s</string>\n", xmlEscape(spec.LogPath))
	}
	b.WriteString("</dict>\n")
	b.WriteString("</plist>\n")
	return b.String()
}

func systemdQuote(s string) string {
	if s != "" && !strings.ContainsAny(s, " \t\n\r\"'\\$") {
		return s
	}
	replacer := strings.NewReplacer(`\`, `\\`, `"`, `\"`, `$`, `$$`)
	return `"` + replacer.Replace(s) + `"`
}

func shQuote(s string) string {
	return "'" + strings.ReplaceAll(s, "'", `'\''`) + "'"
}

func xmlEscape(s string) string {
	var buf bytes.Buffer
	_ = xml.EscapeText(&buf, []byte(s))
	return buf.String()
}
