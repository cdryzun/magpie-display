#include <magpie/config.h>
#include <magpie/http_client.h>
#include <magpie/serial_cli.h>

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

void testSplitServer() {
  char buf[64];
  const char* host = nullptr;
  uint16_t port = 0;

  std::strcpy(buf, "192.0.2.10:3470");
  CHECK(magpie::splitServer(buf, host, port));
  CHECK(std::string(host) == "192.0.2.10" && port == 3470);

  std::strcpy(buf, "adapter.local:80");
  CHECK(magpie::splitServer(buf, host, port));
  CHECK(std::string(host) == "adapter.local" && port == 80);

  for (const char* bad : {"", ":80", "host:", "host", "host:0", "host:65536",
                          "host:-1", "host:80abc", "host:+80", "host: 80"}) {
    std::strcpy(buf, bad);
    CHECK(!magpie::splitServer(buf, host, port));
  }
  CHECK(!magpie::splitServer(nullptr, host, port));
}

void testConfigSerialization() {
  magpie::Config original;
  std::strcpy(original.ssid, "LabNet");
  std::strcpy(original.password, "secret-pass");
  std::strcpy(original.server, "192.0.2.10:3470");
  std::strcpy(original.token, "0123456789abcdef");

  uint8_t blob[magpie::kConfigBlobBytes] = {};
  const size_t written =
      magpie::serializeConfig(original, blob, sizeof(blob));
  CHECK(written == magpie::kConfigWireSize);

  magpie::Config decoded;
  CHECK(magpie::deserializeConfig(blob, written, decoded));
  CHECK(std::string(decoded.ssid) == "LabNet");
  CHECK(std::string(decoded.password) == "secret-pass");
  CHECK(std::string(decoded.server) == "192.0.2.10:3470");
  CHECK(std::string(decoded.token) == "0123456789abcdef");

  // Corrupted magic rejected.
  blob[0] = 'X';
  CHECK(!magpie::deserializeConfig(blob, written, decoded));
  blob[0] = 'M';

  // Corrupted payload fails checksum.
  blob[8] ^= 0x01;
  CHECK(!magpie::deserializeConfig(blob, written, decoded));

  // Truncated buffer rejected.
  CHECK(!magpie::deserializeConfig(blob, written - 1, decoded));
}

void testSerialCli() {
  CHECK(magpie::isCommandLine("WIFI mynet mypass"));
  CHECK(magpie::isCommandLine("SRV 192.0.2.10:3470"));
  CHECK(magpie::isCommandLine("TOK deadbeef"));
  CHECK(magpie::isCommandLine("CFG"));
  CHECK(magpie::isCommandLine("SCAN"));
  CHECK(magpie::isCommandLine("PAGE 3"));
  CHECK(magpie::isCommandLine("RDTEST"));
  CHECK(!magpie::isCommandLine("{\"v\":3,\"seq\":1}"));
  CHECK(!magpie::isCommandLine(nullptr));

  auto wifi = magpie::parseCommand("WIFI HomeWiFi pass word");
  CHECK(wifi.kind == magpie::CommandKind::Wifi &&
        wifi.status == magpie::CommandStatus::Ok);
  CHECK(std::string(wifi.arg1) == "HomeWiFi");
  CHECK(std::string(wifi.arg2) == "pass word");

  CHECK(magpie::parseCommand("WIFI onlyssid").status ==
        magpie::CommandStatus::ErrorUsage);
  CHECK(magpie::parseCommand("WIFI").status ==
        magpie::CommandStatus::ErrorUsage);
  const std::string longSsid = "WIFI " + std::string(33, 'a') + " pass";
  CHECK(magpie::parseCommand(longSsid.c_str()).status ==
        magpie::CommandStatus::ErrorTooLong);

  auto srv = magpie::parseCommand("SRV 192.0.2.20:3470");
  CHECK(srv.kind == magpie::CommandKind::Server &&
        srv.status == magpie::CommandStatus::Ok);
  CHECK(std::string(srv.arg1) == "192.0.2.20:3470");
  CHECK(magpie::parseCommand("SRV badhost").status ==
        magpie::CommandStatus::ErrorUsage);

  auto tok = magpie::parseCommand("TOK 0123456789abcdef");
  CHECK(tok.kind == magpie::CommandKind::Token &&
        tok.status == magpie::CommandStatus::Ok);
  CHECK(std::string(tok.arg1) == "0123456789abcdef");
  const std::string longTok = "TOK " + std::string(65, 'f');
  CHECK(magpie::parseCommand(longTok.c_str()).status ==
        magpie::CommandStatus::ErrorTooLong);

  CHECK(magpie::parseCommand("CFG").kind == magpie::CommandKind::ConfigQuery);
  CHECK(magpie::parseCommand("SCAN").kind == magpie::CommandKind::Scan);
  CHECK(magpie::parseCommand("RDTEST").kind ==
        magpie::CommandKind::ReadbackTest);

  auto pageAuto = magpie::parseCommand("PAGE AUTO");
  CHECK(pageAuto.kind == magpie::CommandKind::Page &&
        pageAuto.status == magpie::CommandStatus::Ok && pageAuto.page == -1);
  auto pageFive = magpie::parseCommand("PAGE 5");
  CHECK(pageFive.kind == magpie::CommandKind::Page &&
        pageFive.status == magpie::CommandStatus::Ok && pageFive.page == 4);
  CHECK(magpie::parseCommand("PAGE 0").status ==
        magpie::CommandStatus::ErrorUsage);
  CHECK(magpie::parseCommand("PAGE 6").status ==
        magpie::CommandStatus::ErrorUsage);
  CHECK(magpie::parseCommand("NOOP").status == magpie::CommandStatus::Unknown);
}

struct MockClient {
  std::string data;
  size_t pos = 0;
  bool stayConnected = false;

  int read() {
    if (pos >= data.size()) return -1;
    return static_cast<unsigned char>(data[pos++]);
  }
  int available() const { return static_cast<int>(data.size() - pos); }
  bool connected() const { return stayConnected || pos < data.size(); }
};

void testHttpClient() {
  uint32_t clock = 100;
  auto now = [&]() -> uint32_t { return clock; };
  auto wait = [&](uint32_t ms) { clock += ms; };

  MockClient okClient{
      "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n\r\n{\"ok\":true}\n"};
  char line[128];
  CHECK(magpie::readResponseHeaders(okClient, line, sizeof(line), clock, now,
                                    wait));
  size_t len = 0;
  CHECK(magpie::readResponseLine(okClient, line, sizeof(line), len, clock, now,
                                 wait));
  CHECK(len == 11 && std::string(line) == "{\"ok\":true}");

  // Non-200 rejected.
  MockClient errClient{"HTTP/1.1 503 Service Unavailable\r\n\r\n"};
  CHECK(!magpie::readResponseHeaders(errClient, line, sizeof(line), clock, now,
                                     wait));

  // Slow peer that never finishes headers times out at kHttpRequestTimeoutMs.
  clock = 1000;
  MockClient stalled{"HTTP/1.0 200 OK\r\nX-Slow: yes", 0, true};
  CHECK(!magpie::readResponseHeaders(stalled, line, sizeof(line), clock, now,
                                     wait));
  CHECK(clock - 1000 >= magpie::kHttpRequestTimeoutMs);
}

}  // namespace

int main() {
  testSplitServer();
  testConfigSerialization();
  testSerialCli();
  testHttpClient();
  std::cout << "PASS serial_cli_test (" << checks << " checks)\n";
  return 0;
}
