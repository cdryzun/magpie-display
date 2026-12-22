#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace magpie {

constexpr uint16_t kConfigBlobBytes = 256;
constexpr char kConfigMagic[4] = {'M', 'G', 'C', '1'};

struct Config {
  char ssid[33] = {};
  char password[65] = {};
  char server[80] = {};  // "host:port" of the LAN snapshot endpoint.
  char token[65] = {};   // Up to 64-char bearer token plus NUL terminator.
};

constexpr size_t kConfigWireSize = 4 + sizeof(Config) + 1;
static_assert(kConfigWireSize <= kConfigBlobBytes,
              "EEPROM config blob must fit within kConfigBlobBytes");

inline uint8_t configChecksum(const Config& value) {
  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&value);
  uint8_t sum = 0x5A;
  for (size_t index = 0; index < sizeof(Config); ++index) {
    sum ^= bytes[index];
    sum = static_cast<uint8_t>((sum << 1) | (sum >> 7));
  }
  return sum;
}

// Splits "host:port" in place; returns host pointer into caller's buffer.
inline bool splitServer(char* address, const char*& host, uint16_t& port) {
  if (address == nullptr) return false;
  char* colon = strrchr(address, ':');
  if (colon == nullptr || colon == address || colon[1] == '\0') return false;
  const char* portText = colon + 1;
  if (*portText < '0' || *portText > '9') return false;
  char* end = nullptr;
  const long parsed = strtol(portText, &end, 10);
  if (end == portText || end == nullptr || *end != '\0') return false;
  if (parsed <= 0 || parsed > 65535) return false;
  *colon = '\0';
  host = address;
  port = static_cast<uint16_t>(parsed);
  return true;
}

inline size_t serializeConfig(const Config& value, uint8_t* out,
                              size_t capacity) {
  if (out == nullptr || capacity < kConfigWireSize) return 0;
  memcpy(out, kConfigMagic, 4);
  memcpy(out + 4, static_cast<const void*>(&value), sizeof(Config));
  out[4 + sizeof(Config)] = configChecksum(value);
  return kConfigWireSize;
}

inline bool deserializeConfig(const uint8_t* blob, size_t size, Config& out) {
  if (blob == nullptr || size < kConfigWireSize) return false;
  if (memcmp(blob, kConfigMagic, 4) != 0) return false;
  Config candidate;
  memcpy(static_cast<void*>(&candidate), blob + 4, sizeof(Config));
  if (configChecksum(candidate) != blob[4 + sizeof(Config)]) return false;
  // Guarantee every string field is safely NUL-terminated.
  candidate.ssid[sizeof(candidate.ssid) - 1] = '\0';
  candidate.password[sizeof(candidate.password) - 1] = '\0';
  candidate.server[sizeof(candidate.server) - 1] = '\0';
  candidate.token[sizeof(candidate.token) - 1] = '\0';
  out = candidate;
  return true;
}

#if defined(ARDUINO) && defined(ESP8266)
#include <EEPROM.h>

inline bool loadConfig(Config& out) {
  uint8_t blob[kConfigWireSize];
  for (size_t i = 0; i < kConfigWireSize; ++i) {
    blob[i] = static_cast<uint8_t>(EEPROM.read(static_cast<int>(i)));
  }
  return deserializeConfig(blob, sizeof(blob), out);
}

inline void saveConfig(const Config& value) {
  uint8_t blob[kConfigWireSize];
  serializeConfig(value, blob, sizeof(blob));
  for (size_t i = 0; i < kConfigWireSize; ++i) {
    EEPROM.write(static_cast<int>(i), blob[i]);
  }
  EEPROM.commit();
}
#endif

}  // namespace magpie
