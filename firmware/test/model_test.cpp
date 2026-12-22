#include <magpie/model.h>

#include <climits>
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

magpie::Snapshot makeSnapshot(uint32_t seq, uint32_t age, bool ok,
                              uint64_t calls) {
  magpie::Snapshot s;
  s.seq = seq;
  s.age = age;
  s.ok = ok;
  s.calls = calls;
  return s;
}

void testFreshnessAndTransitions() {
  magpie::Model model;
  CHECK(!model.hasData());
  CHECK(model.state(0) == magpie::State::Waiting);
  CHECK(std::string(magpie::stateName(model.state(0))) == "WAITING");

  // First failed frame moves Waiting -> Offline without data.
  CHECK(model.accept(makeSnapshot(1, 0, false, 100), 1000) ==
        magpie::ApplyResult::Heartbeat);
  CHECK(!model.hasData());
  CHECK(model.state(1000) == magpie::State::Offline);

  // First healthy frame -> Live.
  CHECK(model.accept(makeSnapshot(2, 5, true, 123), 2000) ==
        magpie::ApplyResult::Updated);
  CHECK(model.hasData() && model.sequence() == 2 && model.ageSeconds() == 5);
  CHECK(model.state(2000) == magpie::State::Live);
  CHECK(std::string(magpie::stateName(model.state(2000))) == "LIVE");

  // Duplicate seq is a heartbeat and does not overwrite counters.
  CHECK(model.accept(makeSnapshot(2, 8, true, 999), 3000) ==
        magpie::ApplyResult::Heartbeat);
  CHECK(model.snapshot().calls == 123 && model.ageSeconds() == 8);

  // Backwards seq (>1) within offline window is rejected.
  CHECK(model.accept(makeSnapshot(1, 0, true, 50), 4000) ==
        magpie::ApplyResult::Updated);  // seq 1 = adapter restart allowed.
  CHECK(model.accept(makeSnapshot(5, 0, true, 60), 5000) ==
        magpie::ApplyResult::Updated);
  CHECK(model.accept(makeSnapshot(3, 0, true, 70), 6000) ==
        magpie::ApplyResult::OutOfOrder);
  CHECK(model.snapshot().calls == 60);

  // Stale threshold at 60s age while frames keep arriving.
  CHECK(model.accept(makeSnapshot(6, 60, true, 61), 7000) ==
        magpie::ApplyResult::Updated);
  CHECK(model.state(7000) == magpie::State::Stale);
  CHECK(std::string(magpie::stateName(model.state(7000))) == "STALE");

  // Offline after 45s without frames.
  model.tick(7000 + magpie::kOfflineIntervalMs - 1);
  CHECK(model.state(7000 + magpie::kOfflineIntervalMs - 1) ==
        magpie::State::Stale);
  model.tick(7000 + magpie::kOfflineIntervalMs);
  CHECK(model.state(7000 + magpie::kOfflineIntervalMs) ==
        magpie::State::Offline);
  CHECK(std::string(magpie::stateName(
            model.state(7000 + magpie::kOfflineIntervalMs))) == "OFFLINE");

  // After offline timeout, older seq numbers are accepted again.
  CHECK(model.accept(makeSnapshot(3, 1, true, 88),
                     7000 + magpie::kOfflineIntervalMs + 100) ==
        magpie::ApplyResult::Updated);
  CHECK(model.snapshot().calls == 88);
}

void testMillisRollover() {
  magpie::Model model;
  const magpie::Snapshot snap = makeSnapshot(1, 0, true, 10);
  model.accept(snap, UINT32_MAX - 44999);
  model.tick(UINT32_MAX);
  CHECK(model.state(UINT32_MAX) == magpie::State::Live);
  model.tick(0);
  CHECK(model.state(0) == magpie::State::Offline);

  // Repeated rollovers keep age monotonic.
  model.tick(0x70000000U);
  model.tick(0xE0000000U);
  const uint32_t ageBefore = model.ageSeconds();
  model.tick(0x10000000U);
  CHECK(model.ageSeconds() > ageBefore);
}

void testPageSchedule() {
  magpie::PageSchedule pages;
  CHECK(!pages.visible() && !pages.poll(8000));
  pages.setVisible(true, 10000);
  CHECK(!pages.poll(17999) && pages.page() == magpie::Page::Overview);
  CHECK(pages.poll(18000) && pages.page() == magpie::Page::Tokens);
  pages.setVisible(true, 18500);  // Repeated visible preserves timer.
  CHECK(pages.poll(26000) && pages.page() == magpie::Page::Quota);
  CHECK(pages.poll(34000) && pages.page() == magpie::Page::Overview);

  pages.setVisible(false, 35000);
  CHECK(!pages.poll(100000) && pages.page() == magpie::Page::Overview);

  // Rollover handling.
  pages.setVisible(true, UINT32_MAX - 3999);
  CHECK(!pages.poll(3999));
  CHECK(pages.poll(4000) && pages.page() == magpie::Page::Tokens);

  // Extended dwell on final Providers page (5 pages, 16s last dwell).
  magpie::PageSchedule extended;
  extended.setVisible(true, 0);
  CHECK(extended.poll(32000, 5, 16000) &&
        extended.page() == magpie::Page::Providers);
  CHECK(!extended.poll(47999, 5, 16000) &&
        extended.page() == magpie::Page::Providers);
  CHECK(extended.poll(48000, 5, 16000) &&
        extended.page() == magpie::Page::Overview);
}

void testFormatCountAndBudget() {
  struct Case {
    uint64_t value;
    const char* expected;
  };
  const Case cases[] = {
      {0, "0"},
      {999, "999"},
      {1000, "1.0K"},
      {1999, "1.9K"},
      {99999, "99.9K"},
      {100000, "100K"},
      {999999, "999K"},
      {1000000, "1.0M"},
      {999999999, "999M"},
      {1000000000ULL, "1.0B"},
      {9007199254740993ULL, "9007199B"},
      {UINT64_MAX, "18446744073B"},
  };
  for (const Case& c : cases) {
    char buf[24];
    CHECK(magpie::formatCount(c.value, buf, sizeof(buf)));
    CHECK(std::string(buf) == c.expected);
  }
  char tiny[3];
  CHECK(!magpie::formatCount(1000, tiny, sizeof(tiny)) && tiny[2] == '\0');
  CHECK(!magpie::formatCount(1, nullptr, 0));

  CHECK(sizeof(magpie::LineParser) + sizeof(magpie::Model) +
            sizeof(magpie::PageSchedule) <=
        1008);
}

}  // namespace

int main() {
  testFreshnessAndTransitions();
  testMillisRollover();
  testPageSchedule();
  testFormatCountAndBudget();
  std::cout << "PASS model_test (" << checks << " checks)\n";
  return 0;
}
