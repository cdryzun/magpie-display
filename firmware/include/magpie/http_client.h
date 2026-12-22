#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace magpie {

constexpr uint32_t kHttpRequestTimeoutMs = 3000;

// Reads one LF-terminated response line within the shared request deadline.
// Slow or fragmented header lines share startedAt and cannot extend the budget.
template <typename Client, typename ClockFn, typename WaitFn>
bool readResponseLine(Client& client, char* line, size_t capacity,
                      size_t& length, uint32_t startedAt, ClockFn nowMs,
                      WaitFn waitMs) {
  length = 0;
  if (line == nullptr || capacity == 0) return false;
  line[0] = '\0';
  while (static_cast<uint32_t>(nowMs() - startedAt) < kHttpRequestTimeoutMs) {
    const int value = client.read();
    if (value < 0) {
      if (!client.connected() && client.available() == 0) return false;
      waitMs(1);
      continue;
    }
    if (value == '\n') {
      if (length > 0 && line[length - 1] == '\r') --length;
      line[length] = '\0';
      return true;
    }
    if (length + 1 >= capacity) return false;
    line[length++] = static_cast<char>(value);
  }
  return false;
}

template <typename Client, typename ClockFn, typename WaitFn>
bool readResponseHeaders(Client& client, char* line, size_t capacity,
                         uint32_t startedAt, ClockFn nowMs, WaitFn waitMs) {
  size_t length = 0;
  if (!readResponseLine(client, line, capacity, length, startedAt, nowMs,
                        waitMs)) {
    return false;
  }
  const bool is200 =
      (strncmp(line, "HTTP/1.0 200", 12) == 0 &&
       (line[12] == '\0' || line[12] == ' ')) ||
      (strncmp(line, "HTTP/1.1 200", 12) == 0 &&
       (line[12] == '\0' || line[12] == ' '));
  if (!is200) return false;

  do {
    if (!readResponseLine(client, line, capacity, length, startedAt, nowMs,
                          waitMs)) {
      return false;
    }
  } while (length > 0);
  return true;
}

#if defined(ARDUINO) && defined(ESP8266)
#include <Arduino.h>

template <typename Client>
bool readResponseLine(Client& client, char* line, size_t capacity,
                      size_t& length, uint32_t startedAt) {
  return readResponseLine(
      client, line, capacity, length, startedAt,
      []() -> uint32_t { return millis(); },
      [](uint32_t ms) { delay(ms); });
}

template <typename Client>
bool readResponseHeaders(Client& client, char* line, size_t capacity,
                         uint32_t startedAt) {
  return readResponseHeaders(
      client, line, capacity, startedAt,
      []() -> uint32_t { return millis(); },
      [](uint32_t ms) { delay(ms); });
}
#endif

}  // namespace magpie
