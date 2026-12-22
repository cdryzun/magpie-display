#include <magpie/protocol.h>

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

const std::string kValidV1 =
    "{\"v\":1,\"seq\":42,\"age\":5,\"ok\":true,\"calls\":1000,\"errors\":10,"
    "\"input\":4000,\"output\":3000,\"cache\":2000,\"reason\":1000,"
    "\"ttft\":123,\"quota\":\"50.0% left\",\"scope\":\"today\"}";

const std::string kValidV3 =
    "{\"v\":3,\"seq\":7,\"age\":2,\"ok\":true,\"calls\":9007199254740993,"
    "\"errors\":2,\"input\":1000,\"output\":200,\"cache\":500,\"reason\":50,"
    "\"ttft\":1200,\"quota\":\"80.0% left\",\"scope\":\"provider/weekly\","
    "\"cost_usd_micros\":1234567,\"retries\":4,\"sessions\":8,\"unpriced\":2,"
    "\"speed_tenths\":500,\"timed\":90}";

void testV1AndV3Valid() {
  magpie::Snapshot snap;
  CHECK(magpie::parseSnapshot(kValidV1.data(), kValidV1.size(), snap) ==
        magpie::ParseResult::Valid);
  CHECK(snap.seq == 42 && snap.age == 5 && snap.ok);
  CHECK(snap.calls == 1000 && snap.errors == 10 && snap.ttft == 123);
  CHECK(!snap.details);
  CHECK(std::string(snap.quota) == "50.0% left");
  CHECK(std::string(snap.scope) == "today");

  CHECK(magpie::parseSnapshot(kValidV3.data(), kValidV3.size(), snap) ==
        magpie::ParseResult::Valid);
  CHECK(snap.details && snap.calls == 9007199254740993ULL);
  CHECK(snap.costMicros == 1234567 && snap.retries == 4 && snap.sessions == 8);
  CHECK(snap.unpriced == 2 && snap.speedTenths == 500 && snap.timed == 90);
}

void testRejectsInvalidFrames() {
  magpie::Snapshot original;
  CHECK(magpie::parseSnapshot(kValidV1.data(), kValidV1.size(), original) ==
        magpie::ParseResult::Valid);

  auto mustReject = [&](const std::string& frame,
                        magpie::ParseResult expected =
                            magpie::ParseResult::Invalid) {
    magpie::Snapshot out = original;
    CHECK(magpie::parseSnapshot(frame.data(), frame.size(), out) == expected);
    // Output must remain untouched on error.
    CHECK(out.seq == original.seq && out.calls == original.calls);
  };

  mustReject("");
  mustReject("{}");
  mustReject(kValidV1 + " trailing");
  mustReject(kValidV1 + "{}");

  // Wrong protocol version.
  std::string badVersion = kValidV1;
  badVersion.replace(badVersion.find("\"v\":1"), 5, "\"v\":2");
  mustReject(badVersion);

  // errors > calls.
  std::string badErrors = kValidV1;
  badErrors.replace(badErrors.find("\"errors\":10"), 11, "\"errors\":1001");
  mustReject(badErrors);

  // Negative integer or leading zero.
  std::string negAge = kValidV1;
  negAge.replace(negAge.find("\"age\":5"), 7, "\"age\":-1");
  mustReject(negAge);

  std::string leadingZero = kValidV1;
  leadingZero.replace(leadingZero.find("\"age\":5"), 7, "\"age\":05");
  mustReject(leadingZero);

  // Null field in v3.
  std::string nullTimed = kValidV3;
  nullTimed.replace(nullTimed.find("\"timed\":90"), 10, "\"timed\":null");
  mustReject(nullTimed);

  // Non-ASCII character in string.
  std::string nonAscii = kValidV1;
  nonAscii.replace(nonAscii.find("today"), 5, "今");
  mustReject(nonAscii);

  // Quota > 40 chars or scope > 32 chars.
  std::string longQuota = kValidV1;
  longQuota.replace(longQuota.find("50.0% left"), 10, std::string(41, 'a'));
  mustReject(longQuota);

  std::string longScope = kValidV1;
  longScope.replace(longScope.find("today"), 5, std::string(33, 'b'));
  mustReject(longScope);

  // Oversized frame (>= kMaxFrameBytes).
  std::string huge(magpie::kMaxFrameBytes, ' ');
  mustReject(huge, magpie::ParseResult::Oversized);

  // Null pointer rejected.
  magpie::Snapshot untouched = original;
  CHECK(magpie::parseSnapshot(nullptr, 10, untouched) ==
        magpie::ParseResult::Invalid);
}

void testLineParserFraming() {
  magpie::LineParser parser;
  magpie::Snapshot snap;

  // Partial bytes yield None until LF.
  for (size_t i = 0; i < kValidV1.size(); ++i) {
    CHECK(parser.feed(kValidV1[i], snap) == magpie::ParseResult::None);
  }
  CHECK(parser.feed('\r', snap) == magpie::ParseResult::None);
  CHECK(parser.feed('\n', snap) == magpie::ParseResult::Valid);
  CHECK(snap.seq == 42);

  // Oversized line discards until LF and recovers cleanly on the next line.
  for (size_t i = 0; i < magpie::kMaxFrameBytes + 20; ++i) {
    CHECK(parser.feed('x', snap) == magpie::ParseResult::None);
  }
  CHECK(parser.feed('\n', snap) == magpie::ParseResult::Oversized);

  for (char ch : kValidV3) {
    CHECK(parser.feed(ch, snap) == magpie::ParseResult::None);
  }
  CHECK(parser.feed('\n', snap) == magpie::ParseResult::Valid);
  CHECK(snap.seq == 7 && snap.details);
}

}  // namespace

int main() {
  testV1AndV3Valid();
  testRejectsInvalidFrames();
  testLineParserFraming();
  std::cout << "PASS protocol_test (" << checks << " checks)\n";
  return 0;
}
