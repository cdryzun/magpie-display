# magpie-display

[简体中文](README.md) | [Hardware setup](docs/hardware.md) | [Wire protocol](docs/protocol.md)

`magpie-display` renders daily [Magpie](https://github.com/yetone/magpie) model usage, token totals, latency, and provider quotas on a 1.3-inch 240x240 ST7789 SPI display driven by an ESP8266 NodeMCU v2. The firmware draws directly through `TFT_eSPI` 2.5.0 and `ArduinoJson` 6.20+.

A companion Go daemon, `magpie-adapter`, polls Magpie, strips sensitive labels, and serves authenticated `/snapshot` and `/details` endpoints over LAN HTTP. It can also stream newline-delimited JSON frames over USB serial at 115200 baud.

| Hardware demo (SD2 enclosure) | 5-page UI cycle (firmware renderer) |
| :---: | :---: |
| ![Hardware demo](docs/images/demo-hardware.gif) | ![UI cycle](docs/images/demo-ui.gif) |

<details>
<summary>Full 15-frame state preview sheet (waiting, live, stale, offline, all batches)</summary>

![Display preview sheet](docs/images/preview-sheet.png)

</details>

## How data flows

```mermaid
flowchart LR
	M["Magpie API (/v1/magpie/usage, /v1/magpie/quotas)"] -->|"HTTPS or loopback HTTP"| A["magpie-adapter (Go)"]
	A -->|"LAN HTTP GET /snapshot (2s) + /details (4s)"| D["ESP8266 + 240x240 ST7789"]
	A -.->|"Fallback: USB 115200 NDJSON (v1)"| D
```

In LAN mode, the panel rotates through five pages every 8 seconds: Overview, Tokens, Quota, Agents, and Providers. When `/details` has no rows, or when you run over USB serial alone, the schedule shrinks to the first three pages. Same-page value updates coalesce on a 5-second gate and repaint only changed regions.

## Clone the repository

To clone over SSH, register your public key with GitHub first, even for public repositories:

```bash
git clone git@github.com:cdryzun/magpie-display.git
cd magpie-display
```

To clone anonymously without an SSH key, use HTTPS:

```bash
git clone https://github.com/cdryzun/magpie-display.git
cd magpie-display
```

## Quick start

### 1. Check prerequisites

Install Go 1.23 or newer, PlatformIO Core, Python 3 with `Pillow` and `pyserial`, and [Task](https://taskfile.dev). Read [docs/hardware.md](docs/hardware.md) for wiring (`DC=D3, RST=D4, MOSI=D7, SCLK=D5, BL=D1`) and CH340 USB drivers.

### 2. Build and flash the firmware

Connect the ESP8266 over a data-capable USB cable, build the firmware, and flash your serial port:

```bash
task build
task upload PORT=/dev/ttyUSB0
```

If you omit `PORT`, the upload task probes standard macOS and Linux USB serial device names.

### 3. Install and run `magpie-adapter`

Download the prebuilt release binary with `SHA256SUMS.txt` verification, register the background service, and check its status:

```sh
curl -fsSL https://raw.githubusercontent.com/cdryzun/magpie-display/main/scripts/install.sh | sh \
	&& magpie-adapter server install \
	&& magpie-adapter server status
```

`scripts/install.sh` detects Linux (`amd64`, `arm64`, `mipsle`) and macOS (`arm64`, `amd64`), verifies the SHA-256 digest before installing into `/usr/local/bin` or `~/.local/bin`, and accepts these options:

- **Pin a release tag.** Set `VERSION=v0.1.0` in the shell environment before `sh`.
- **Use a GitHub release mirror.** Set `GITHUB_MIRROR=https://mirror.example.com` or pass `sh -s -- --mirror https://mirror.example.com`.
- **Remove the binary.** Pass `sh -s -- --uninstall`.

`magpie-adapter server install` detects `systemd`, OpenWrt `procd`, or macOS `launchd` automatically (or takes `--manager` and `--dry-run`). By default, it polls `http://127.0.0.1:3425` every `3s` and listens on `:3470`. If the display token file is missing, it generates a random 32-byte hex token with mode `0600` at `/etc/magpie/display-token` for root or `~/.config/magpie-display/display-token` for non-root users.

Write your upstream Magpie API key with mode `0600` (use `~/.config/magpie-display/api-key` when not running as root) and restart the service:

```sh
umask 077
printf '%s\n' 'your-magpie-api-key' > /etc/magpie/api-key
magpie-adapter server restart
magpie-adapter server status
```

Manage the installed daemon with these subcommands:

- `magpie-adapter server status` prints the binary version, service state, `0600` secret file checks, and a live local `/snapshot` probe.
- `magpie-adapter server restart` restarts the background unit after you write or rotate secret files.
- `magpie-adapter server uninstall` stops and removes the service definition while keeping your secret files intact.
- `magpie-adapter version` prints the version and target platform.

#### Alternative deployment paths

To run directly from source without installing a service (add `--allow-insecure-http` only for plain LAN HTTP to a non-loopback host, and use `https://` for remote hosts):

```sh
umask 077
printf '%s\n' 'your-magpie-api-key' > ./magpie-api.key
openssl rand -hex 32 > ./display.token
cd adapter
go run ./cmd/magpie-adapter \
	--url http://127.0.0.1:3425 \
	--api-key-file ../magpie-api.key \
	--listen :3470 \
	--display-token-file ../display.token \
	--interval 3s
```

For container or manual unit deployments, use the templates under `deploy/`:

- `deploy/Dockerfile` builds a static Go binary on `gcr.io/distroless/static-debian12:nonroot`.
- `deploy/docker-compose.yml` mounts mode-600 secret files read-only and exposes `:3470`.
- `deploy/systemd/magpie-adapter.service` and `deploy/openwrt/magpie-adapter.init` provide standalone service templates.

### 4. Provision the display over USB serial

Write your 2.4 GHz Wi-Fi credentials, adapter address, and display token to EEPROM with `tools/provisioning/device_config.py`:

```bash
python3 tools/provisioning/device_config.py /dev/ttyUSB0 WIFI <ssid> <password>
python3 tools/provisioning/device_config.py /dev/ttyUSB0 SRV <adapter-lan-ip>:3470
python3 tools/provisioning/device_config.py /dev/ttyUSB0 TOK "$(cat /etc/magpie/display-token)"
```

To run without Wi-Fi, skip EEPROM provisioning and pass `--port /dev/ttyUSB0` to `magpie-adapter` to stream v1 NDJSON frames over USB serial.

## Serial commands

Send newline-terminated commands over UART at `115200 8N1`. See [docs/hardware.md](docs/hardware.md) for response formats and troubleshooting.

| Command | Action | Persisted in EEPROM |
| :--- | :--- | :--- |
| `WIFI <ssid> <password>` | Save 2.4 GHz Wi-Fi credentials and reboot | Yes |
| `SRV <host:port>` | Save the `magpie-adapter` LAN address and reboot | Yes |
| `TOK <token>` | Save the LAN HTTP bearer token and reboot | Yes |
| `CFG` | Print `ssid`, `server`, and whether `token` is set | No |
| `SCAN` | Scan visible 2.4 GHz Wi-Fi networks | No |
| `PAGE <1-5>\|AUTO` | Pin one page for inspection or resume auto-rotation | No |
| `RDTEST` | Paint four RGB565 patches and test ST7789 `SDA` readback | No |

## Repository layout

- `platformio.ini` defines the `nodemcuv2` environment with `TFT_eSPI` 2.5.0 and `ArduinoJson` 6.20+.
- `firmware/src/main.cpp` wires EEPROM configuration, Wi-Fi state, HTTP polling, the serial CLI, and the USB NDJSON fallback.
- `firmware/include/tft_setup.h` configures the ST7789 240x240 pinout, fonts, and 40 MHz SPI bus discovered by `TFT_eSPI`.
- `firmware/include/magpie/` holds the C++17 modules: `protocol.h`, `model.h`, `layout.h`, `glyphs.h`, `display.h`, `http_client.h`, `config.h`, and `serial_cli.h`.
- `firmware/test/run_native.sh` runs the host-native C++17 test suites under AddressSanitizer and UndefinedBehaviorSanitizer.
- `adapter/cmd/magpie-adapter` is the CLI entrypoint for Go module `github.com/cdryzun/magpie-display/adapter`, backed by `adapter/internal/{config,protocol,upstream,server,serial,pipeline,service}`.
- `scripts/install.sh` installs prebuilt `magpie-adapter` binaries from GitHub Releases after `SHA256SUMS.txt` verification.
- `deploy/` holds container, Compose, `systemd`, and OpenWrt `procd` templates.
- `tools/provisioning/device_config.py` configures the device over USB serial with automatic port detection.
- `tools/fontgen/generate.py` generates `firmware/include/magpie/glyphs.h` from Noto Sans SC Medium under SIL OFL-1.1.
- `tools/preview/` renders `.pio/preview/sheet.png` on the host using the firmware display headers.
- `tools/scripts/check_repo.sh` checks license identifiers, forbidden strings, and script syntax.

## Verify changes

Run these `Taskfile.yml` targets from the repository root:

```bash
task check
task test
task build
task preview
task verify
task upload PORT=/dev/ttyUSB0
```

`task verify` runs `task check`, `task test`, `task build`, and `task preview` in sequence.

## Upstream and references

- Magpie usage and quota service: <https://github.com/yetone/magpie>
- ESP32 Magpie display reference: <https://github.com/peterroe/magpie-usage-display>
- SD2 小电视 open hardware enclosure and carrier board: <https://oshwhub.com/Q21182889/esp-xiao-dian-shi>

## License

This project is licensed under the `MIT + NO CLAUDE License` with SPDX identifier `LicenseRef-MITNC-1.0`. Read [LICENSE](LICENSE) for the full terms and [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES) for third-party attributions.
