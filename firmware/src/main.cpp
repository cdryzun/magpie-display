// Magpie ESP8266 display firmware entrypoint.
// Primary transport: authenticated LAN HTTP polling (/snapshot 2s, /details 4s).
// Fallback transport: USB serial NDJSON at 115200 baud.
// Provisioning credentials are stored in EEPROM via serial commands, never in source.

#include <Arduino.h>
#include <EEPROM.h>
#include <ESP8266WiFi.h>
#include <SPI.h>
#include <TFT_eSPI.h>
#include <memory>

#include <magpie/config.h>
#include <magpie/display.h>
#include <magpie/http_client.h>
#include <magpie/serial_cli.h>

#ifndef MAGPIE_TFT_SETUP
#error "firmware/include/tft_setup.h is not active; check the TFT_eSPI include path"
#endif

namespace {

constexpr uint32_t kFetchIntervalMs = 2000;
constexpr uint8_t kDetailsDivisor = 2;
constexpr uint32_t kWifiRetryMs = 20000;
constexpr uint32_t kWifiConnectTimeoutMs = 12000;
constexpr uint32_t kHintIntervalMs = 30000;

TFT_eSPI panel;
magpie::TftDisplay display(panel);
magpie::Snapshot candidate;
WiFiClient client;
magpie::Config config;

uint16_t fetchCount = 0;
char serialLine[magpie::kMaxFrameBytes];
uint16_t serialLength = 0;
uint32_t lastWifiAttemptAt = 0;
uint32_t lastFetchAt = 0;
uint32_t lastHintAt = 0;
bool wifiConnecting = false;
bool wifiConnectedLogged = false;
magpie::Page loggedPage = magpie::Page::Overview;

void applyAndRestart(const __FlashStringHelper* message) {
  magpie::saveConfig(config);
  Serial.println(message);
  Serial.flush();
  delay(50);
  ESP.restart();
}

// Bit-banged SDA readback diagnostic (RDTEST) for checking whether a panel
// exposes bidirectional SDA GRAM readback without relying on TFT_eSPI's broken
// ESP8266 begin_SDA_Read() path.
uint8_t sdReadByte(bool sampleHigh) {
  uint8_t value = 0;
  for (uint8_t bit = 0; bit < 8; ++bit) {
    digitalWrite(TFT_SCLK, LOW);
    delayMicroseconds(2);
    if (sampleHigh) digitalWrite(TFT_SCLK, HIGH);
    delayMicroseconds(2);
    value = static_cast<uint8_t>((value << 1) | (digitalRead(TFT_MOSI) ? 1 : 0));
    if (!sampleHigh) digitalWrite(TFT_SCLK, HIGH);
    delayMicroseconds(2);
  }
  return value;
}

uint32_t readPixelSd(int16_t x, int16_t y, bool sampleHigh, uint8_t* idle) {
  panel.writecommand(0x2A);  // CASET
  panel.writedata(static_cast<uint8_t>(x >> 8));
  panel.writedata(static_cast<uint8_t>(x));
  panel.writedata(static_cast<uint8_t>(x >> 8));
  panel.writedata(static_cast<uint8_t>(x));
  panel.writecommand(0x2B);  // PASET
  panel.writedata(static_cast<uint8_t>(y >> 8));
  panel.writedata(static_cast<uint8_t>(y));
  panel.writedata(static_cast<uint8_t>(y >> 8));
  panel.writedata(static_cast<uint8_t>(y));
  panel.writecommand(0x2E);  // RAMRD

  SPI.end();
  pinMode(TFT_SCLK, OUTPUT);
  digitalWrite(TFT_SCLK, LOW);
  pinMode(TFT_MOSI, INPUT);
  *idle = digitalRead(TFT_MOSI) ? 1 : 0;
  sdReadByte(sampleHigh);  // Dummy read cycle.
  const uint8_t r = sdReadByte(sampleHigh);
  const uint8_t g = sdReadByte(sampleHigh);
  const uint8_t b = sdReadByte(sampleHigh);
  SPI.begin();

  panel.writecommand(0x00);         // NOP ends RAMRD stream.
  panel.setWindow(0, 0, 239, 239);  // Reset cached window.
  return (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | b;
}

void runReadbackTest() {
  struct Patch {
    int16_t x;
    uint16_t color;
  };
  static constexpr Patch kPatches[] = {
      {24, 0xF800},   // red
      {72, 0x07E0},   // green
      {120, 0x001F},  // blue
      {168, 0xFFFF},  // white
  };

  for (const Patch& patch : kPatches) {
    panel.fillRect(patch.x, 96, 24, 24, patch.color);
  }
  panel.writecommand(TFT_COLMOD);
  panel.writedata(0x66);
  delay(10);

  uint32_t readsLow[4];
  uint32_t readsHigh[4];
  for (uint8_t i = 0; i < 4; ++i) {
    const int16_t x = static_cast<int16_t>(kPatches[i].x + 12);
    uint8_t idleLow = 0;
    uint8_t idleHigh = 0;
    readsLow[i] = readPixelSd(x, 108, false, &idleLow);
    readsHigh[i] = readPixelSd(x, 108, true, &idleHigh);
    Serial.printf("[RDTEST] at=%d wrote=%04X low=%06X high=%06X idle=%u%u\n",
                  static_cast<int>(x), kPatches[i].color, readsLow[i],
                  readsHigh[i], idleLow, idleHigh);
  }

  panel.writecommand(TFT_COLMOD);
  panel.writedata(0x55);
  delay(10);

  // Full panel re-init restores controller state after RAMRD stream.
  panel.init();
  panel.setRotation(0);
  panel.setSwapBytes(true);
  panel.setTextSize(1);
  panel.setTextPadding(0);

  uint8_t distinct = 0;
  for (uint8_t a = 0; a < 4; ++a) {
    bool seen = false;
    for (uint8_t b = 0; b < a; ++b) {
      seen = seen || (readsLow[b] == readsLow[a] && readsHigh[b] == readsHigh[a]);
    }
    if (!seen) ++distinct;
  }
  Serial.printf("[RDTEST] result=%s distinct=%u/4\n",
                distinct == 4 ? "PASS" : "FAIL",
                static_cast<unsigned>(distinct));
  display.requestRedraw();
}

void executeCommand(const magpie::ParsedCommand& cmd) {
  if (cmd.status == magpie::CommandStatus::ErrorTooLong) {
    Serial.println(F("ERR too long"));
    return;
  }
  if (cmd.status == magpie::CommandStatus::ErrorUsage) {
    switch (cmd.kind) {
      case magpie::CommandKind::Wifi:
        Serial.println(F("ERR usage: WIFI <ssid> <password>"));
        return;
      case magpie::CommandKind::Server:
        Serial.println(F("ERR usage: SRV <host:port>"));
        return;
      case magpie::CommandKind::Token:
        Serial.println(F("ERR usage: TOK <token>"));
        return;
      case magpie::CommandKind::Page:
        Serial.println(F("ERR usage: PAGE <1-5>|AUTO"));
        return;
      default:
        Serial.println(F("ERR unknown command"));
        return;
    }
  }

  switch (cmd.kind) {
    case magpie::CommandKind::Wifi:
      snprintf(config.ssid, sizeof(config.ssid), "%.32s", cmd.arg1);
      snprintf(config.password, sizeof(config.password), "%.64s", cmd.arg2);
      applyAndRestart(F("OK wifi saved; rebooting"));
      break;
    case magpie::CommandKind::Server:
      snprintf(config.server, sizeof(config.server), "%.79s", cmd.arg1);
      applyAndRestart(F("OK server saved; rebooting"));
      break;
    case magpie::CommandKind::Token:
      snprintf(config.token, sizeof(config.token), "%.64s", cmd.arg1);
      applyAndRestart(F("OK token saved; rebooting"));
      break;
    case magpie::CommandKind::ConfigQuery:
      Serial.printf("ssid=%s server=%s token=%s\n", config.ssid, config.server,
                    config.token[0] != '\0' ? "<set>" : "<empty>");
      break;
    case magpie::CommandKind::Scan: {
      WiFi.mode(WIFI_STA);
      const int count = WiFi.scanNetworks();
      for (int i = 0; i < count; ++i) {
        Serial.printf("[Scan] %s ch=%d rssi=%d\n", WiFi.SSID(i).c_str(),
                      WiFi.channel(i), WiFi.RSSI(i));
      }
      if (count <= 0) Serial.println(F("[Scan] no networks visible"));
      WiFi.scanDelete();
      break;
    }
    case magpie::CommandKind::Page:
      display.setPageOverride(cmd.page);
      if (cmd.page < 0) {
        Serial.println(F("OK page rotation resumed"));
      } else {
        Serial.printf("[Display] page pinned=%d/5\n", static_cast<int>(cmd.page) + 1);
      }
      break;
    case magpie::CommandKind::ReadbackTest:
      runReadbackTest();
      break;
    case magpie::CommandKind::Unknown:
      Serial.println(F("ERR unknown command"));
      break;
  }
}

void fetchSnapshot() {
  char address[sizeof(config.server)];
  snprintf(address, sizeof(address), "%s", config.server);
  const char* host = nullptr;
  uint16_t port = 0;
  if (!magpie::splitServer(address, host, port)) return;

  const uint32_t startedAt = millis();
  client.setTimeout(magpie::kHttpRequestTimeoutMs);
  if (!client.connect(host, port)) return;

  client.printf("GET /snapshot HTTP/1.0\r\nHost: %s:%u\r\n"
                "Authorization: Bearer %s\r\nConnection: close\r\n\r\n",
                host, port, config.token);
  char line[magpie::kMaxFrameBytes];
  size_t length = 0;
  if (!magpie::readResponseHeaders(client, line, sizeof(line), startedAt)) {
    client.stop();
    return;
  }
  const bool hasBody =
      magpie::readResponseLine(client, line, sizeof(line), length, startedAt);
  client.stop();

  if (hasBody &&
      magpie::parseSnapshot(line, length, candidate) == magpie::ParseResult::Valid) {
    display.applySnapshot(candidate, millis());
    Serial.printf("[Snapshot] accepted seq=%lu source_ok=%u calls=%llu age=%lu heap=%lu\n",
                  static_cast<unsigned long>(candidate.seq), candidate.ok,
                  static_cast<unsigned long long>(candidate.calls),
                  static_cast<unsigned long>(candidate.age),
                  static_cast<unsigned long>(ESP.getFreeHeap()));
  } else {
    Serial.println(F("[Snapshot] missing or invalid response body"));
  }
}

void fetchDetails() {
  char address[sizeof(config.server)];
  snprintf(address, sizeof(address), "%s", config.server);
  const char* host = nullptr;
  uint16_t port = 0;
  if (!magpie::splitServer(address, host, port)) return;

  const uint32_t startedAt = millis();
  client.setTimeout(magpie::kHttpRequestTimeoutMs);
  if (!client.connect(host, port)) return;

  client.printf("GET /details HTTP/1.0\r\nHost: %s:%u\r\n"
                "Authorization: Bearer %s\r\nConnection: close\r\n\r\n",
                host, port, config.token);
  char header[256];
  size_t length = 0;
  if (!magpie::readResponseHeaders(client, header, sizeof(header), startedAt)) {
    client.stop();
    return;
  }
  std::unique_ptr<char[]> body(new (std::nothrow) char[3072]);
  if (body &&
      magpie::readResponseLine(client, body.get(), 3072, length, startedAt)) {
    const bool accepted = display.applyDetails(body.get(), length);
    Serial.printf("[Details] accepted=%u bytes=%u heap=%lu max_block=%lu frag=%u\n",
                  accepted, static_cast<unsigned>(length),
                  static_cast<unsigned long>(ESP.getFreeHeap()),
                  static_cast<unsigned long>(ESP.getMaxFreeBlockSize()),
                  static_cast<unsigned>(ESP.getHeapFragmentation()));
  }
  client.stop();
}

void wifiMachine(uint32_t now) {
  if (config.ssid[0] == '\0') {
    if (now - lastHintAt >= kHintIntervalMs) {
      lastHintAt = now;
      Serial.println(F("SETUP: send 'WIFI <ssid> <password>', "
                       "'SRV <host:port>' and 'TOK <token>' at 115200"));
    }
    return;
  }

  const wl_status_t status = WiFi.status();
  if (status == WL_CONNECTED) {
    if (!wifiConnectedLogged) {
      wifiConnectedLogged = true;
      Serial.printf("[WiFi] connected ip=%s rssi=%d\n",
                    WiFi.localIP().toString().c_str(), WiFi.RSSI());
    }
    return;
  }

  wifiConnectedLogged = false;
  if (wifiConnecting) {
    if (now - lastWifiAttemptAt >= kWifiConnectTimeoutMs) {
      wifiConnecting = false;
      Serial.printf("[WiFi] connect failed status=%d\n", status);
      WiFi.disconnect();
    }
    return;
  }

  if (now - lastWifiAttemptAt >= kWifiRetryMs) {
    lastWifiAttemptAt = now;
    WiFi.begin(config.ssid, config.password);
    wifiConnecting = true;
  }
}

void logPageChange(uint32_t now) {
  const magpie::Page current = display.page(now);
  if (current != loggedPage) {
    loggedPage = current;
    Serial.printf("[Display] page=%u agents=%u providers=%u\n",
                  static_cast<unsigned>(current) + 1,
                  static_cast<unsigned>(display.agentCount()),
                  static_cast<unsigned>(display.providerCount()));
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  Serial.setRxBufferSize(512);
  EEPROM.begin(magpie::kConfigBlobBytes);
  if (!magpie::loadConfig(config)) config = magpie::Config{};
  Serial.printf("[Config] ssid=%s server=%s token=%s\n", config.ssid,
                config.server, config.token[0] != '\0' ? "<set>" : "<empty>");

  panel.begin();
  panel.setRotation(0);
  {
    setup_t tftSetup;
    panel.getSetup(tftSetup);
    Serial.printf("[Display] driver=0x%04X %dx%d dc=%d rst=%d cs=%d bl=%d\n",
                  static_cast<unsigned>(tftSetup.tft_driver),
                  static_cast<int>(tftSetup.tft_width),
                  static_cast<int>(tftSetup.tft_height),
                  static_cast<int>(tftSetup.pin_tft_dc),
                  static_cast<int>(tftSetup.pin_tft_rst),
                  static_cast<int>(tftSetup.pin_tft_cs),
                  static_cast<int>(tftSetup.pin_tft_led));
  }
  pinMode(TFT_BL, OUTPUT);
  analogWrite(TFT_BL, 180);
  display.begin();

  WiFi.persistent(false);
  if (config.ssid[0] != '\0') {
    WiFi.mode(WIFI_STA);
    WiFi.begin(config.ssid, config.password);
    lastWifiAttemptAt = millis();
    wifiConnecting = true;
  } else {
    WiFi.mode(WIFI_OFF);
  }
  Serial.println(F("[Boot] Magpie display ready"));
}

void loop() {
  const uint32_t now = millis();
  display.poll(now);
  logPageChange(now);

  while (Serial.available() > 0) {
    const int value = Serial.read();
    if (value < 0) break;
    const char ch = static_cast<char>(value);
    if (ch == '\n') {
      if (serialLength > 0) {
        if (serialLine[serialLength - 1] == '\r') --serialLength;
        serialLine[serialLength] = '\0';
        if (magpie::isCommandLine(serialLine)) {
          executeCommand(magpie::parseCommand(serialLine));
        } else if (magpie::parseSnapshot(serialLine, serialLength, candidate) ==
                   magpie::ParseResult::Valid) {
          display.applySnapshot(candidate, now);
        }
        serialLength = 0;
      }
      continue;
    }
    if (static_cast<size_t>(serialLength) + 1 < sizeof(serialLine)) {
      serialLine[serialLength++] = ch;
    }
  }

  wifiMachine(now);
  const bool wifiUp = (WiFi.status() == WL_CONNECTED);
  display.setSignal(wifiUp, wifiUp ? magpie::layout::signalBars(WiFi.RSSI()) : 0);

  if (wifiUp && config.server[0] != '\0' &&
      now - lastFetchAt >= kFetchIntervalMs) {
    lastFetchAt = now;
    fetchSnapshot();
    display.poll(millis());
    if (fetchCount % kDetailsDivisor == 0) {
      fetchDetails();
      display.poll(millis());
    }
    ++fetchCount;
    logPageChange(millis());
    if (millis() - lastFetchAt >= kFetchIntervalMs) lastFetchAt = millis();
  }

  delay(2);
}
