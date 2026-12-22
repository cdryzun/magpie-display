#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "protocol.h"

namespace magpie {

constexpr uint32_t kPageIntervalMs = 8000;
constexpr uint32_t kOfflineIntervalMs = 45000;
constexpr uint32_t kStaleAgeSeconds = 60;

enum class ApplyResult : uint8_t { Updated, Heartbeat, OutOfOrder };
enum class State : uint8_t { Waiting, Live, Stale, Offline };
enum class Page : uint8_t { Overview, Tokens, Quota, Agents, Providers };

class Model {
 public:
  void tick(uint32_t now) {
    const uint32_t elapsed = now - lastTick_;
    lastTick_ = now;
    if (!hasData_) return;
    const uint64_t totalMs = static_cast<uint64_t>(fractionMs_) + elapsed;
    const uint64_t nextAge = static_cast<uint64_t>(ageSeconds_) + totalMs / 1000;
    ageSeconds_ = nextAge > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(nextAge);
    fractionMs_ = static_cast<uint16_t>(totalMs % 1000);
  }

  ApplyResult accept(const Snapshot& incoming, uint32_t now) {
    tick(now);
    const bool duplicate = seenFrame_ && incoming.seq == seq_;
    const uint32_t distance = incoming.seq - seq_;
    // A restarted adapter resumes at seq 0 or 1; other backwards jumps are
    // rejected unless the previous stream has already timed out offline.
    if (seenFrame_ && !duplicate && distance > UINT32_MAX / 2 &&
        incoming.seq > 1 && now - lastFrame_ < kOfflineIntervalMs) {
      return ApplyResult::OutOfOrder;
    }

    seenFrame_ = true;
    lastFrame_ = now;
    seq_ = incoming.seq;

    if (!incoming.ok) sourceOk_ = false;
    if (duplicate || !incoming.ok) {
      if (hasData_ && incoming.age > ageSeconds_) {
        ageSeconds_ = incoming.age;
        fractionMs_ = 0;
      }
      return ApplyResult::Heartbeat;
    }

    snapshot_ = incoming;
    if (!hasData_ || incoming.age != ageSeconds_) fractionMs_ = 0;
    ageSeconds_ = incoming.age;
    hasData_ = true;
    sourceOk_ = true;
    return ApplyResult::Updated;
  }

  bool hasData() const { return hasData_; }
  uint32_t sequence() const { return seq_; }
  uint32_t ageSeconds() const { return ageSeconds_; }
  const Snapshot& snapshot() const { return snapshot_; }

  State state(uint32_t now) const {
    if (!seenFrame_) return State::Waiting;
    if (!hasData_ || !sourceOk_ || now - lastFrame_ >= kOfflineIntervalMs) {
      return State::Offline;
    }
    return ageSeconds_ >= kStaleAgeSeconds ? State::Stale : State::Live;
  }

 private:
  Snapshot snapshot_;
  uint32_t seq_ = 0;
  uint32_t lastFrame_ = 0;
  uint32_t lastTick_ = 0;
  uint32_t ageSeconds_ = 0;
  uint16_t fractionMs_ = 0;
  bool seenFrame_ = false;
  bool hasData_ = false;
  bool sourceOk_ = false;
};

class PageSchedule {
 public:
  void setVisible(bool visible, uint32_t now) {
    if (visible_ == visible) return;
    visible_ = visible;
    startedAt_ = now;
  }

  // Advances across pages respecting each page's dwell duration. The final
  // page (Providers) may hold longer so every batch displays within one visit.
  bool poll(uint32_t now, uint8_t pageCount = 3,
            uint32_t lastPageDwellMs = kPageIntervalMs) {
    if (!visible_ || pageCount < 3 || pageCount > 5) return false;
    const Page previous = page_;
    for (uint8_t guard = 0; guard <= pageCount; ++guard) {
      page_ = static_cast<Page>(static_cast<uint8_t>(page_) % pageCount);
      const uint32_t dwell = (static_cast<uint8_t>(page_) == pageCount - 1)
                                 ? lastPageDwellMs
                                 : kPageIntervalMs;
      if (now - startedAt_ < dwell) break;
      startedAt_ += dwell;
      page_ = static_cast<Page>((static_cast<uint8_t>(page_) + 1) % pageCount);
    }
    return page_ != previous;
  }

  bool visible() const { return visible_; }
  Page page() const { return page_; }

 private:
  uint32_t startedAt_ = 0;
  Page page_ = Page::Overview;
  bool visible_ = false;
};

inline const char* stateName(State state) {
  switch (state) {
    case State::Live:    return "LIVE";
    case State::Stale:   return "STALE";
    case State::Offline: return "OFFLINE";
    case State::Waiting: break;
  }
  return "WAITING";
}

// Integer-only abbreviation (K/M/B) preserving full 64-bit precision.
inline bool formatCount(uint64_t value, char* output, size_t capacity) {
  if (output == nullptr || capacity == 0) return false;
  uint64_t divisor = 1;
  const char* suffix = "";
  if (value >= 1000000000ULL) {
    divisor = 1000000000ULL;
    suffix = "B";
  } else if (value >= 1000000ULL) {
    divisor = 1000000ULL;
    suffix = "M";
  } else if (value >= 1000ULL) {
    divisor = 1000ULL;
    suffix = "K";
  }
  const uint64_t whole = value / divisor;
  const int written =
      (divisor > 1 && whole < 100)
          ? snprintf(output, capacity, "%llu.%u%s",
                     static_cast<unsigned long long>(whole),
                     static_cast<unsigned>((value % divisor) / (divisor / 10)),
                     suffix)
          : snprintf(output, capacity, "%llu%s",
                     static_cast<unsigned long long>(whole), suffix);
  return written >= 0 && static_cast<size_t>(written) < capacity;
}

}  // namespace magpie
