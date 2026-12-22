#define ARDUINO 10819
#include "mock_tft.h"
#include <magpie/display.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {
int checks = 0;

void check(bool condition, const char* expr, int line) {
  ++checks;
  if (!condition) {
    std::cerr << "FAIL line " << line << ": " << expr << '\n';
    std::exit(EXIT_FAILURE);
  }
}
#define CHECK(expr) check((expr), #expr, __LINE__)

magpie::Snapshot snapshotWithQuota(uint32_t seq, uint32_t age, uint64_t calls,
                                   const char* quota) {
  magpie::Snapshot value;
  char frame[320];
  std::snprintf(frame, sizeof(frame),
                "{\"v\":3,\"seq\":%lu,\"age\":%lu,\"ok\":true,\"calls\":%llu,"
                "\"errors\":7,\"input\":4000,\"output\":3000,\"cache\":2000,"
                "\"reason\":1000,\"ttft\":120,\"quota\":\"%s\","
                "\"scope\":\"today\",\"cost_usd_micros\":1000,\"retries\":2,"
                "\"sessions\":3,\"unpriced\":0,\"speed_tenths\":100,\"timed\":500}",
                static_cast<unsigned long>(seq), static_cast<unsigned long>(age),
                static_cast<unsigned long long>(calls), quota);
  CHECK(magpie::parseSnapshot(frame, std::strlen(frame), value) ==
        magpie::ParseResult::Valid);
  return value;
}

magpie::Snapshot snapshotWith(uint32_t seq, uint32_t age, uint64_t calls) {
  return snapshotWithQuota(seq, age, calls, "50.0% left");
}

const char* sampleDetails() {
  return "{\"agents\":[{\"name\":\"Claude Code\",\"value\":\"3233 calls\"}],"
         "\"providers\":[{\"name\":\"Provider A / 5h\","
         "\"value\":\"Used 32.0% / Left 68.0%\"}]}";
}

uint64_t hashRegion(const TFT_eSPI& screen, int yStart, int yEnd) {
  uint64_t hash = 1469598103934665603ULL;
  for (int y = yStart; y < yEnd; ++y) {
    for (int x = 0; x < 240; ++x) {
      hash ^= screen.pixels[static_cast<size_t>(y) * 240 + static_cast<size_t>(x)];
      hash *= 1099511628211ULL;
    }
  }
  return hash;
}

bool drewNumber(const TFT_eSPI& screen, const char* number, int y,
                uint16_t color = magpie::layout::kAccent) {
  for (const auto& draw : screen.textDraws) {
    if (draw.text == number && draw.y == y && draw.font == 6 &&
        draw.color == color) {
      return true;
    }
  }
  return false;
}

std::vector<uint16_t> heroBand(const TFT_eSPI& screen) {
  return std::vector<uint16_t>(screen.pixels.begin() + 68 * 240,
                               screen.pixels.begin() + 116 * 240);
}

void testRotationBeforeDetails() {
  TFT_eSPI screen;
  magpie::TftDisplay display(screen);
  display.begin();
  CHECK(display.applySnapshot(snapshotWith(1, 0, 1234), 0) ==
        magpie::ApplyResult::Updated);
  CHECK(display.applySnapshot(snapshotWith(2, 0, 5678), 6000) ==
        magpie::ApplyResult::Updated);
  CHECK(drewNumber(screen, "5678", 68));

  size_t repaints = screen.fullRepaints;
  screen.textDraws.clear();
  display.poll(8000);
  CHECK(display.page(8000) == magpie::Page::Tokens);
  CHECK(screen.fullRepaints == ++repaints);
  CHECK(drewNumber(screen, "1.0", 40));

  screen.textDraws.clear();
  display.poll(16000);
  CHECK(display.page(16000) == magpie::Page::Quota);
  CHECK(screen.fullRepaints == ++repaints);
  CHECK(drewNumber(screen, "50", 72));

  screen.textDraws.clear();
  display.poll(24000);
  CHECK(display.page(24000) == magpie::Page::Overview);
  CHECK(screen.fullRepaints == ++repaints);
  CHECK(drewNumber(screen, "5678", 68));
  CHECK(screen.violations == 0);
}

void testFirstOverviewAfterDelayedConnection() {
  TFT_eSPI screen;
  magpie::TftDisplay display(screen);
  display.begin();
  const size_t waitingRepaints = screen.fullRepaints;
  for (uint32_t now : {8000u, 16000u, 24000u}) {
    display.poll(now);
    CHECK(display.page(now) == magpie::Page::Overview);
    CHECK(screen.fullRepaints == waitingRepaints);
  }

  auto failed = snapshotWith(1, 0, 9999);
  failed.ok = false;
  CHECK(display.applySnapshot(failed, 24000) == magpie::ApplyResult::Heartbeat);
  const size_t offlineRepaints = screen.fullRepaints;

  screen.textDraws.clear();
  CHECK(display.applySnapshot(snapshotWith(2, 0, 1234), 24001) ==
        magpie::ApplyResult::Updated);
  CHECK(screen.fullRepaints == offlineRepaints + 1);
  CHECK(drewNumber(screen, "1234", 68));

  display.poll(24002);
  CHECK(display.applyDetails(sampleDetails(), std::strlen(sampleDetails())));
  display.poll(24002);
  CHECK(display.page(24002) == magpie::Page::Overview);
  display.poll(32000);
  CHECK(display.page(32000) == magpie::Page::Overview);
  display.poll(32001);
  CHECK(display.page(32001) == magpie::Page::Tokens);
  display.poll(48001);
  CHECK(display.page(48001) == magpie::Page::Agents);
  CHECK(screen.violations == 0);
}

void testValueRepaintGateAndDifferentialRefresh() {
  TFT_eSPI screen;
  magpie::TftDisplay display(screen);
  display.begin();
  display.setPageOverride(0);
  display.applySnapshot(snapshotWith(1, 0, 1234), 1000);
  const size_t repaints = screen.fullRepaints;
  const auto original = heroBand(screen);
  const uint64_t chrome = hashRegion(screen, 0, 44);

  screen.textDraws.clear();
  display.applySnapshot(snapshotWith(2, 0, 9876), 1100);
  display.poll(5999);
  CHECK(screen.fullRepaints == repaints);
  CHECK(heroBand(screen) == original);
  CHECK(!drewNumber(screen, "9876", 68));

  display.poll(6000);
  CHECK(screen.fullRepaints == repaints);
  CHECK(hashRegion(screen, 0, 44) == chrome);
  CHECK(drewNumber(screen, "9876", 68));
  CHECK(heroBand(screen) != original);

  // requestRedraw forces a full repaint on next poll.
  display.requestRedraw();
  display.poll(6100);
  CHECK(screen.fullRepaints == repaints + 1);
  CHECK(screen.violations == 0);
}

void testRepaintGuardsAndPin() {
  TFT_eSPI screen;
  magpie::TftDisplay display(screen);
  display.begin();
  display.applySnapshot(snapshotWithQuota(1, 2, 1000, "50.0% left"), 0);
  CHECK(display.applyDetails(sampleDetails(), std::strlen(sampleDetails())));
  CHECK(display.agentCount() == 1 && display.providerCount() == 1);

  display.setPageOverride(2);
  display.poll(1000);
  const uint64_t quotaBefore = hashRegion(screen, 0, 212);
  display.applySnapshot(snapshotWithQuota(2, 3, 9000, "50.0% left"), 6000);
  display.poll(6000);
  CHECK(hashRegion(screen, 0, 212) == quotaBefore);

  display.applySnapshot(snapshotWithQuota(3, 4, 9500, "40.0% left"), 11000);
  display.poll(11000);
  CHECK(hashRegion(screen, 0, 212) != quotaBefore);

  // Out-of-range overrides are ignored.
  display.setPageOverride(9);
  CHECK(display.page(11000) == magpie::Page::Quota);
  display.setPageOverride(-2);
  CHECK(display.page(11000) == magpie::Page::Quota);
  display.setPageOverride(-1);
  display.poll(40000);
  CHECK(screen.violations == 0);
}

void testHighlightsAndZeroBalance() {
  TFT_eSPI screen;
  magpie::TftDisplay display(screen);
  display.begin();
  display.setSignal(true, 1);
  CHECK(screen.pixels[225 * 240 + 205] == magpie::layout::kWarn);
  display.setSignal(true, 4);
  CHECK(screen.pixels[226 * 240 + 223] == magpie::layout::kAccent);

  display.applySnapshot(snapshotWithQuota(1, 2, 1000, "0.00 CREDITS left"), 0);
  CHECK(display.applyDetails(sampleDetails(), std::strlen(sampleDetails())));
  display.setPageOverride(2);
  display.poll(1000);
  CHECK(drewNumber(screen, "0.00", 72, magpie::layout::kAlert));

  // Balance quota leaves breakdown row clear.
  bool rowInk = false;
  for (int y = 160; y < 180; ++y) {
    for (int x = 12; x < 228; ++x) {
      rowInk = rowInk ||
               screen.pixels[static_cast<size_t>(y) * 240 + static_cast<size_t>(x)] !=
                   magpie::layout::kBackground;
    }
  }
  CHECK(!rowInk);
  CHECK(screen.violations == 0);
}

void testProviderFilteringBatchCyclingAndShrink() {
  TFT_eSPI screen;
  magpie::TftDisplay display(screen);
  display.begin();
  display.applySnapshot(snapshotWith(1, 2, 1000), 0);

  const char* mixed =
      "{\"agents\":[{\"name\":\"Agent A\",\"value\":\"10 calls\"}],"
      "\"providers\":["
      "{\"name\":\"p1\",\"value\":\"Used 1.0% / Left 99.0%\"},"
      "{\"name\":\"u\",\"value\":\"Unlimited\"},"
      "{\"name\":\"p2\",\"value\":\"0.31 USD left\"},"
      "{\"name\":\"empty\",\"value\":\"\"}]}";
  CHECK(display.applyDetails(mixed, std::strlen(mixed)));
  CHECK(display.agentCount() == 1 && display.providerCount() == 2);

  // Build 12 valid providers to verify 4s batch cycling and 16s dwell.
  std::string many = "{\"agents\":[],\"providers\":[";
  for (int i = 0; i < 12; ++i) {
    if (i > 0) many += ",";
    many += "{\"name\":\"p" + std::to_string(i) + "\",\"value\":\"Used " +
            std::to_string(i) + ".0% / Left " + std::to_string(100 - i) +
            ".0%\"}";
  }
  many += "]}";
  CHECK(display.applyDetails(many.data(), many.size()));
  CHECK(display.providerCount() == 12 && display.providerStart() == 0);

  display.setPageOverride(4);
  display.poll(1000);
  const size_t beforeBatch = screen.fullRepaints;
  screen.textDraws.clear();
  display.poll(5000);
  CHECK(display.providerStart() == 3);
  CHECK(screen.fullRepaints == beforeBatch);  // Content-only refresh.
  bool sawRange = false;
  for (const auto& draw : screen.textDraws) {
    if (draw.text == "4-6/12") sawRange = true;
  }
  CHECK(sawRange);

  // Shrinking across a batch boundary resets providerStart to 0.
  const char* shrunk =
      "{\"agents\":[],\"providers\":["
      "{\"name\":\"a\",\"value\":\"Used 10.0% / Left 90.0%\"},"
      "{\"name\":\"b\",\"value\":\"Used 20.0% / Left 80.0%\"}]}";
  CHECK(display.applyDetails(shrunk, std::strlen(shrunk)));
  CHECK(display.providerCount() == 2 && display.providerStart() == 0);
  CHECK(screen.violations == 0);

  // Agents-only details skip Providers completely.
  TFT_eSPI agentsOnlyScreen;
  magpie::TftDisplay agentsOnly(agentsOnlyScreen);
  agentsOnly.begin();
  agentsOnly.applySnapshot(snapshotWith(1, 2, 1000), 0);
  const char* onlyAgents =
      "{\"agents\":[{\"name\":\"Agent A\",\"value\":\"10 calls\"}],"
      "\"providers\":[]}";
  CHECK(agentsOnly.applyDetails(onlyAgents, std::strlen(onlyAgents)));
  for (uint32_t now = 8000; now <= 40000; now += 8000) {
    agentsOnly.poll(now);
    CHECK(agentsOnly.page(now) != magpie::Page::Providers);
  }
  CHECK(agentsOnlyScreen.violations == 0);
}

}  // namespace

int main() {
  testRotationBeforeDetails();
  testFirstOverviewAfterDelayedConnection();
  testValueRepaintGateAndDifferentialRefresh();
  testRepaintGuardsAndPin();
  testHighlightsAndZeroBalance();
  testProviderFilteringBatchCyclingAndShrink();
  std::cout << "PASS display_test (" << checks << " checks)\n";
  return 0;
}
