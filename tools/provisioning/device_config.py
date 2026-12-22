#!/usr/bin/env python3
"""Interactive and CLI serial provisioning tool for the Magpie ESP8266 display.

Supported firmware commands (115200 8N1):
  WIFI <ssid> <password>   Save Wi-Fi credentials to EEPROM and reboot
  SRV <host:port>          Save LAN adapter address to EEPROM and reboot
  TOK <token>              Save LAN display Bearer token to EEPROM and reboot
  CFG                      Print persisted SSID, server, and token state
  SCAN                     Scan nearby 2.4 GHz Wi-Fi networks
  PAGE <1-5|AUTO>          Pin a display page or resume rotation
  RDTEST                   Run TFT SPI readback self-test
"""

from __future__ import annotations

import argparse
import getpass
import glob
import os
import sys
import time
from typing import Sequence

DEFAULT_BAUD = 115200
PORT_GLOBS: tuple[str, ...] = (
    "/dev/cu.usbserial*",
    "/dev/cu.SLAB_USBtoUART*",
    "/dev/cu.wchusbserial*",
    "/dev/ttyUSB*",
    "/dev/ttyACM*",
)
KNOWN_COMMANDS: frozenset[str] = frozenset(
    {"WIFI", "SRV", "TOK", "CFG", "SCAN", "PAGE", "RDTEST"}
)


def discover_ports() -> list[str]:
    found: list[str] = []
    seen: set[str] = set()
    for pattern in PORT_GLOBS:
        for candidate in sorted(glob.glob(pattern)):
            if candidate not in seen:
                seen.add(candidate)
                found.append(candidate)

    if not found:
        try:
            from serial.tools import list_ports

            for info in sorted(list_ports.comports(), key=lambda p: p.device):
                dev = info.device
                if (
                    "usbserial" in dev
                    or "SLAB_USBtoUART" in dev
                    or "ttyUSB" in dev
                    or "ttyACM" in dev
                ) and dev not in seen:
                    seen.add(dev)
                    found.append(dev)
        except Exception:
            pass
    return found


def resolve_port(explicit_port: str | None) -> str:
    if explicit_port:
        return explicit_port
    env_port = os.environ.get("MAGPIE_PORT", "").strip()
    if env_port:
        return env_port
    candidates = discover_ports()
    if not candidates:
        raise SystemExit(
            "error: no USB serial port detected (/dev/cu.usbserial*, "
            "/dev/cu.SLAB_USBtoUART*, /dev/ttyUSB*).\n"
            "Pass --port /dev/ttyUSB0 (or set MAGPIE_PORT)."
        )
    if len(candidates) > 1:
        joined = ", ".join(candidates)
        raise SystemExit(
            f"error: multiple serial ports detected ({joined}).\n"
            "Disambiguate with --port <device>."
        )
    return candidates[0]


def validate_server_endpoint(endpoint: str) -> str:
    value = endpoint.strip()
    if not value or any(ch.isspace() for ch in value) or ":" not in value:
        raise ValueError("server must be formatted as <host:port>")
    host, port_text = value.rsplit(":", 1)
    if not host or not port_text.isdigit():
        raise ValueError("server must be formatted as <host:port>")
    port = int(port_text)
    if port < 1 or port > 65535:
        raise ValueError("server port must be between 1 and 65535")
    return value


def build_wire_command(tokens: Sequence[str]) -> tuple[str, float]:
    if not tokens:
        raise ValueError("empty command")
    verb = tokens[0].strip().upper()
    rest = list(tokens[1:])

    if verb not in KNOWN_COMMANDS:
        raise ValueError(
            f"unsupported command '{verb}' "
            f"(expected one of: {', '.join(sorted(KNOWN_COMMANDS))})"
        )

    if verb in {"CFG", "SCAN", "RDTEST"}:
        if rest:
            raise ValueError(f"{verb} takes no arguments")
        wait_s = 8.0 if verb == "SCAN" else 3.0
        return verb, wait_s

    if verb == "PAGE":
        if len(rest) != 1:
            raise ValueError("usage: PAGE <1-5|AUTO>")
        target = rest[0].strip().upper()
        if target != "AUTO" and target not in {"1", "2", "3", "4", "5"}:
            raise ValueError("PAGE argument must be 1..5 or AUTO")
        return f"PAGE {target}", 2.5

    if verb == "SRV":
        if len(rest) != 1:
            raise ValueError("usage: SRV <host:port>")
        endpoint = validate_server_endpoint(rest[0])
        return f"SRV {endpoint}", 4.0

    if verb == "TOK":
        if len(rest) > 1:
            raise ValueError("usage: TOK [token]")
        token = rest[0].strip() if rest else getpass.getpass("Display Bearer token: ").strip()
        if not token or any(ch in token for ch in ("\r", "\n", "\x00")):
            raise ValueError("token must not be empty or contain control newlines")
        return f"TOK {token}", 4.0

    # WIFI
    if len(rest) == 0:
        ssid = input("Wi-Fi SSID: ").strip()
        password = getpass.getpass("Wi-Fi password: ")
    elif len(rest) == 1:
        ssid = rest[0].strip()
        password = getpass.getpass(f"Wi-Fi password for '{ssid}': ")
    else:
        ssid, password = rest[0].strip(), " ".join(rest[1:])

    if not ssid or " " in ssid:
        raise ValueError("SSID must be non-empty and contain no spaces")
    if not password or any(ch in password for ch in ("\r", "\n", "\x00")):
        raise ValueError("password must be non-empty")
    return f"WIFI {ssid} {password}", 5.0


def open_serial_connection(port_path: str, baud: int, settle_s: float):
    try:
        import serial
    except ImportError as exc:
        raise SystemExit(
            f"error: pyserial is required ({exc}).\n"
            "Install with 'python3 -m pip install pyserial' or run via "
            "~/.platformio/penv/bin/python3."
        ) from exc

    try:
        conn = serial.Serial(port_path, baudrate=baud, timeout=0.25)
    except Exception as exc:
        raise SystemExit(f"error: failed to open {port_path} at {baud} baud: {exc}") from exc

    if settle_s > 0:
        time.sleep(settle_s)
    conn.reset_input_buffer()
    return conn


def send_and_collect(conn, wire_cmd: str, window_s: float) -> list[str]:
    conn.reset_input_buffer()
    conn.write((wire_cmd + "\n").encode("utf-8"))
    conn.flush()

    deadline = time.monotonic() + window_s
    buf = bytearray()
    while time.monotonic() < deadline:
        waiting = conn.in_waiting
        chunk = conn.read(waiting if waiting > 0 else 1)
        if chunk:
            buf.extend(chunk)
        else:
            time.sleep(0.05)

    decoded = buf.decode("utf-8", errors="replace")
    return [line.strip() for line in decoded.splitlines() if line.strip()]


def interactive_session(conn, port_path: str, timeout_override: float | None) -> int:
    print(f"Connected to Magpie display on {port_path} ({DEFAULT_BAUD} 8N1).")
    print(
        "Commands: WIFI [ssid] [pass] | SRV <host:port> | TOK [token] | "
        "CFG | SCAN | PAGE <1-5|AUTO> | RDTEST | SETUP | QUIT"
    )
    while True:
        try:
            raw = input("magpie> ").strip()
        except (EOFError, KeyboardInterrupt):
            print()
            return 0

        if not raw:
            continue
        upper = raw.upper()
        if upper in {"QUIT", "EXIT", "Q"}:
            return 0
        if upper in {"HELP", "?"}:
            print(
                "  SETUP                Guided Wi-Fi + adapter server + token setup\n"
                "  WIFI [ssid] [pass]   Configure 2.4 GHz Wi-Fi credentials\n"
                "  SRV <host:port>      Configure LAN adapter endpoint\n"
                "  TOK [token]          Configure LAN display Bearer token\n"
                "  CFG                  Inspect stored configuration\n"
                "  SCAN                 Scan visible 2.4 GHz Wi-Fi networks\n"
                "  PAGE <1-5|AUTO>      Pin a display page or restore rotation\n"
                "  RDTEST               Run TFT SPI readback diagnostic\n"
                "  QUIT                 Exit provisioning CLI"
            )
            continue

        if upper == "SETUP":
            try:
                steps: list[tuple[str, float]] = []
                ssid = input("Wi-Fi SSID (leave blank to skip): ").strip()
                if ssid:
                    cmd, wait_s = build_wire_command(["WIFI", ssid])
                    steps.append((cmd, wait_s))
                srv = input("Adapter host:port (leave blank to skip): ").strip()
                if srv:
                    cmd, wait_s = build_wire_command(["SRV", srv])
                    steps.append((cmd, wait_s))
                tok = getpass.getpass("Display Bearer token (leave blank to skip): ").strip()
                if tok:
                    cmd, wait_s = build_wire_command(["TOK", tok])
                    steps.append((cmd, wait_s))
                steps.append(("CFG", 3.0))
                for cmd, wait_s in steps:
                    lines = send_and_collect(conn, cmd, timeout_override or wait_s)
                    print("\n".join(lines[-8:]) if lines else "<no reply>")
            except ValueError as exc:
                print(f"error: {exc}", file=sys.stderr)
            continue

        try:
            wire_cmd, default_wait = build_wire_command(raw.split())
        except ValueError as exc:
            print(f"error: {exc}", file=sys.stderr)
            continue

        lines = send_and_collect(conn, wire_cmd, timeout_override or default_wait)
        print("\n".join(lines[-12:]) if lines else "<no reply>")


def parse_args(argv: Sequence[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Provision and diagnose a Magpie ESP8266 display over USB serial."
    )
    parser.add_argument(
        "-p",
        "--port",
        help="Serial device path (auto-detected from /dev/cu.usbserial*, "
        "/dev/cu.SLAB_USBtoUART*, /dev/ttyUSB* when omitted)",
    )
    parser.add_argument(
        "-b",
        "--baud",
        type=int,
        default=DEFAULT_BAUD,
        help=f"Serial baud rate (default: {DEFAULT_BAUD})",
    )
    parser.add_argument(
        "--settle",
        type=float,
        default=2.5,
        help="Seconds to wait after opening the port for ESP8266 reset (default: 2.5)",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=None,
        help="Override reply collection window in seconds",
    )
    parser.add_argument(
        "--list-ports",
        action="store_true",
        help="List auto-detected USB serial ports and exit",
    )
    parser.add_argument(
        "command",
        nargs="*",
        help="Optional command (WIFI, SRV, TOK, CFG, SCAN, PAGE, RDTEST). "
        "Starts interactive REPL when omitted.",
    )
    return parser.parse_args(list(argv))


def main(argv: Sequence[str] | None = None) -> int:
    args = parse_args(sys.argv[1:] if argv is None else argv)

    if args.list_ports:
        ports = discover_ports()
        if not ports:
            print("No matching USB serial ports detected.")
            return 1
        for dev in ports:
            print(dev)
        return 0

    tokens = list(args.command)
    explicit_port = args.port
    if not explicit_port and tokens and tokens[0].startswith("/dev/"):
        explicit_port = tokens.pop(0)

    port_path = resolve_port(explicit_port)

    if tokens:
        try:
            wire_cmd, default_wait = build_wire_command(tokens)
        except ValueError as exc:
            sys.stderr.write(f"error: {exc}\n")
            return 2
        conn = open_serial_connection(port_path, args.baud, args.settle)
        try:
            lines = send_and_collect(conn, wire_cmd, args.timeout or default_wait)
        finally:
            conn.close()
        print("\n".join(lines[-12:]) if lines else "<no reply>")
        return 0

    conn = open_serial_connection(port_path, args.baud, args.settle)
    try:
        return interactive_session(conn, port_path, args.timeout)
    finally:
        conn.close()


if __name__ == "__main__":
    raise SystemExit(main())
