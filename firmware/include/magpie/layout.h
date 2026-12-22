#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "model.h"

namespace magpie {
namespace layout {

// 240x240 instrument-panel geometry.
constexpr int16_t kWidth = 240;
constexpr int16_t kHeight = 240;
constexpr int16_t kMargin = 12;
constexpr int16_t kContentWidth = kWidth - 2 * kMargin;
constexpr int16_t kHeaderY = 12;
constexpr int16_t kTitleX = 22;
constexpr int16_t kRuleY = 38;
constexpr int16_t kRuleWidth = 24;
constexpr int16_t kRowTop = 48;
constexpr int16_t kRowPitch = 54;
constexpr int16_t kFooterY = 212;
constexpr int16_t kFooterTextY = 220;
constexpr int16_t kFooterHeight = 16;

constexpr uint8_t kAgentCapacity = 6;
constexpr uint8_t kProviderRows = 3;
constexpr uint8_t kProviderCapacity = 12;

// Semantic RGB565 palette: calm dark base with cyan hierarchy and amber/red alerts.
constexpr uint16_t kBackground = 0x0862;  // #080C10
constexpr uint16_t kInk = 0xEF7E;         // #E8ECF0
constexpr uint16_t kMuted = 0xA576;       // #A0ACB0
constexpr uint16_t kAccent = 0x46DD;      // #40D8E8
constexpr uint16_t kWarn = 0xFD64;        // #FFAE21
constexpr uint16_t kAlert = 0xFACB;       // #FF595A

struct Rect {
  int16_t x;
  int16_t y;
  int16_t width;
  int16_t height;

  bool inside() const {
    return x >= 0 && y >= 0 && width > 0 && height > 0 &&
           x + width <= kWidth && y + height <= kHeight;
  }
};

// Two columns of three: ranks 1-3 on the left, 4-6 on the right.
inline Rect agentCell(uint8_t index) {
  return Rect{static_cast<int16_t>(kMargin + (index / 3) * 114),
              static_cast<int16_t>(kRowTop + (index % 3) * kRowPitch), 102, 46};
}

inline Rect providerRow(uint8_t index) {
  return Rect{kMargin, static_cast<int16_t>(kRowTop + index * kRowPitch),
              kContentWidth, 46};
}

// Separator line sits immediately below its row, leaving an 8 px gap.
inline int16_t providerSeparatorY(uint8_t index) {
  return static_cast<int16_t>(kRowTop + index * kRowPitch + 46);
}

inline uint8_t nextProviderStart(uint8_t start, uint8_t count) {
  return start + kProviderRows < count ? static_cast<uint8_t>(start + kProviderRows)
                                       : 0;
}

inline uint8_t timedPage(uint32_t now, int8_t overridePage) {
  if (overridePage >= 0) return static_cast<uint8_t>(overridePage) % 5;
  return static_cast<uint8_t>((now / kPageIntervalMs) % 5);
}

// Parses "<uint64> calls" preserving full 64-bit range without overflow.
inline bool agentCalls(const char* text, uint64_t& calls) {
  if (text == nullptr || *text < '0' || *text > '9') return false;
  uint64_t value = 0;
  while (*text >= '0' && *text <= '9') {
    const uint8_t digit = static_cast<uint8_t>(*text++ - '0');
    if (value > (UINT64_MAX - digit) / 10) return false;
    value = value * 10 + digit;
  }
  if (strcmp(text, " calls") != 0) return false;
  calls = value;
  return true;
}

// Splits "Used X% / Left Y%" into (used, left) or "<amount> <UNIT> left" into ("", "<amount> <UNIT>").
inline bool providerSplit(const char* value, char* used, size_t usedCapacity,
                          char* left, size_t leftCapacity) {
  if (value == nullptr || used == nullptr || left == nullptr ||
      usedCapacity < 3 || leftCapacity == 0) {
    return false;
  }
  used[0] = '\0';
  left[0] = '\0';

  static constexpr char kUsedPrefix[] = "Used ";
  static constexpr char kLeftMarker[] = " / Left ";
  const size_t usedPrefixLen = sizeof(kUsedPrefix) - 1;
  const size_t leftMarkerLen = sizeof(kLeftMarker) - 1;

  if (strncmp(value, kUsedPrefix, usedPrefixLen) == 0) {
    const char* usedStart = value + usedPrefixLen;
    const char* scan = usedStart;
    while (*scan >= '0' && *scan <= '9') ++scan;
    if (scan == usedStart) return false;
    if (*scan == '.') {
      ++scan;
      const char* frac = scan;
      while (*scan >= '0' && *scan <= '9') ++scan;
      if (scan == frac) return false;
    }
    if (*scan != '%') return false;
    ++scan;
    if (strncmp(scan, kLeftMarker, leftMarkerLen) != 0) return false;
    const char* leftStart = scan + leftMarkerLen;
    const char* end = leftStart;
    while (*end >= '0' && *end <= '9') ++end;
    if (end == leftStart) return false;
    if (*end == '.') {
      ++end;
      const char* frac = end;
      while (*end >= '0' && *end <= '9') ++end;
      if (end == frac) return false;
    }
    if (*end != '%' || end[1] != '\0') return false;
    ++end;

    const size_t usedLen = static_cast<size_t>(scan - usedStart);
    const size_t leftLen = static_cast<size_t>(end - leftStart);
    if (usedLen + 1 > usedCapacity || leftLen + 1 > leftCapacity) return false;
    memcpy(used, usedStart, usedLen);
    used[usedLen] = '\0';
    memcpy(left, leftStart, leftLen);
    left[leftLen] = '\0';
    return true;
  }

  static constexpr char kTail[] = " left";
  const size_t tailLen = sizeof(kTail) - 1;
  const size_t totalLen = strlen(value);
  if (totalLen <= tailLen) return false;
  if (strcmp(value + totalLen - tailLen, kTail) != 0) return false;
  const size_t bodyLen = totalLen - tailLen;
  if (bodyLen + 1 > leftCapacity) return false;
  memcpy(left, value, bodyLen);
  left[bodyLen] = '\0';
  used[0] = '\0';
  return true;
}

// Parses a provider remaining percentage ("38.1%", "68%") into tenths of a percent.
// Returns 0xFFFF for non-percentage balances or malformed text.
inline uint16_t quotaTenths(const char* left) {
  if (left == nullptr || left[0] < '0' || left[0] > '9') return 0xFFFF;
  uint16_t whole = 0;
  const char* scan = left;
  for (uint8_t digits = 0; *scan >= '0' && *scan <= '9'; ++scan) {
    whole = static_cast<uint16_t>(whole * 10 + (*scan - '0'));
    if (++digits > 3) return 0xFFFF;
  }
  uint16_t tenths = 0;
  if (*scan == '.') {
    ++scan;
    if (*scan < '0' || *scan > '9') return 0xFFFF;
    tenths = static_cast<uint16_t>(*scan++ - '0');
  }
  if (*scan != '%' || scan[1] != '\0') return 0xFFFF;
  return static_cast<uint16_t>(whole * 10 + tenths);
}

inline uint16_t quotaLeftTenths(const char* left) { return quotaTenths(left); }

// Parses snapshot percentage quota ("50.0% left", "100% left") into tenths [0..1000].
inline bool quotaPercent(const char* text, uint16_t& tenths) {
  if (text == nullptr) return false;
  const char* cursor = text;
  uint16_t whole = 0;
  uint8_t digits = 0;
  while (*cursor >= '0' && *cursor <= '9') {
    if (++digits > 3) return false;
    whole = static_cast<uint16_t>(whole * 10 + (*cursor++ - '0'));
  }
  if (digits == 0 || whole > 100) return false;
  uint8_t firstDecimal = 0;
  bool fractionalNonzero = false;
  if (*cursor == '.') {
    ++cursor;
    if (*cursor < '0' || *cursor > '9') return false;
    firstDecimal = static_cast<uint8_t>(*cursor - '0');
    uint8_t decimals = 0;
    while (*cursor >= '0' && *cursor <= '9') {
      if (++decimals > 6) return false;
      fractionalNonzero = fractionalNonzero || (*cursor != '0');
      ++cursor;
    }
  }
  if (strcmp(cursor, "% left") != 0 || (whole == 100 && fractionalNonzero)) {
    return false;
  }
  tenths = static_cast<uint16_t>(whole * 10 + firstDecimal);
  return true;
}

// Parses typed balance quota ("12.34 USD left", "0.00 CREDITS left") into number + unit.
inline bool quotaBalance(const char* text, char* number, size_t numberCapacity,
                         char* unit, size_t unitCapacity) {
  if (text == nullptr || number == nullptr || numberCapacity == 0 ||
      unit == nullptr || unitCapacity == 0) {
    return false;
  }
  const char* start = text;
  const char* cursor = text;
  if (*cursor < '0' || *cursor > '9') return false;
  while (*cursor >= '0' && *cursor <= '9') ++cursor;
  if (*cursor == '.') {
    ++cursor;
    if (*cursor < '0' || *cursor > '9') return false;
    while (*cursor >= '0' && *cursor <= '9') ++cursor;
  }
  if (*cursor != ' ') return false;
  const char* unitStart = ++cursor;
  while (*cursor != '\0' && *cursor != ' ') ++cursor;
  const size_t unitLen = static_cast<size_t>(cursor - unitStart);
  if (unitLen >= unitCapacity) return false;
  if (strcmp(cursor, " left") != 0) return false;

  static const char* const kKnownUnits[] = {"USD", "CREDITS"};
  bool known = false;
  for (const char* allowed : kKnownUnits) {
    if (unitLen == strlen(allowed) && strncmp(unitStart, allowed, unitLen) == 0) {
      known = true;
      break;
    }
  }
  if (!known) return false;

  const size_t numberLen = static_cast<size_t>(unitStart - 1 - start);
  if (numberLen + 1 > numberCapacity) return false;
  memcpy(number, start, numberLen);
  number[numberLen] = '\0';
  memcpy(unit, unitStart, unitLen);
  unit[unitLen] = '\0';
  return true;
}

// Returns true when a parsed numeric string carries no non-zero digit.
inline bool zeroAmount(const char* number) {
  if (number == nullptr) return false;
  for (; *number != '\0'; ++number) {
    if (*number >= '1' && *number <= '9') return false;
  }
  return true;
}

inline uint16_t stateColor(State state) {
  switch (state) {
    case State::Live:    return kAccent;
    case State::Stale:   return kWarn;
    case State::Offline: return kAlert;
    case State::Waiting: break;
  }
  return kMuted;
}

inline uint16_t quotaColorTenths(uint16_t tenths, uint16_t healthy) {
  if (tenths < 50) return kAlert;
  if (tenths < 200) return kWarn;
  return healthy;
}

inline uint16_t leftColor(const char* left) {
  const uint16_t tenths = quotaTenths(left);
  if (tenths == 0xFFFF) return kInk;
  return quotaColorTenths(tenths, kInk);
}

struct TokenTotal {
  uint64_t value;
  bool overflow;
};

inline TokenTotal tokenTotal(const Snapshot& data) {
  TokenTotal total{0, false};
  const uint64_t parts[] = {data.input, data.output, data.cache, data.reason};
  for (uint64_t part : parts) {
    if (UINT64_MAX - total.value < part) {
      total.value = UINT64_MAX;
      total.overflow = true;
    } else if (!total.overflow) {
      total.value += part;
    }
  }
  return total;
}

// Formats an integer with Chinese magnitude units (万=1e4, 亿=1e8, 万亿=1e12).
inline bool compactNumber(uint64_t value, char* number, size_t capacity,
                          const char*& unit) {
  if (number == nullptr || capacity == 0) return false;
  static const char* const kUnits[] = {"", "万", "亿", "万亿"};
  uint64_t divisor = 1;
  uint8_t step = 0;
  while (step < 3 && value / divisor >= 10000) {
    divisor *= 10000;
    ++step;
  }
  unit = kUnits[step];
  const uint64_t whole = value / divisor;
  const int written =
      (step > 0 && whole < 10)
          ? snprintf(number, capacity, "%llu.%u",
                     static_cast<unsigned long long>(whole),
                     static_cast<unsigned>((value % divisor) / (divisor / 10)))
          : snprintf(number, capacity, "%llu",
                     static_cast<unsigned long long>(whole));
  return written >= 0 && static_cast<size_t>(written) < capacity;
}

inline bool compactTokenTotal(const Snapshot& data, char* number,
                              size_t capacity, const char*& unit) {
  const TokenTotal total = tokenTotal(data);
  if (!total.overflow) return compactNumber(total.value, number, capacity, unit);
  if (number == nullptr || capacity == 0) return false;
  constexpr uint64_t kDivisor = 1000000000000ULL;
  const uint64_t parts[] = {data.input, data.output, data.cache, data.reason};
  uint64_t whole = 0;
  uint64_t remainder = 0;
  for (uint64_t part : parts) {
    whole += part / kDivisor;
    remainder += part % kDivisor;
  }
  whole += remainder / kDivisor;
  unit = "万亿";
  const int written =
      snprintf(number, capacity, "%llu", static_cast<unsigned long long>(whole));
  return written >= 0 && static_cast<size_t>(written) < capacity;
}

inline uint16_t successTenths(const Snapshot& data) {
  if (data.calls == 0 || data.errors > data.calls) return 0;
  const double ratio = static_cast<double>(data.calls - data.errors) /
                       static_cast<double>(data.calls);
  const double scaled = ratio * 1000.0;
  return scaled >= 1000.0 ? 1000 : static_cast<uint16_t>(scaled + 0.0000001);
}

inline bool cacheHitTenths(const Snapshot& data, uint16_t& tenths) {
  const double base =
      static_cast<double>(data.input) + static_cast<double>(data.cache);
  if (base <= 0.0) return false;
  const double scaled = static_cast<double>(data.cache) / base * 1000.0 + 0.5;
  tenths = scaled >= 1000.0 ? 1000 : static_cast<uint16_t>(scaled);
  return true;
}

inline void formatPercent(uint16_t tenths, char* output, size_t capacity) {
  if (output == nullptr || capacity == 0) return;
  if (tenths % 10 == 0) {
    snprintf(output, capacity, "%u", static_cast<unsigned>(tenths / 10));
  } else {
    snprintf(output, capacity, "%u.%u", static_cast<unsigned>(tenths / 10),
             static_cast<unsigned>(tenths % 10));
  }
}

inline void formatTtft(uint32_t ttftMs, char* output, size_t capacity) {
  if (output == nullptr || capacity == 0) return;
  if (ttftMs < 1000) {
    snprintf(output, capacity, "%lums", static_cast<unsigned long>(ttftMs));
  } else {
    snprintf(output, capacity, "%lu.%lus",
             static_cast<unsigned long>(ttftMs / 1000),
             static_cast<unsigned long>((ttftMs % 1000) / 100));
  }
}

inline void formatCost(uint64_t costMicros, char* output, size_t capacity) {
  if (output == nullptr || capacity == 0) return;
  snprintf(output, capacity, "%llu.%02u",
           static_cast<unsigned long long>(costMicros / 1000000ULL),
           static_cast<unsigned>((costMicros % 1000000ULL) / 10000ULL));
}

inline void formatSpeed(uint32_t speedTenths, char* output, size_t capacity) {
  if (output == nullptr || capacity == 0) return;
  snprintf(output, capacity, "%lu.%lu",
           static_cast<unsigned long>(speedTenths / 10),
           static_cast<unsigned long>(speedTenths % 10));
}

inline void formatAge(uint32_t seconds, char* output, size_t capacity) {
  if (output == nullptr || capacity == 0) return;
  if (seconds < 60) {
    snprintf(output, capacity, "%lus", static_cast<unsigned long>(seconds));
  } else if (seconds < 3600) {
    snprintf(output, capacity, "%lum", static_cast<unsigned long>(seconds / 60));
  } else if (seconds < 86400) {
    snprintf(output, capacity, "%luh", static_cast<unsigned long>(seconds / 3600));
  } else {
    snprintf(output, capacity, "%lud", static_cast<unsigned long>(seconds / 86400));
  }
}

// Truncates UTF-8 text on codepoint boundaries with trailing "~" to fit maxWidth.
template <typename Measure>
inline void fitText(const char* source, char* output, size_t capacity,
                    int16_t maxWidth, Measure measure) {
  if (output == nullptr || capacity == 0) return;
  output[0] = '\0';
  if (source == nullptr || maxWidth <= 0) return;

  size_t length = 0;
  while (source[length] != '\0' && length + 1 < capacity) ++length;
  memcpy(output, source, length);
  output[length] = '\0';
  if (source[length] == '\0' && measure(output) <= maxWidth) return;

  while (length > 0) {
    --length;
    while (length > 0 &&
           (static_cast<unsigned char>(source[length]) & 0xC0) == 0x80) {
      --length;
    }
    if (length == 0) break;
    if (length + 2 > capacity) continue;
    output[length] = '~';
    output[length + 1] = '\0';
    if (measure(output) <= maxWidth) return;
  }
  output[0] = '\0';
}

// Wi-Fi signal bar tiers from RSSI in dBm.
inline uint8_t signalBars(int rssi) {
  if (rssi > -50) return 4;
  if (rssi > -70) return 3;
  if (rssi > -80) return 2;
  if (rssi > -95) return 1;
  return 0;
}

}  // namespace layout

namespace tft = layout;

}  // namespace magpie
