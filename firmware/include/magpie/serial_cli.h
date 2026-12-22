#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "config.h"

namespace magpie {

enum class CommandKind : uint8_t {
  Unknown,
  Wifi,
  Server,
  Token,
  ConfigQuery,
  Scan,
  Page,
  ReadbackTest
};

enum class CommandStatus : uint8_t { Ok, ErrorUsage, ErrorTooLong, Unknown };

struct ParsedCommand {
  CommandKind kind = CommandKind::Unknown;
  CommandStatus status = CommandStatus::Unknown;
  char arg1[80] = {};
  char arg2[65] = {};
  int8_t page = -1;
};

// Returns true when line starts with a known provisioning/diagnostic verb.
inline bool isCommandLine(const char* line) {
  if (line == nullptr) return false;
  return strncmp(line, "WIFI ", 5) == 0 || strcmp(line, "WIFI") == 0 ||
         strncmp(line, "SRV ", 4) == 0 || strcmp(line, "SRV") == 0 ||
         strncmp(line, "TOK ", 4) == 0 || strcmp(line, "TOK") == 0 ||
         strncmp(line, "PAGE ", 5) == 0 || strcmp(line, "PAGE") == 0 ||
         strcmp(line, "CFG") == 0 || strcmp(line, "SCAN") == 0 ||
         strcmp(line, "RDTEST") == 0;
}

inline ParsedCommand parseCommand(const char* line) {
  ParsedCommand cmd;
  if (line == nullptr) return cmd;

  if (strncmp(line, "WIFI ", 5) == 0 || strcmp(line, "WIFI") == 0) {
    cmd.kind = CommandKind::Wifi;
    if (line[4] != ' ') {
      cmd.status = CommandStatus::ErrorUsage;
      return cmd;
    }
    const char* rest = line + 5;
    const char* sep = strchr(rest, ' ');
    if (sep == nullptr || sep == rest) {
      cmd.status = CommandStatus::ErrorUsage;
      return cmd;
    }
    const size_t ssidLen = static_cast<size_t>(sep - rest);
    const char* pass = sep + 1;
    const size_t passLen = strlen(pass);
    if (ssidLen >= sizeof(Config::ssid) || passLen >= sizeof(Config::password)) {
      cmd.status = CommandStatus::ErrorTooLong;
      return cmd;
    }
    memcpy(cmd.arg1, rest, ssidLen);
    cmd.arg1[ssidLen] = '\0';
    memcpy(cmd.arg2, pass, passLen + 1);
    cmd.status = CommandStatus::Ok;
    return cmd;
  }

  if (strncmp(line, "SRV ", 4) == 0 || strcmp(line, "SRV") == 0) {
    cmd.kind = CommandKind::Server;
    if (line[3] != ' ') {
      cmd.status = CommandStatus::ErrorUsage;
      return cmd;
    }
    const char* addr = line + 4;
    const size_t addrLen = strlen(addr);
    if (addrLen >= sizeof(Config::server)) {
      cmd.status = CommandStatus::ErrorTooLong;
      return cmd;
    }
    char scratch[sizeof(Config::server)];
    memcpy(scratch, addr, addrLen + 1);
    const char* host = nullptr;
    uint16_t port = 0;
    if (!splitServer(scratch, host, port)) {
      cmd.status = CommandStatus::ErrorUsage;
      return cmd;
    }
    memcpy(cmd.arg1, addr, addrLen + 1);
    cmd.status = CommandStatus::Ok;
    return cmd;
  }

  if (strncmp(line, "TOK ", 4) == 0 || strcmp(line, "TOK") == 0) {
    cmd.kind = CommandKind::Token;
    if (line[3] != ' ') {
      cmd.status = CommandStatus::ErrorUsage;
      return cmd;
    }
    const char* token = line + 4;
    const size_t tokLen = strlen(token);
    if (tokLen >= sizeof(Config::token)) {
      cmd.status = CommandStatus::ErrorTooLong;
      return cmd;
    }
    memcpy(cmd.arg1, token, tokLen + 1);
    cmd.status = CommandStatus::Ok;
    return cmd;
  }

  if (strcmp(line, "CFG") == 0) {
    cmd.kind = CommandKind::ConfigQuery;
    cmd.status = CommandStatus::Ok;
    return cmd;
  }

  if (strcmp(line, "SCAN") == 0) {
    cmd.kind = CommandKind::Scan;
    cmd.status = CommandStatus::Ok;
    return cmd;
  }

  if (strncmp(line, "PAGE ", 5) == 0 || strcmp(line, "PAGE") == 0) {
    cmd.kind = CommandKind::Page;
    if (line[4] != ' ') {
      cmd.status = CommandStatus::ErrorUsage;
      return cmd;
    }
    const char* value = line + 5;
    if (strcmp(value, "AUTO") == 0) {
      cmd.page = -1;
      cmd.status = CommandStatus::Ok;
    } else if (value[0] >= '1' && value[0] <= '5' && value[1] == '\0') {
      cmd.page = static_cast<int8_t>(value[0] - '1');
      cmd.status = CommandStatus::Ok;
    } else {
      cmd.status = CommandStatus::ErrorUsage;
    }
    return cmd;
  }

  if (strcmp(line, "RDTEST") == 0) {
    cmd.kind = CommandKind::ReadbackTest;
    cmd.status = CommandStatus::Ok;
    return cmd;
  }

  return cmd;
}

}  // namespace magpie
