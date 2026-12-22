# Set up hardware and serial provisioning

This guide covers the bill of materials, SPI wiring, `TFT_eSPI` panel configuration, CH340 USB serial drivers, and serial provisioning commands for `magpie-display`.

## Bill of materials

You can wire discrete modules by hand or use a pre-built **SD2 小电视** unit from <https://oshwhub.com/Q21182889/esp-xiao-dian-shi>, which routes the same pins on one carrier board.

| Component | Specification | Notes |
| :--- | :--- | :--- |
| Microcontroller | ESP8266 NodeMCU v2 with `ESP-12E` | 4 MB flash with `eagle.flash.4m1m.ld`, 80 KB DRAM, onboard CH340 USB-UART |
| Display panel | 1.3-inch IPS TFT, 240x240, ST7789 | 7-pin SPI header with `GND`, `VCC`, `SCL`, `SDA`, `RES`, `DC`, `BLK` at 3.3 V |
| USB cable | Data-capable Micro-USB or USB-C cable | Charge-only cables power the backlight without exposing a serial port |
| Enclosure | SD2 小电视 shell and carrier PCB | Optional open-hardware enclosure matching this exact pinout |

## Wire the ST7789 panel

The standard 7-pin 1.3-inch ST7789 breakout ties chip-select internally and exposes no `CS` or `MISO` pin. Wire the seven pins directly to the ESP8266 NodeMCU v2:

| ST7789 pin | NodeMCU label | ESP8266 GPIO | `tft_setup.h` macro | Function |
| :--- | :--- | :--- | :--- | :--- |
| `GND` | `GND` | Ground | None | Common ground |
| `VCC` | `3V3` | 3.3 V rail | None | 3.3 V power. Do not connect to `VIN` or `5V` |
| `SCL` | `D5` | `GPIO14` | `TFT_SCLK` as `PIN_D5` | Hardware SPI clock at 40 MHz |
| `SDA` | `D7` | `GPIO13` | `TFT_MOSI` as `PIN_D7` | Hardware SPI MOSI data, input-only on 7-pin panels |
| `RES` | `D4` | `GPIO2` | `TFT_RST` as `PIN_D4` | Panel hardware reset |
| `DC` | `D3` | `GPIO0` | `TFT_DC` as `PIN_D3` | Data and command register select |
| `BLK` | `D1` | `GPIO5` | `TFT_BL` as `PIN_D1` | Backlight PWM set to `180` of `255` at boot |

`D3` (`GPIO0`) and `D4` (`GPIO2`) are ESP8266 boot-mode pins that must stay high at reset. The 7-pin ST7789 module does not pull either line low, so you can flash and reboot the board at `460800` baud while the panel stays connected.

## Customize `firmware/include/tft_setup.h`

`TFT_eSPI` 2.5.0 discovers `<tft_setup.h>` from `firmware/include` automatically through `__has_include(<tft_setup.h>)`. Do not edit files inside `.pio/libdeps`.

`firmware/src/main.cpp` checks `#ifdef MAGPIE_TFT_SETUP` at compile time. If an include-path change causes `TFT_eSPI` to skip `firmware/include/tft_setup.h`, the build fails immediately rather than flashing a blank screen.

Adjust `firmware/include/tft_setup.h` only when your hardware differs from the reference BOM:

- **8-pin ST7789 modules with `CS`.** Wire `CS` to `D8`, which maps to `GPIO15`, and add `#define TFT_CS PIN_D8`.
- **Inverted colors or display offset.** Keep `#define ST7789_DRIVER`, `#define TFT_WIDTH 240`, and `#define TFT_HEIGHT 240`. If a third-party panel shifts pixels or inverts colors, change `panel.setRotation(0)` in `firmware/src/main.cpp` or define `TFT_INVERSION_ON` or `TFT_INVERSION_OFF` in `firmware/include/tft_setup.h`.
- **Long jumper wires.** If you see corrupted pixels on breadboard jumpers, lower `#define SPI_FREQUENCY 40000000` to `27000000`.
- **Leave `TFT_SDA_READ` undefined.** `TFT_eSPI` releases `SCLK` when entering its ESP8266 bit-banged read path, and 7-pin ST7789 modules have an input-only `SDA` pin.

## Install CH340 USB drivers

NodeMCU v2 and SD2 小电视 boards use a WCH CH340 USB-UART chip with USB vendor ID `1a86` and product ID `7523`.

- **macOS.** macOS 13 and newer include `AppleUSBCHCOM` and create `/dev/cu.usbserial-*` automatically. If you installed the WCH vendor package, the device also appears as `/dev/cu.wchusbserial*`. Pass the `/dev/cu.*` callout device rather than `/dev/tty.*`.
- **Linux.** The mainline `ch341` kernel module creates `/dev/ttyUSB0`. Grant your account serial access with `sudo usermod -aG dialout "$USER"` on Debian and Ubuntu, or `uucp` on Arch Linux, then sign in again. If `/dev/ttyUSB0` disappears right after plug-in, check `dmesg` for `brltty` claiming `1a86:7523` and remove or mask `brltty`.
- **Windows.** Install the WCH `CH341SER` driver so Device Manager lists a `USB-SERIAL CH340` `COM` port.

Run `task ports` or `pio device list` to list detected serial devices.

## Provision the device over USB serial

The firmware stores runtime settings in a 256-byte EEPROM record defined in `firmware/include/magpie/config.h` and guarded by a 4-byte `MGC1` magic header and a rotating XOR checksum. `WiFi.persistent(false)` disables redundant writes to the ESP8266 SDK flash sector.

### Use `device_config.py`

`tools/provisioning/device_config.py` opens the serial port at `115200 8N1`, waits for the CH340 auto-reset boot banner to finish, sends one command, and prints the device reply.

To run interactive Wi-Fi setup with automatic port detection:

```bash
python3 tools/provisioning/device_config.py
```

To send explicit commands to a chosen serial port:

```bash
python3 tools/provisioning/device_config.py /dev/ttyUSB0 SCAN
python3 tools/provisioning/device_config.py /dev/ttyUSB0 WIFI MyNetwork MyPassword
python3 tools/provisioning/device_config.py /dev/ttyUSB0 SRV 192.0.2.10:3470
python3 tools/provisioning/device_config.py /dev/ttyUSB0 TOK 0123456789abcdef0123456789abcdef
python3 tools/provisioning/device_config.py /dev/ttyUSB0 CFG
```

If `pyserial` is not installed in your system Python, run the script with PlatformIO's bundled interpreter at `~/.platformio/penv/bin/python`.

### Serial command reference

Connect any serial terminal at `115200` baud, `8` data bits, no parity, and `1` stop bit (`115200 8N1`). Terminate each command with `\n`. Any preceding `\r` is stripped.

| Command | Limits and syntax | Device reply | Behavior |
| :--- | :--- | :--- | :--- |
| `WIFI <ssid> <password>` | `ssid` max 32 bytes, `password` max 64 bytes. Splits on the first space after `WIFI ` | `OK wifi saved; rebooting` or `ERR ...` | Writes EEPROM and restarts ESP8266. Supports 2.4 GHz networks without spaces in the SSID |
| `SRV <host:port>` | `host:port` max 79 bytes, TCP port `1..65535` | `OK server saved; rebooting` or `ERR usage: SRV <host:port>` | Saves LAN `magpie-adapter` endpoint to EEPROM and restarts |
| `TOK <token>` | `token` max 64 bytes | `OK token saved; rebooting` or `ERR too long` | Saves Bearer token for `GET /snapshot` and `GET /details`, then restarts |
| `CFG` | No arguments | `ssid=<ssid> server=<host:port> token=<set>\|<empty>` | Reads active config without printing the Wi-Fi password or token value |
| `SCAN` | No arguments | `[Scan] <ssid> ch=<n> rssi=<dBm>` or `[Scan] no networks visible` | Blocks the main loop for a few seconds to scan 2.4 GHz channels |
| `PAGE <1-5>\|AUTO` | Digit `1` through `5`, or `AUTO` | `[Display] page pinned=<n>/5` or `OK page rotation resumed` | Freezes rotation on one page in RAM or restores timed rotation |
| `RDTEST` | No arguments | Four `[RDTEST] at=...` lines and `[RDTEST] result=PASS\|FAIL distinct=<n>/4` | Paints red, green, blue, and white patches, probes `RAMRD` (`0x2E`) on both clock edges, and re-initializes the ST7789 |

When `ssid` is empty, the firmware keeps the radio in `WIFI_OFF` mode and prints a `SETUP:` hint on serial every 30 seconds while still accepting USB NDJSON snapshot frames.
