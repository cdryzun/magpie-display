#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "glyphs.h"
#include "layout.h"

#if defined(ARDUINO)
#if !defined(MAGPIE_TFT_ESPI_PROVIDED)
#include <TFT_eSPI.h>
#endif

namespace magpie {

class TftDisplay {
 public:
  explicit TftDisplay(TFT_eSPI& tft) : tft_(tft) {}

  void begin() {
    if (begun_) return;
    begun_ = true;
    tft_.setSwapBytes(true);
    tft_.setTextSize(1);
    tft_.setTextPadding(0);
    schedule_.setVisible(hasData(), lastNow_);
    render(lastNow_);
  }

  void setSignal(bool connected, uint8_t bars) {
    if (signalKnown_ && signalConnected_ == connected && signalBars_ == bars) {
      return;
    }
    signalKnown_ = true;
    signalConnected_ = connected;
    signalBars_ = bars;
    if (begun_) drawSignal();
  }

  void setPageOverride(int8_t page) {
    if (page < -1 || page > 4 || pageOverride_ == page) return;
    pageOverride_ = page;
    dirty_ = true;
  }

  void requestRedraw() {
    dirty_ = true;
    forceFull_ = true;
  }

  ApplyResult applySnapshot(const Snapshot& snapshot, uint32_t now) {
    lastNow_ = now;
    const bool hadData = hasData();
    const State previousState = model_.state(now);
    const ApplyResult result = model_.accept(snapshot, now);

    if (!hadData && hasData()) {
      schedule_.setVisible(true, now);
      dirty_ = true;
    }

    const Page current = page(now);
    if (result == ApplyResult::Updated && current != Page::Agents &&
        current != Page::Providers) {
      const bool changed = (current == Page::Quota)
                               ? !sameQuota(snapshot, renderedSnapshot_)
                               : !sameCounters(snapshot, renderedSnapshot_);
      if (changed) dirty_ = true;
    }

    if (previousState != model_.state(now)) dirty_ = true;
    poll(now);
    return result;
  }

  bool applyDetails(const char* data, size_t length) {
    if (data == nullptr || length == 0) return false;
    DynamicJsonDocument doc(6144);
    if (deserializeJson(doc, data, length) || !doc["agents"].is<JsonArray>() ||
        !doc["providers"].is<JsonArray>()) {
      return false;
    }

    // Settle elapsed dwell under the previous page count before updating it.
    schedule_.poll(lastNow_, pageCount(), providerDwellMs());

    agentCount_ =
        loadRows(doc["agents"].as<JsonArrayConst>(), agents_, layout::kAgentCapacity);
    providerCount_ = loadProviders(doc["providers"].as<JsonArrayConst>());

    if (providerCount_ > 0) {
      providerStart_ = static_cast<uint8_t>(
          providerStart_ - (providerStart_ % layout::kProviderRows));
      if (providerStart_ >= providerCount_) providerStart_ = 0;
    } else {
      providerStart_ = 0;
    }

    detailsReady_ = (agentCount_ > 0 || providerCount_ > 0);

    const uint32_t nextAgentsDigest = rowDigest(agents_, agentCount_);
    const uint32_t nextProvidersDigest = rowDigest(providers_, providerCount_);
    bool activeChanged = false;
    switch (page(lastNow_)) {
      case Page::Agents:
        activeChanged = (nextAgentsDigest != agentsDigest_);
        break;
      case Page::Providers:
        activeChanged = (nextProvidersDigest != providersDigest_);
        break;
      case Page::Overview:
      case Page::Tokens:
      case Page::Quota:
        break;
    }
    agentsDigest_ = nextAgentsDigest;
    providersDigest_ = nextProvidersDigest;
    if (activeChanged) dirty_ = true;
    return true;
  }

  void poll(uint32_t now) {
    lastNow_ = now;
    model_.tick(now);
    if (!begun_) return;

    schedule_.poll(now, pageCount(), providerDwellMs());
    if (page(now) == Page::Providers) advanceProviderBatch(now);

    const Page current = page(now);
    const State currentState = model_.state(now);
    const bool navigated = (renderedPage_ != current) ||
                           (renderedState_ != currentState) ||
                           (renderedHasData_ != hasData());
    if (navigated) dirty_ = true;

    if (dirty_ && (navigated || forceFull_)) {
      render(now);
    } else if (dirty_ &&
               (batchDirty_ || now - lastRepaintAt_ >= kMinValueRepaintMs)) {
      refreshValues(now);
    } else if (now - lastFooterAt_ >= 1000) {
      renderAge(now);
    }

    const uint8_t shownTotal = displayedPageTotal(current);
    if (shownTotal != renderedPageTotal_) {
      renderPageIndex(current, shownTotal);
    }
  }

  const Model& model() const { return model_; }
  bool hasData() const { return model_.hasData(); }
  uint32_t sequence() const { return model_.sequence(); }
  uint32_t ageSeconds() const { return model_.ageSeconds(); }

  Page page(uint32_t) const {
    return pageOverride_ < 0 ? schedule_.page()
                             : static_cast<Page>(pageOverride_);
  }

  State state(uint32_t now) const { return model_.state(now); }
  const char* status(uint32_t now) const { return stateName(state(now)); }

  uint8_t providerStart() const { return providerStart_; }
  uint8_t providerCount() const { return providerCount_; }
  uint8_t agentCount() const { return agentCount_; }

  uint8_t pageCount() const {
    if (!detailsReady_) return 3;
    return providerCount_ > 0 ? 5 : 4;
  }

  uint32_t providerDwellMs() const {
    if (providerCount_ == 0) return kPageIntervalMs;
    const uint32_t batches =
        (static_cast<uint32_t>(providerCount_) + layout::kProviderRows - 1) /
        layout::kProviderRows;
    const uint32_t dwell = batches * kProviderBatchMs;
    return dwell > kPageIntervalMs ? dwell : kPageIntervalMs;
  }

 private:
  struct DetailRow {
    char name[49] = {};
    char value[49] = {};
  };

  static constexpr uint32_t kMinValueRepaintMs = 5000;
  static constexpr uint32_t kProviderBatchMs = 4000;

  static uint8_t loadRows(JsonArrayConst source, DetailRow* target,
                          uint8_t capacity) {
    uint8_t count = 0;
    for (JsonObjectConst item : source) {
      if (count == capacity) break;
      DetailRow row;
      if (!copyAscii(item["name"], row.name) ||
          !copyAscii(item["value"], row.value)) {
        continue;
      }
      target[count++] = row;
    }
    return count;
  }

  uint8_t loadProviders(JsonArrayConst source) {
    uint8_t count = 0;
    for (JsonObjectConst item : source) {
      if (count == layout::kProviderCapacity) break;
      DetailRow row;
      if (!copyAscii(item["name"], row.name) ||
          !copyAscii(item["value"], row.value)) {
        continue;
      }
      char used[24];
      char left[24];
      if (!layout::providerSplit(row.value, used, sizeof(used), left,
                                 sizeof(left))) {
        continue;
      }
      providers_[count++] = row;
    }
    return count;
  }

  static uint32_t rowDigest(const DetailRow* rows, uint8_t count) {
    uint32_t hash = 2166136261u;
    for (uint8_t index = 0; index < count; ++index) {
      for (const char* field : {rows[index].name, rows[index].value}) {
        for (; *field != '\0'; ++field) {
          hash ^= static_cast<uint8_t>(*field);
          hash *= 16777619u;
        }
        hash ^= 0xFFu;
        hash *= 16777619u;
      }
    }
    return hash;
  }

  static bool sameCounters(const Snapshot& a, const Snapshot& b) {
    return a.calls == b.calls && a.errors == b.errors && a.input == b.input &&
           a.output == b.output && a.cache == b.cache && a.reason == b.reason &&
           a.costMicros == b.costMicros && a.retries == b.retries &&
           a.sessions == b.sessions && a.unpriced == b.unpriced &&
           a.speedTenths == b.speedTenths && a.details == b.details &&
           a.timed == b.timed && a.ttft == b.ttft;
  }

  static bool sameQuota(const Snapshot& a, const Snapshot& b) {
    return strcmp(a.scope, b.scope) == 0 && strcmp(a.quota, b.quota) == 0;
  }

  static const char* pageTitle(Page p) {
    switch (p) {
      case Page::Tokens:    return "用量统计";
      case Page::Quota:     return "剩余额度";
      case Page::Agents:    return "代理排行";
      case Page::Providers: return "提供商额度";
      case Page::Overview:  break;
    }
    return "今日概览";
  }

  static const char* stateLabel(State s) {
    switch (s) {
      case State::Live:    return "在线";
      case State::Stale:   return "过期";
      case State::Offline: return "离线";
      case State::Waiting: break;
    }
    return "等待";
  }

  uint8_t displayedPageTotal(Page current) const {
    const uint8_t oneBased = static_cast<uint8_t>(current) + 1;
    const uint8_t total = pageCount();
    return oneBased > total ? 5 : total;
  }

  void advanceProviderBatch(uint32_t now) {
    if (providerCount_ <= layout::kProviderRows) return;
    if (now - lastBatchAt_ < kProviderBatchMs) return;
    providerStart_ = layout::nextProviderStart(providerStart_, providerCount_);
    lastBatchAt_ = now;
    dirty_ = true;
    batchDirty_ = true;
  }

  void header(Page current, State s) {
    tft_.fillRect(layout::kMargin, layout::kHeaderY, 3, 16, layout::kAccent);
    chinese(pageTitle(current), layout::kTitleX, layout::kHeaderY, layout::kInk);
    chinese(stateLabel(s), 196, layout::kHeaderY, layout::stateColor(s));
    tft_.fillRect(layout::kMargin, layout::kRuleY, layout::kRuleWidth, 2,
                  layout::kAccent);
  }

  void divider(int16_t y) {
    tft_.fillRect(layout::kMargin, y, layout::kContentWidth, 2, layout::kMuted);
  }

  void ascii(const char* text, int16_t x, int16_t y, uint8_t font = 2,
             uint16_t color = layout::kInk, uint8_t datum = TL_DATUM) {
    tft_.setTextDatum(datum);
    tft_.setTextColor(color, layout::kBackground);
    tft_.drawString(text, x, y, font);
  }

  void chinese(const char* text, int16_t x, int16_t y,
               uint16_t color = layout::kInk) {
    glyphs::drawChinese(tft_, text, x, y, color, layout::kBackground);
  }

  int16_t textWidth(const char* text) {
    int16_t width = 0;
    for (size_t index = 0; text[index] != '\0';) {
      const unsigned char lead = static_cast<unsigned char>(text[index]);
      if (lead >= 0xE0 && text[index + 1] != '\0' && text[index + 2] != '\0') {
        width += glyphs::kBodyDim;
        index += 3;
      } else {
        char ch[2] = {text[index++], '\0'};
        width += static_cast<int16_t>(tft_.textWidth(ch, 2));
      }
    }
    return width;
  }

  static bool isWideText(const char* text) {
    return text != nullptr && static_cast<unsigned char>(text[0]) >= 0xE0;
  }

  int16_t unitWidth(const char* unit) {
    if (unit == nullptr || unit[0] == '\0') return 0;
    return isWideText(unit) ? glyphs::chineseTextWidth(unit)
                            : static_cast<int16_t>(tft_.textWidth(unit, 2));
  }

  void fitted(const char* text, int16_t x, int16_t y, int16_t maxWidth,
              uint16_t color = layout::kInk) {
    char bounded[49];
    layout::fitText(text, bounded, sizeof(bounded), maxWidth,
                    [this](const char* s) { return textWidth(s); });
    if (bounded[0] == '\0') return;
    glyphs::drawChinese(tft_, bounded, x, y, color, layout::kBackground);
  }

  void valueRight(const char* value, int16_t right, int16_t y, int16_t width,
                  uint16_t color = layout::kInk) {
    if (value == nullptr || value[0] == '\0') {
      ascii("--", right, y, 2, layout::kMuted, TR_DATUM);
      return;
    }
    char bounded[32];
    layout::fitText(value, bounded, sizeof(bounded), width,
                    [this](const char* s) { return textWidth(s); });
    if (bounded[0] == '\0') return;
    glyphs::drawChinese(tft_, bounded,
                        static_cast<int16_t>(right - textWidth(bounded)), y,
                        color, layout::kBackground);
  }

  void hero(const char* number, const char* unit, int16_t x, int16_t y,
            int16_t maxRight, bool known, uint16_t color = layout::kAccent) {
    if (!known || number == nullptr || number[0] == '\0') {
      const int16_t w = static_cast<int16_t>(tft_.textWidth("--", 4));
      ascii("--", static_cast<int16_t>((x + maxRight - w) / 2),
            static_cast<int16_t>(y + 11), 4, layout::kMuted);
      return;
    }

    uint8_t font = 6;
    int16_t numWidth = static_cast<int16_t>(tft_.textWidth(number, 6));
    int16_t sufWidth = unitWidth(unit);
    bool showUnit = true;
    if (numWidth + sufWidth > maxRight - x) {
      font = 4;
      numWidth = static_cast<int16_t>(tft_.textWidth(number, 4));
      if (numWidth + sufWidth > maxRight - x) {
        sufWidth = 0;
        showUnit = false;
      }
    }

    int16_t origin = static_cast<int16_t>((x + maxRight - numWidth - sufWidth) / 2);
    if (origin < x) origin = x;
    ascii(number, origin, y, font, color);
    if (showUnit && sufWidth > 0) {
      const int16_t unitY = static_cast<int16_t>(y + (font == 6 ? 32 : 10));
      if (isWideText(unit)) {
        chinese(unit, static_cast<int16_t>(origin + numWidth), unitY, color);
      } else {
        ascii(unit, static_cast<int16_t>(origin + numWidth), unitY, 2, color);
      }
    }
  }

  void clearCell(int16_t right, int16_t y, int16_t width) {
    tft_.fillRect(static_cast<int16_t>(right - width), y, width, 16,
                  layout::kBackground);
  }

  void clearContent() {
    tft_.fillRect(layout::kMargin, 44, layout::kContentWidth, 164,
                  layout::kBackground);
  }

  void overviewStatic() {
    chinese("调用", 12, 48, layout::kMuted);
    divider(122);
    chinese("错误", 12, 132, layout::kMuted);
    chinese("成功率", 128, 132, layout::kMuted);
    ascii("TTFT", 12, 158, 2, layout::kMuted);
    ascii("RETRY", 12, 184, 2, layout::kMuted);
    ascii("SESS", 128, 184, 2, layout::kMuted);
  }

  void overviewValues(const Snapshot& data) {
    const bool known = hasData();
    tft_.fillRect(12, 64, 216, 54, layout::kBackground);
    char number[24] = {};
    const char* unit = "";
    if (known && layout::compactNumber(data.calls, number, sizeof(number), unit)) {
      char suffix[16];
      snprintf(suffix, sizeof(suffix), "%s次", unit);
      hero(number, suffix, 12, 68, 228, true);
    } else {
      hero("", "", 12, 68, 228, false);
    }

    char value[24];
    if (known) {
      snprintf(value, sizeof(value), "%llu",
               static_cast<unsigned long long>(data.errors));
    } else {
      value[0] = '\0';
    }
    clearCell(116, 132, 64);
    valueRight(value, 116, 132, 64);

    if (known && data.calls > 0) {
      char pct[12];
      layout::formatPercent(layout::successTenths(data), pct, sizeof(pct));
      snprintf(value, sizeof(value), "%s%%", pct);
    } else {
      value[0] = '\0';
    }
    clearCell(228, 132, 48);
    valueRight(value, 228, 132, 48);

    if (known && data.details && data.timed > 0) {
      layout::formatTtft(data.ttft, value, sizeof(value));
    } else {
      value[0] = '\0';
    }
    clearCell(116, 158, 64);
    valueRight(value, 116, 158, 64);

    if (known && data.details) {
      layout::formatCost(data.costMicros, value, sizeof(value));
    } else {
      value[0] = '\0';
    }
    clearCell(228, 158, 60);
    valueRight(value, 228, 158, 60);

    tft_.fillRect(128, 158, 36, 16, layout::kBackground);
    ascii(data.details && data.unpriced > 0 ? "USD*" : "USD", 128, 158, 2,
          layout::kMuted);

    if (known && data.details) {
      snprintf(value, sizeof(value), "%llu",
               static_cast<unsigned long long>(data.retries));
    } else {
      value[0] = '\0';
    }
    clearCell(116, 184, 56);
    valueRight(value, 116, 184, 56);

    if (known && data.details) {
      snprintf(value, sizeof(value), "%llu",
               static_cast<unsigned long long>(data.sessions));
    } else {
      value[0] = '\0';
    }
    clearCell(228, 184, 60);
    valueRight(value, 228, 184, 60);
  }

  void tokensStatic() {
    divider(92);
    chinese("输入", 12, 102, layout::kMuted);
    chinese("输出", 12, 124, layout::kMuted);
    chinese("缓存", 12, 146, layout::kMuted);
    chinese("推理", 12, 168, layout::kMuted);
    ascii("HIT", 12, 192, 2, layout::kMuted);
    ascii("DEC/s", 124, 192, 2, layout::kMuted);
  }

  void tokensValues(const Snapshot& data) {
    const bool known = hasData();
    tft_.fillRect(12, 40, 216, 50, layout::kBackground);
    chinese("总量", 12, 48, layout::kMuted);

    char number[24] = {};
    const char* unit = "";
    if (known &&
        layout::compactTokenTotal(data, number, sizeof(number), unit)) {
      hero(number, unit, 12, 40, 228, true);
    } else {
      hero("", "", 12, 40, 228, false);
    }

    const uint64_t values[] = {data.input, data.output, data.cache, data.reason};
    for (uint8_t idx = 0; idx < 4; ++idx) {
      const int16_t y = static_cast<int16_t>(102 + idx * 22);
      char value[24];
      if (known &&
          layout::compactNumber(values[idx], number, sizeof(number), unit)) {
        snprintf(value, sizeof(value), "%s%s", number, unit);
      } else {
        value[0] = '\0';
      }
      clearCell(228, y, 172);
      valueRight(value, 228, y, 172);
    }

    char value[24];
    uint16_t hitTenths = 0;
    if (known && layout::cacheHitTenths(data, hitTenths)) {
      char pct[12];
      layout::formatPercent(hitTenths, pct, sizeof(pct));
      snprintf(value, sizeof(value), "%s%%", pct);
    } else {
      value[0] = '\0';
    }
    clearCell(104, 192, 60);
    valueRight(value, 104, 192, 60);

    if (known && data.details && data.timed > 0) {
      layout::formatSpeed(data.speedTenths, value, sizeof(value));
    } else {
      value[0] = '\0';
    }
    clearCell(228, 192, 56);
    valueRight(value, 228, 192, 56);
  }

  void quotaStatic() { divider(150); }

  void quotaValues(const Snapshot& data) {
    const bool known = hasData();
    char number[24] = {};
    char unit[16] = {};
    uint16_t tenths = 0;
    const bool isPercent = known && layout::quotaPercent(data.quota, tenths);
    const bool isBalance =
        !isPercent && known &&
        layout::quotaBalance(data.quota, number, sizeof(number), unit,
                             sizeof(unit));

    tft_.fillRect(12, 46, 216, 20, layout::kBackground);
    fitted(data.scope, 12, 48, layout::kContentWidth, layout::kMuted);
    tft_.fillRect(12, 68, 216, 54, layout::kBackground);
    tft_.fillRect(12, 160, 216, 20, layout::kBackground);

    if (isPercent) {
      char pctText[12];
      layout::formatPercent(tenths, pctText, sizeof(pctText));
      hero(pctText, "%", 12, 72, 228, true,
           layout::quotaColorTenths(tenths, layout::kAccent));

      char usedText[12];
      layout::formatPercent(static_cast<uint16_t>(1000 - tenths), usedText,
                            sizeof(usedText));
      char value[16];
      snprintf(value, sizeof(value), "%s%%", usedText);
      chinese("已用", 12, 162, layout::kMuted);
      valueRight(value, 228, 162, 176);
    } else if (isBalance) {
      hero(number, unit, 12, 72, 228, true,
           layout::zeroAmount(number) ? layout::kAlert : layout::kAccent);
    } else {
      hero("", "", 12, 72, 228, false);
    }
  }

  void agentCountText(int16_t x, int16_t y, const char* number,
                      const char* unit) {
    char suffix[16];
    snprintf(suffix, sizeof(suffix), "%s次", unit);
    const int16_t numWidth = static_cast<int16_t>(tft_.textWidth(number, 4));
    const int16_t sufWidth = glyphs::chineseTextWidth(suffix);
    if (numWidth + sufWidth <= 86) {
      ascii(number, x, y, 4, layout::kInk);
      glyphs::drawChinese(tft_, suffix, static_cast<int16_t>(x + numWidth),
                          static_cast<int16_t>(y + 10), layout::kInk,
                          layout::kBackground);
      return;
    }
    char combined[48];
    snprintf(combined, sizeof(combined), "%s%s", number, suffix);
    fitted(combined, x, static_cast<int16_t>(y + 4), 86);
  }

  void agentsPage() {
    for (uint8_t idx = 0; idx < layout::kAgentCapacity; ++idx) {
      const layout::Rect cell = layout::agentCell(idx);
      char rank[4];
      snprintf(rank, sizeof(rank), "%u", static_cast<unsigned>(idx + 1));
      ascii(rank, cell.x, cell.y, 2, layout::kAccent);
      const int16_t nameX = static_cast<int16_t>(cell.x + 16);
      if (idx >= agentCount_) {
        ascii("--", nameX, cell.y, 2, layout::kMuted);
        ascii("--", nameX, static_cast<int16_t>(cell.y + 26), 4, layout::kMuted);
        continue;
      }
      fitted(agents_[idx].name, nameX, cell.y, 86);
      uint64_t calls = 0;
      char number[24];
      const char* unit = "";
      if (layout::agentCalls(agents_[idx].value, calls) &&
          layout::compactNumber(calls, number, sizeof(number), unit)) {
        agentCountText(nameX, static_cast<int16_t>(cell.y + 20), number, unit);
      } else {
        ascii("--", nameX, static_cast<int16_t>(cell.y + 26), 4, layout::kMuted);
      }
    }
  }

  void providersPage() {
    for (uint8_t slot = 0; slot < layout::kProviderRows; ++slot) {
      const unsigned index = static_cast<unsigned>(providerStart_) + slot;
      if (index >= providerCount_) break;
      const layout::Rect row = layout::providerRow(slot);
      if (slot > 0) {
        tft_.fillRect(layout::kMargin,
                      layout::providerSeparatorY(static_cast<uint8_t>(slot - 1)),
                      layout::kContentWidth, 2, layout::kMuted);
      }
      char used[24] = {};
      char left[24] = {};
      fitted(providers_[index].name, 12, row.y, layout::kContentWidth);
      layout::providerSplit(providers_[index].value, used, sizeof(used), left,
                            sizeof(left));
      if (used[0] != '\0') {
        ascii("USED", 12, static_cast<int16_t>(row.y + 24), 2, layout::kMuted);
        valueRight(used, 116, static_cast<int16_t>(row.y + 24), 64);
        ascii("LEFT", 128, static_cast<int16_t>(row.y + 24), 2, layout::kMuted);
        valueRight(left, 228, static_cast<int16_t>(row.y + 24), 68,
                   layout::leftColor(left));
      } else {
        valueRight(left, 228, static_cast<int16_t>(row.y + 24), 216);
      }
    }
  }

  void drawSignal() {
    tft_.fillRect(198, layout::kFooterY, 30, layout::kFooterHeight,
                  layout::kBackground);
    if (signalKnown_ && !signalConnected_) {
      ascii("OFF", 228, layout::kFooterY, 2, layout::kAlert, TR_DATUM);
      return;
    }
    const uint16_t litColor = signalBars_ >= 3 ? layout::kAccent : layout::kWarn;
    static constexpr int16_t kBarHeights[4] = {4, 7, 10, 13};
    for (uint8_t bar = 0; bar < 4; ++bar) {
      const int16_t x = static_cast<int16_t>(204 + bar * 6);
      const int16_t h = kBarHeights[bar];
      const int16_t top = static_cast<int16_t>(228 - h);
      if (signalKnown_ && bar < signalBars_) {
        tft_.fillRect(x, top, 4, h, litColor);
      } else {
        tft_.drawRect(x, top, 4, h, layout::kMuted);
      }
    }
  }

  void renderPageIndex(Page current, uint8_t total) {
    tft_.fillRect(12, layout::kFooterY, 36, layout::kFooterHeight,
                  layout::kBackground);
    char index[8];
    snprintf(index, sizeof(index), "%u/%u", static_cast<unsigned>(current) + 1,
             static_cast<unsigned>(total));
    ascii(index, 12, layout::kFooterY, 2, layout::kMuted);
    renderedPageTotal_ = total;
  }

  void footerRange() {
    if (providerCount_ == 0) return;
    const unsigned end =
        providerStart_ + layout::kProviderRows < providerCount_
            ? static_cast<unsigned>(providerStart_) + layout::kProviderRows
            : providerCount_;
    char range[16];
    snprintf(range, sizeof(range), "%u-%u/%u",
             static_cast<unsigned>(providerStart_) + 1, end,
             static_cast<unsigned>(providerCount_));
    ascii(range, 120, layout::kFooterY, 2, layout::kMuted, TC_DATUM);
  }

  void renderAge(uint32_t now) {
    tft_.fillRect(88, layout::kFooterY, 64, layout::kFooterHeight,
                  layout::kBackground);
    if (page(now) == Page::Providers) {
      footerRange();
    } else if (hasData()) {
      char ageBuf[16];
      char label[24];
      layout::formatAge(ageSeconds(), ageBuf, sizeof(ageBuf));
      snprintf(label, sizeof(label), "AGE %s", ageBuf);
      ascii(label, 120, layout::kFooterY, 2, layout::kMuted, TC_DATUM);
    } else {
      ascii("AGE --", 120, layout::kFooterY, 2, layout::kMuted, TC_DATUM);
    }
    lastFooterAt_ = now;
  }

  void drawContent(Page current) {
    switch (current) {
      case Page::Tokens:
        tokensStatic();
        tokensValues(renderedSnapshot_);
        break;
      case Page::Quota:
        quotaStatic();
        quotaValues(renderedSnapshot_);
        break;
      case Page::Agents:
        agentsPage();
        break;
      case Page::Providers:
        providersPage();
        break;
      case Page::Overview:
        overviewStatic();
        overviewValues(renderedSnapshot_);
        break;
    }
  }

  void refreshValues(uint32_t now) {
    renderedSnapshot_ = model_.snapshot();
    renderedHasData_ = hasData();
    const Page current = page(now);
    switch (current) {
      case Page::Overview:
        overviewValues(renderedSnapshot_);
        break;
      case Page::Tokens:
        tokensValues(renderedSnapshot_);
        break;
      case Page::Quota:
        quotaValues(renderedSnapshot_);
        break;
      case Page::Agents:
      case Page::Providers:
        clearContent();
        drawContent(current);
        if (current == Page::Providers) {
          tft_.fillRect(88, layout::kFooterY, 64, layout::kFooterHeight,
                        layout::kBackground);
          footerRange();
        }
        break;
    }
    lastRepaintAt_ = now;
    dirty_ = false;
    batchDirty_ = false;
  }

  void render(uint32_t now) {
    tft_.fillScreen(layout::kBackground);
    const State currentState = model_.state(now);
    const Page current = page(now);
    renderedState_ = currentState;
    header(current, currentState);
    if (current != renderedPage_) {
      renderedPage_ = current;
      lastBatchAt_ = now;
    }
    renderedSnapshot_ = model_.snapshot();
    renderedHasData_ = hasData();
    drawContent(current);
    renderPageIndex(current, displayedPageTotal(current));
    drawSignal();
    renderAge(now);
    lastRepaintAt_ = now;
    dirty_ = false;
    forceFull_ = false;
    batchDirty_ = false;
  }

  DetailRow agents_[layout::kAgentCapacity];
  DetailRow providers_[layout::kProviderCapacity];
  uint8_t agentCount_ = 0;
  uint8_t providerCount_ = 0;
  uint8_t providerStart_ = 0;
  uint32_t agentsDigest_ = 0;
  uint32_t providersDigest_ = 0;
  uint32_t lastBatchAt_ = 0;
  uint32_t lastNow_ = 0;
  uint32_t lastFooterAt_ = 0;
  uint32_t lastRepaintAt_ = 0;
  bool forceFull_ = false;
  bool batchDirty_ = false;
  bool detailsReady_ = false;
  Page renderedPage_ = Page::Overview;
  uint8_t renderedPageTotal_ = 0;
  TFT_eSPI& tft_;
  Model model_;
  PageSchedule schedule_;
  Snapshot renderedSnapshot_;
  State renderedState_ = State::Waiting;
  bool renderedHasData_ = false;
  int8_t pageOverride_ = -1;
  bool signalKnown_ = false;
  bool signalConnected_ = false;
  uint8_t signalBars_ = 0;
  bool begun_ = false;
  bool dirty_ = true;
};

}  // namespace magpie

#endif  // ARDUINO
