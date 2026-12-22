#include <magpie/layout.h>

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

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

namespace layout = magpie::layout;

void testGeometry() {
  CHECK(layout::kWidth == 240 && layout::kHeight == 240);
  CHECK(layout::kMargin == 12 && layout::kContentWidth == 216);
  CHECK(layout::kHeaderY + 16 <= layout::kRuleY);
  CHECK(layout::kRuleY + 2 <= layout::kRowTop);
  CHECK(layout::kRowTop + 2 * layout::kRowPitch + 46 <= layout::kFooterY);
  CHECK(layout::kFooterY + 16 <= layout::kHeight);
  CHECK(layout::kFooterTextY == layout::kFooterY + 8);
  CHECK(12 + 24 <= 88 && 88 + 64 <= 198 && 198 + 30 <= layout::kWidth);

  for (uint8_t i = 0; i < layout::kAgentCapacity; ++i) {
    const layout::Rect a = layout::agentCell(i);
    CHECK(a.inside() && a.x >= layout::kMargin && a.y >= layout::kRowTop);
    CHECK(a.x + a.width <= layout::kWidth - layout::kMargin);
    CHECK(a.y + a.height < layout::kFooterY);
    for (uint8_t j = static_cast<uint8_t>(i + 1); j < layout::kAgentCapacity; ++j) {
      const layout::Rect b = layout::agentCell(j);
      CHECK(a.x + a.width <= b.x || b.x + b.width <= a.x ||
            a.y + a.height <= b.y || b.y + b.height <= a.y);
    }
  }
  CHECK(layout::agentCell(0).x == layout::agentCell(2).x);
  CHECK(layout::agentCell(3).x > layout::agentCell(2).x);
  CHECK(layout::agentCell(0).y == layout::agentCell(3).y);

  for (uint8_t i = 0; i < layout::kProviderRows; ++i) {
    const layout::Rect r = layout::providerRow(i);
    CHECK(r.inside() && r.y + r.height <= layout::kFooterY);
    if (i + 1 < layout::kProviderRows) {
      CHECK(layout::providerSeparatorY(i) == r.y + r.height);
      CHECK(layout::providerSeparatorY(i) < layout::providerRow(i + 1).y);
    }
  }

  CHECK(layout::nextProviderStart(0, 12) == 3);
  CHECK(layout::nextProviderStart(3, 12) == 6);
  CHECK(layout::nextProviderStart(9, 12) == 0);
  CHECK(layout::nextProviderStart(8, 10) == 0);
  CHECK(layout::nextProviderStart(0, 3) == 0);
  CHECK(layout::nextProviderStart(0, 0) == 0);
}

void testParsers() {
  uint64_t calls = 42;
  CHECK(layout::agentCalls("18446744073709551615 calls", calls) &&
        calls == UINT64_MAX);
  CHECK(layout::agentCalls("0 calls", calls) && calls == 0);
  for (const char* bad :
       {static_cast<const char*>(nullptr), "", " calls", "-1 calls", "10",
        "10 calls extra", "18446744073709551616 calls"}) {
    calls = 42;
    CHECK(!layout::agentCalls(bad, calls) && calls == 42);
  }

  char used[24];
  char left[24];
  CHECK(layout::providerSplit("Used 32.0% / Left 68.0%", used, sizeof(used),
                              left, sizeof(left)));
  CHECK(std::string(used) == "32.0%" && std::string(left) == "68.0%");
  CHECK(layout::providerSplit("Used 32.0% / Left 68%", used, sizeof(used),
                              left, sizeof(left)));
  CHECK(std::string(left) == "68%");
  CHECK(layout::providerSplit("0.31 USD left", used, sizeof(used), left,
                              sizeof(left)));
  CHECK(used[0] == '\0' && std::string(left) == "0.31 USD");
  CHECK(layout::providerSplit("0.86 CREDITS left", used, sizeof(used), left,
                              sizeof(left)));
  CHECK(std::string(left) == "0.86 CREDITS");
  for (const char* bad :
       {static_cast<const char*>(nullptr), "", "--", "Unlimited", "Used 32%",
        "Used 32.0% / Left 68.0% ", "Used 32.0% / 68.0%", "Used .0% / Left 100.0%",
        "Used 32.% / Left 68.0%", "Used 32.0% / Left .0%"}) {
    CHECK(!layout::providerSplit(bad, used, sizeof(used), left, sizeof(left)));
  }

  CHECK(layout::quotaTenths("38.1%") == 381);
  CHECK(layout::quotaTenths("100.0%") == 1000);
  CHECK(layout::quotaTenths("68%") == 680);
  CHECK(layout::quotaTenths("0.0%") == 0);
  CHECK(layout::quotaTenths("0.31 USD") == 0xFFFF);
  CHECK(layout::quotaTenths(nullptr) == 0xFFFF);
  CHECK(layout::quotaTenths("1234%") == 0xFFFF);

  uint16_t tenths = 0;
  CHECK(layout::quotaPercent("99.9% left", tenths) && tenths == 999);
  CHECK(layout::quotaPercent("100% left", tenths) && tenths == 1000);
  CHECK(layout::quotaPercent("37.25% left", tenths) && tenths == 372);
  CHECK(!layout::quotaPercent("100.1% left", tenths));
  CHECK(!layout::quotaPercent("Unlimited", tenths));
  CHECK(!layout::quotaPercent("12.34 USD left", tenths));

  char num[41];
  char unit[16];
  CHECK(layout::quotaBalance("12.34 USD left", num, sizeof(num), unit,
                             sizeof(unit)));
  CHECK(std::string(num) == "12.34" && std::string(unit) == "USD");
  CHECK(layout::quotaBalance("0.00 CREDITS left", num, sizeof(num), unit,
                             sizeof(unit)));
  CHECK(std::string(num) == "0.00" && std::string(unit) == "CREDITS");
  CHECK(!layout::quotaBalance("1 EUR left", num, sizeof(num), unit, sizeof(unit)));
  CHECK(!layout::quotaBalance("50.0% left", num, sizeof(num), unit, sizeof(unit)));

  CHECK(layout::zeroAmount("0") && layout::zeroAmount("0.00"));
  CHECK(!layout::zeroAmount("0.01") && !layout::zeroAmount(nullptr));
}

void testFormattersAndColors() {
  char buf[24];
  const char* unit = nullptr;

  CHECK(layout::compactNumber(0, buf, sizeof(buf), unit) &&
        std::string(buf) == "0" && std::string(unit).empty());
  CHECK(layout::compactNumber(12345, buf, sizeof(buf), unit) &&
        std::string(buf) == "1.2" && std::string(unit) == "万");
  CHECK(layout::compactNumber(100000000ULL, buf, sizeof(buf), unit) &&
        std::string(buf) == "1.0" && std::string(unit) == "亿");
  CHECK(layout::compactNumber(UINT64_MAX, buf, sizeof(buf), unit) &&
        std::string(buf) == "18446744" && std::string(unit) == "万亿");

  magpie::Snapshot big;
  big.input = big.output = big.cache = big.reason = UINT64_MAX;
  CHECK(layout::tokenTotal(big).overflow);
  CHECK(layout::compactTokenTotal(big, buf, sizeof(buf), unit));
  CHECK(std::string(buf) == "73786976" && std::string(unit) == "万亿");

  magpie::Snapshot rate;
  rate.calls = 1000;
  rate.errors = 10;
  CHECK(layout::successTenths(rate) == 990);
  rate.input = 3000;
  rate.cache = 1000;
  uint16_t hit = 0;
  CHECK(layout::cacheHitTenths(rate, hit) && hit == 250);

  layout::formatPercent(990, buf, sizeof(buf));
  CHECK(std::string(buf) == "99");
  layout::formatPercent(995, buf, sizeof(buf));
  CHECK(std::string(buf) == "99.5");

  layout::formatTtft(850, buf, sizeof(buf));
  CHECK(std::string(buf) == "850ms");
  layout::formatTtft(1250, buf, sizeof(buf));
  CHECK(std::string(buf) == "1.2s");

  layout::formatCost(1234567, buf, sizeof(buf));
  CHECK(std::string(buf) == "1.23");
  layout::formatSpeed(425, buf, sizeof(buf));
  CHECK(std::string(buf) == "42.5");

  layout::formatAge(59, buf, sizeof(buf));
  CHECK(std::string(buf) == "59s");
  layout::formatAge(60, buf, sizeof(buf));
  CHECK(std::string(buf) == "1m");
  layout::formatAge(3600, buf, sizeof(buf));
  CHECK(std::string(buf) == "1h");
  layout::formatAge(86400, buf, sizeof(buf));
  CHECK(std::string(buf) == "1d");

  char fitted[32];
  layout::fitText("12万次", fitted, sizeof(fitted), 20, [](const char* text) {
    return static_cast<int>(std::strlen(text) * 4);
  });
  CHECK(std::string(fitted) == "12~");

  CHECK(layout::signalBars(-40) == 4);
  CHECK(layout::signalBars(-50) == 3);
  CHECK(layout::signalBars(-70) == 2);
  CHECK(layout::signalBars(-80) == 1);
  CHECK(layout::signalBars(-95) == 0);

  CHECK(layout::timedPage(0, -1) == 0);
  CHECK(layout::timedPage(8000, -1) == 1);
  CHECK(layout::timedPage(32000, -1) == 4);
  CHECK(layout::timedPage(12345, 2) == 2);

  CHECK(layout::leftColor("4.0%") == layout::kAlert);
  CHECK(layout::leftColor("19.9%") == layout::kWarn);
  CHECK(layout::leftColor("68.0%") == layout::kInk);
  CHECK(layout::leftColor("0.31 USD") == layout::kInk);
}

}  // namespace

int main() {
  testGeometry();
  testParsers();
  testFormattersAndColors();
  std::cout << "PASS layout_test (" << checks << " checks)\n";
  return 0;
}
