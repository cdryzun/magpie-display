#pragma once

#include <ArduinoJson.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static_assert(ARDUINOJSON_USE_LONG_LONG == 1,
              "Magpie snapshots require ArduinoJson 64-bit integers");

namespace magpie {

constexpr size_t kMaxFrameBytes = 768;  // Includes the terminating LF.
constexpr size_t kReadBudget = 128;

struct Snapshot {
  uint64_t calls = 0;
  uint64_t errors = 0;
  uint64_t input = 0;
  uint64_t output = 0;
  uint64_t cache = 0;
  uint64_t reason = 0;
  uint32_t seq = 0;
  uint32_t age = 0;
  uint32_t ttft = 0;
  uint64_t costMicros = 0;
  uint64_t retries = 0;
  uint64_t sessions = 0;
  uint64_t unpriced = 0;
  uint32_t speedTenths = 0;
  uint64_t timed = 0;
  bool details = false;
  char quota[41] = {};
  char scope[33] = {};
  bool ok = false;
};

enum class ParseResult : uint8_t { None, Valid, Invalid, Oversized };

inline bool isSpace(char value) {
  return value == ' ' || value == '\t' || value == '\r';
}

// Strict validator for a single flat JSON object wire frame.
// ArduinoJson accepts relaxed JSON and trailing tokens, so wire frames are
// screened here before deserialization: exactly 13 (v1) or 19 (v3) flat
// key-value pairs with non-negative integers, booleans, or printable ASCII strings.
class WireSyntax {
 public:
  WireSyntax(const char* data, size_t size) : data_(data), size_(size) {}

  bool valid() {
    if (data_ == nullptr) return false;
    spaces();
    if (!take('{')) return false;
    size_t members = 0;
    do {
      spaces();
      if (!quoted()) return false;
      spaces();
      if (!take(':')) return false;
      spaces();
      if (position_ >= size_) return false;
      if (data_[position_] == '"') {
        if (!quoted()) return false;
      } else if (data_[position_] == 't') {
        if (!literal("true", 4)) return false;
      } else if (data_[position_] == 'f') {
        if (!literal("false", 5)) return false;
      } else if (!integer()) {
        return false;
      }
      if (++members > 19) return false;
      spaces();
      if (take('}')) {
        spaces();
        return (members == 13 || members == 19) && position_ == size_;
      }
    } while (take(','));
    return false;
  }

 private:
  void spaces() {
    while (position_ < size_ && isSpace(data_[position_])) ++position_;
  }

  bool take(char expected) {
    if (position_ >= size_ || data_[position_] != expected) return false;
    ++position_;
    return true;
  }

  bool literal(const char* text, size_t length) {
    if (size_ - position_ < length ||
        memcmp(data_ + position_, text, length) != 0) {
      return false;
    }
    position_ += length;
    return true;
  }

  bool integer() {
    if (position_ >= size_ || data_[position_] < '0' || data_[position_] > '9') {
      return false;
    }
    if (take('0')) return true;
    while (position_ < size_ && data_[position_] >= '0' &&
           data_[position_] <= '9') {
      ++position_;
    }
    return true;
  }

  bool quoted() {
    if (!take('"')) return false;
    while (position_ < size_) {
      const unsigned char ch = static_cast<unsigned char>(data_[position_++]);
      if (ch == '"') return true;
      if (ch < 32 || ch > 126) return false;
      if (ch != '\\') continue;
      if (position_ >= size_) return false;
      const char esc = data_[position_++];
      if (esc == 'u') {
        for (uint8_t digit = 0; digit < 4; ++digit) {
          if (position_ >= size_) return false;
          const char hex = data_[position_++];
          const bool isHex = (hex >= '0' && hex <= '9') ||
                             (hex >= 'a' && hex <= 'f') ||
                             (hex >= 'A' && hex <= 'F');
          if (!isHex) return false;
        }
      } else if (esc == '\0' || strchr("\"\\/bfnrt", esc) == nullptr) {
        return false;
      }
    }
    return false;
  }

  const char* data_;
  size_t size_;
  size_t position_ = 0;
};

template <size_t Capacity>
inline bool copyAscii(JsonVariantConst value, char (&target)[Capacity]) {
  if (!value.is<const char*>()) return false;
  const JsonString text = value.as<JsonString>();
  if (text.size() >= Capacity) return false;
  for (size_t index = 0; index < text.size(); ++index) {
    const unsigned char ch = static_cast<unsigned char>(text.c_str()[index]);
    if (ch < 32 || ch > 126) return false;
  }
  memcpy(target, text.c_str(), text.size());
  target[text.size()] = '\0';
  return true;
}

// Parses one wire frame (excluding terminating LF). Output is untouched on error.
inline ParseResult parseSnapshot(const char* data, size_t size, Snapshot& output) {
  if (size >= kMaxFrameBytes) return ParseResult::Oversized;
  if (data == nullptr || !WireSyntax(data, size).valid()) {
    return ParseResult::Invalid;
  }

  DynamicJsonDocument doc(1536);
  if (deserializeJson(doc, data, size, DeserializationOption::NestingLimit(1)) ||
      !doc.is<JsonObject>()) {
    return ParseResult::Invalid;
  }

  const JsonObjectConst obj = doc.as<JsonObjectConst>();
  if (!obj["v"].is<uint32_t>()) return ParseResult::Invalid;
  const uint32_t version = obj["v"].as<uint32_t>();
  const bool hasDetails = (version == 3);
  if (version != 1 && !hasDetails) return ParseResult::Invalid;
  if (doc.size() != (hasDetails ? 19u : 13u)) return ParseResult::Invalid;

  if (!obj["seq"].is<uint32_t>() || !obj["age"].is<uint32_t>() ||
      !obj["ok"].is<bool>() || !obj["ttft"].is<uint32_t>() ||
      !obj["calls"].is<uint64_t>() || !obj["errors"].is<uint64_t>() ||
      !obj["input"].is<uint64_t>() || !obj["output"].is<uint64_t>() ||
      !obj["cache"].is<uint64_t>() || !obj["reason"].is<uint64_t>()) {
    return ParseResult::Invalid;
  }

  Snapshot candidate;
  if (hasDetails) {
    if (!obj["cost_usd_micros"].is<uint64_t>() ||
        !obj["retries"].is<uint64_t>() || !obj["sessions"].is<uint64_t>() ||
        !obj["unpriced"].is<uint64_t>() ||
        !obj["speed_tenths"].is<uint32_t>() || !obj["timed"].is<uint64_t>()) {
      return ParseResult::Invalid;
    }
    candidate.costMicros = obj["cost_usd_micros"].as<uint64_t>();
    candidate.retries = obj["retries"].as<uint64_t>();
    candidate.sessions = obj["sessions"].as<uint64_t>();
    candidate.unpriced = obj["unpriced"].as<uint64_t>();
    candidate.speedTenths = obj["speed_tenths"].as<uint32_t>();
    candidate.timed = obj["timed"].as<uint64_t>();
    candidate.details = true;
  }

  if (!copyAscii(obj["quota"], candidate.quota) ||
      !copyAscii(obj["scope"], candidate.scope)) {
    return ParseResult::Invalid;
  }

  candidate.seq = obj["seq"].as<uint32_t>();
  candidate.age = obj["age"].as<uint32_t>();
  candidate.ok = obj["ok"].as<bool>();
  candidate.calls = obj["calls"].as<uint64_t>();
  candidate.errors = obj["errors"].as<uint64_t>();
  candidate.input = obj["input"].as<uint64_t>();
  candidate.output = obj["output"].as<uint64_t>();
  candidate.cache = obj["cache"].as<uint64_t>();
  candidate.reason = obj["reason"].as<uint64_t>();
  candidate.ttft = obj["ttft"].as<uint32_t>();

  if (candidate.errors > candidate.calls) return ParseResult::Invalid;

  output = candidate;
  return ParseResult::Valid;
}

class LineParser {
 public:
  ParseResult feed(char ch, Snapshot& output) {
    if (ch == '\n') {
      const bool oversized = discarding_;
      discarding_ = false;
      const size_t length = length_;
      length_ = 0;
      return oversized ? ParseResult::Oversized
                       : parseSnapshot(buffer_, length, output);
    }
    if (discarding_) return ParseResult::None;
    if (length_ == sizeof(buffer_)) {
      discarding_ = true;
      length_ = 0;
    } else {
      buffer_[length_++] = ch;
    }
    return ParseResult::None;
  }

 private:
  char buffer_[kMaxFrameBytes - 1] = {};
  uint16_t length_ = 0;
  bool discarding_ = false;
};

}  // namespace magpie
