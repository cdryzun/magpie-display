// Host framebuffer preview driver for the Magpie 240x240 display UI.
//
// Modes:
//   render OUTDIR --fixture <fixture.json>
//     Replays the full deterministic scenario (waiting, live, 5 pages,
//     provider batch cycling, heartbeat, counter update, stale, offline)
//     and emits individual PPM frames, manifest.tsv, and contact sheet.ppm.
//
//   render OUTDIR --snapshot <snapshot.ndjson> --details <details.json>
//     Renders the 5-page live contact sheet from live adapter payloads.

#include "TFT_eSPI.h"
#include <ArduinoJson.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <vector>

uint32_t previewClock = 0;
std::vector<std::string> previewSerialLog;
PreviewSerial Serial;

#include "../../firmware/include/magpie/display.h"

namespace {

constexpr uint32_t kTickStepMs = 100;
constexpr uint32_t kFirstSnapshotMs = 1000;
constexpr uint32_t kDetailsArrivalMs = 5000;

struct CapturedFrame {
  std::string name;
  uint32_t atMs;
  magpie::Page page;
  magpie::State state;
  uint64_t hash;
  std::vector<uint16_t> pixels;
};

uint64_t fnv1a64(const std::vector<uint16_t>& pixels) {
  uint64_t hash = 1469598103934665603ULL;
  for (uint16_t px : pixels) {
    hash ^= px;
    hash *= 1099511628211ULL;
  }
  return hash;
}

bool readTextFile(const std::string& path, std::string& content) {
  std::ifstream input(path.c_str(), std::ios::binary);
  if (!input) return false;
  content.assign(std::istreambuf_iterator<char>(input),
                 std::istreambuf_iterator<char>());
  return true;
}

void trimTrailingWhitespace(std::string& text) {
  while (!text.empty()) {
    const char ch = text.back();
    if (ch == '\n' || ch == '\r' || ch == ' ' || ch == '\t') {
      text.pop_back();
    } else {
      break;
    }
  }
}

const char* pageLabel(magpie::Page page) {
  switch (page) {
    case magpie::Page::Overview:
      return "overview";
    case magpie::Page::Tokens:
      return "tokens";
    case magpie::Page::Quota:
      return "quota";
    case magpie::Page::Agents:
      return "agents";
    case magpie::Page::Providers:
      return "providers";
  }
  return "overview";
}

[[noreturn]] void fail(const std::string& reason) {
  std::cerr << "PREVIEW FAIL: " << reason << '\n';
  std::exit(1);
}

[[noreturn]] void usage() {
  std::cerr << "usage:\n"
            << "  render <outdir> --fixture <fixture.json>\n"
            << "  render <outdir> --snapshot <snapshot.json> --details <details.json>\n";
  std::exit(2);
}

int countDistinctColors(const std::vector<uint16_t>& pixels, int cap = 8) {
  uint16_t seen[8] = {};
  int count = 0;
  const int limit = cap > 8 ? 8 : cap;
  for (uint16_t px : pixels) {
    bool match = false;
    for (int i = 0; i < count; ++i) {
      if (seen[i] == px) {
        match = true;
        break;
      }
    }
    if (!match) {
      seen[count++] = px;
      if (count >= limit) break;
    }
  }
  return count;
}

magpie::Snapshot withSeqAndAge(const magpie::Snapshot& base, uint32_t seq,
                               uint32_t age) {
  magpie::Snapshot next = base;
  next.seq = seq;
  next.age = age;
  return next;
}

class PreviewHarness {
 public:
  PreviewHarness(TFT_eSPI& tft, magpie::TftDisplay& display, std::string outDir)
      : tft_(tft), display_(display), outDir_(std::move(outDir)) {}

  void advanceTo(uint32_t targetMs) {
    while (nowMs_ < targetMs) {
      nowMs_ = (nowMs_ + kTickStepMs > targetMs) ? targetMs : (nowMs_ + kTickStepMs);
      previewClock = nowMs_;
      display_.poll(nowMs_);
      flushSerial();
    }
  }

  void applySnapshot(const magpie::Snapshot& snapshot) {
    previewClock = nowMs_;
    display_.applySnapshot(snapshot, nowMs_);
    flushSerial();
  }

  void applyDetails(const std::string& json) {
    previewClock = nowMs_;
    if (!display_.applyDetails(json.data(), json.size())) {
      fail("TftDisplay::applyDetails rejected payload at t=" +
           std::to_string(nowMs_));
    }
    flushSerial();
  }

  void pinPage(int8_t page) {
    display_.setPageOverride(page);
    previewClock = nowMs_;
    display_.poll(nowMs_);
    flushSerial();
  }

  void capture(const std::string& name, magpie::Page expectedPage,
               std::vector<CapturedFrame>& into) {
    const magpie::Page actual = display_.page(nowMs_);
    if (actual != expectedPage) {
      fail(name + ": expected page " + pageLabel(expectedPage) + ", got " +
           pageLabel(actual));
    }
    if (countDistinctColors(tft_.pixels) < 3) {
      fail(name + ": rendered frame appears blank (<3 distinct colors)");
    }

    CapturedFrame frame;
    frame.name = name;
    frame.atMs = nowMs_;
    frame.page = actual;
    frame.state = display_.state(nowMs_);
    frame.pixels = tft_.pixels;
    frame.hash = fnv1a64(frame.pixels);

    const std::string ppmPath = outDir_ + "/" + frame.name + ".ppm";
    if (!magpie_preview::writePpm(ppmPath.c_str(), TFT_eSPI::kWidth,
                                  TFT_eSPI::kHeight, frame.pixels)) {
      fail("cannot write " + ppmPath);
    }
    into.push_back(std::move(frame));
  }

 private:
  void flushSerial() {
    for (const std::string& line : previewSerialLog) {
      std::printf("[t=%5u.%02us] %s\n", static_cast<unsigned>(nowMs_ / 1000U),
                  static_cast<unsigned>((nowMs_ % 1000U) / 10U), line.c_str());
    }
    previewSerialLog.clear();
  }

  TFT_eSPI& tft_;
  magpie::TftDisplay& display_;
  std::string outDir_;
  uint32_t nowMs_ = 0;
};

void runFixtureScenario(PreviewHarness& harness, const magpie::Snapshot& base,
                        const std::string& detailsJson,
                        std::vector<CapturedFrame>& frames) {
  harness.advanceTo(100);
  harness.capture("00-waiting", magpie::Page::Overview, frames);

  harness.advanceTo(kFirstSnapshotMs);
  harness.applySnapshot(withSeqAndAge(base, base.seq + 1U, base.age));
  harness.capture("01-overview-live", magpie::Page::Overview, frames);

  harness.advanceTo(2000);
  harness.pinPage(4);
  harness.capture("02-providers-before-details", magpie::Page::Providers, frames);
  harness.advanceTo(3000);
  harness.pinPage(-1);

  harness.advanceTo(kDetailsArrivalMs);
  harness.applyDetails(detailsJson);
  static const char* const kFivePages[5] = {
      "03-overview", "04-tokens", "05-quota", "06-agents", "07-providers-a"};
  for (int8_t p = 0; p < 5; ++p) {
    harness.advanceTo(kDetailsArrivalMs + static_cast<uint32_t>(p) * 1000U);
    harness.pinPage(p);
    harness.capture(kFivePages[p], static_cast<magpie::Page>(p), frames);
  }

  for (uint8_t batch = 1; batch < 4; ++batch) {
    char label[24];
    harness.advanceTo(kDetailsArrivalMs + 4000U +
                      static_cast<uint32_t>(batch) * 4000U);
    std::snprintf(label, sizeof(label), "%02u-providers-%c",
                  static_cast<unsigned>(7U + batch),
                  static_cast<char>('a' + batch));
    harness.capture(label, magpie::Page::Providers, frames);
  }
  harness.advanceTo(kDetailsArrivalMs + 17000U);
  harness.pinPage(0);

  harness.advanceTo(23000);
  harness.applyDetails(detailsJson);
  harness.applySnapshot(withSeqAndAge(base, base.seq + 2U, base.age + 5U));
  harness.capture("11-overview-heartbeat", magpie::Page::Overview, frames);

  harness.advanceTo(29000);
  magpie::Snapshot updated = base;
  updated.calls += 733U;
  updated.input += 245120U;
  updated.output += 31204U;
  updated.errors += 1U;
  harness.applySnapshot(withSeqAndAge(updated, base.seq + 3U, base.age + 1U));
  harness.capture("12-overview-updated", magpie::Page::Overview, frames);

  harness.advanceTo(35000);
  harness.applySnapshot(withSeqAndAge(updated, base.seq + 4U, 61U));
  harness.capture("13-overview-stale", magpie::Page::Overview, frames);

  harness.advanceTo(81000);
  harness.capture("14-overview-offline", magpie::Page::Overview, frames);
}

void runLiveFivePages(PreviewHarness& harness, const magpie::Snapshot& base,
                      const std::string& detailsJson,
                      std::vector<CapturedFrame>& frames) {
  harness.advanceTo(kFirstSnapshotMs);
  const uint32_t seq = base.seq == 0 ? 1U : base.seq;
  harness.applySnapshot(withSeqAndAge(base, seq, base.age));
  harness.applyDetails(detailsJson);

  static const char* const kLivePages[5] = {
      "01-overview", "02-tokens", "03-quota", "04-agents", "05-providers"};
  for (int8_t p = 0; p < 5; ++p) {
    harness.advanceTo(kFirstSnapshotMs + static_cast<uint32_t>(p) * 1000U);
    harness.pinPage(p);
    harness.capture(kLivePages[p], static_cast<magpie::Page>(p), frames);
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::string outDir;
  std::string fixturePath;
  std::string snapshotPath;
  std::string detailsPath;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--fixture" && i + 1 < argc) {
      fixturePath = argv[++i];
    } else if (arg == "--snapshot" && i + 1 < argc) {
      snapshotPath = argv[++i];
    } else if (arg == "--details" && i + 1 < argc) {
      detailsPath = argv[++i];
    } else if (!arg.empty() && arg[0] != '-' && outDir.empty()) {
      outDir = arg;
    } else {
      usage();
    }
  }

  if (outDir.empty()) usage();
  const bool useFixture = !fixturePath.empty();
  const bool useLiveFiles = !snapshotPath.empty() || !detailsPath.empty();
  if (useFixture == useLiveFiles) usage();
  if (useLiveFiles && (snapshotPath.empty() || detailsPath.empty())) usage();

  std::string snapshotJson;
  std::string detailsJson;
  if (useFixture) {
    std::string rawFixture;
    if (!readTextFile(fixturePath, rawFixture)) {
      std::cerr << "cannot read fixture file: " << fixturePath << '\n';
      return 3;
    }
    DynamicJsonDocument doc(16384);
    if (deserializeJson(doc, rawFixture) != DeserializationError::Ok) {
      std::cerr << "invalid JSON in fixture: " << fixturePath << '\n';
      return 3;
    }
    if (!doc["snapshot"].is<JsonObject>() || !doc["details"].is<JsonObject>()) {
      std::cerr << "fixture must contain top-level 'snapshot' and 'details' objects\n";
      return 3;
    }
    serializeJson(doc["snapshot"], snapshotJson);
    serializeJson(doc["details"], detailsJson);
  } else {
    if (!readTextFile(snapshotPath, snapshotJson) ||
        !readTextFile(detailsPath, detailsJson)) {
      std::cerr << "cannot read snapshot or details file\n";
      return 3;
    }
    trimTrailingWhitespace(snapshotJson);
    trimTrailingWhitespace(detailsJson);
  }

  magpie::Snapshot baseSnapshot;
  const magpie::ParseResult parseResult = magpie::parseSnapshot(
      snapshotJson.data(), snapshotJson.size(), baseSnapshot);
  if (parseResult != magpie::ParseResult::Valid) {
    std::cerr << "invalid snapshot wire frame (parse code "
              << static_cast<int>(parseResult) << ")\n";
    return 3;
  }

  if (::mkdir(outDir.c_str(), 0755) != 0 && errno != EEXIST) {
    std::cerr << "cannot create output directory: " << outDir << '\n';
    return 3;
  }

  TFT_eSPI tft;
  tft.begin();
  magpie::TftDisplay display(tft);
  previewClock = 0;
  display.begin();
  display.setSignal(true, 4);

  PreviewHarness harness(tft, display, outDir);
  std::vector<CapturedFrame> frames;
  if (useFixture) {
    runFixtureScenario(harness, baseSnapshot, detailsJson, frames);
  } else {
    runLiveFivePages(harness, baseSnapshot, detailsJson, frames);
  }

  if (tft.violations != 0) {
    std::cerr << "PREVIEW FAIL: " << tft.violations
              << " out-of-bounds pixel writes\n";
    return 1;
  }

  {
    std::ofstream manifest((outDir + "/manifest.tsv").c_str(), std::ios::binary);
    if (!manifest) fail("cannot write manifest.tsv");
    manifest << "name\tat_ms\tpage\tstate\tfnv1a64\n";
    for (const CapturedFrame& frame : frames) {
      manifest << frame.name << '\t' << frame.atMs << '\t'
               << pageLabel(frame.page) << '\t'
               << magpie::stateName(frame.state) << '\t' << frame.hash << '\n';
    }
  }

  std::vector<std::vector<uint16_t>> rawFrames;
  rawFrames.reserve(frames.size());
  for (const CapturedFrame& frame : frames) {
    rawFrames.push_back(frame.pixels);
  }
  const int perRow = useFixture ? 4 : 5;
  const std::string sheetPath = outDir + "/sheet.ppm";
  if (!TFT_eSPI::writeSheetPpm(sheetPath.c_str(), rawFrames, perRow, 2, 8, 8)) {
    fail("cannot write contact sheet " + sheetPath);
  }

  std::printf("preview: rendered %zu frames, %d out-of-panel writes, sheet %s\n",
              frames.size(), tft.violations, sheetPath.c_str());
  return 0;
}
