// A console that the boards get, with a memory model and a serial port on the PC.
#pragma once

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "MemoryModel.h"

struct HostPort final : testkit::Port {
  explicit HostPort(MemoryModel& given) : chip(given) {
    framework = "host";
    frameworkVersion = "1.0";
    target = "pc";
    for (size_t i = 0; i < 6; ++i) board[i] = "a1b2c3"[i];
  }
  int read() override {
    if (isClosed) return isClosed = false, GONE;
    if (at == in.size()) return NONE;
    return static_cast<unsigned char>(in[at++]);
  }
  size_t write(const char* data, size_t size) override { return out.append(data, size), size; }
  uint32_t now() override { return static_cast<uint32_t>(chip.us / 1000); }
  void sleep() override { chip.us += 1000; }
  uint32_t random() override { return 0x5c1f09ae; }

  MemoryModel& chip;
  std::string in, out;
  size_t at = 0;
  bool isClosed = false;
};
using Keys = std::map<std::string, std::string>;
/// The records of one request.
struct Answer {
  /// Row n, or an empty one.
  struct Rows : std::vector<Keys> {
    Keys row(size_t n) const { return n < size() ? (*this)[n] : Keys{}; }
    std::string at(size_t n, const char* key) const { return row(n)[key]; }
  } rows;
  Keys done;
  std::string at(const char* key) const { return done.count(key) ? done.at(key) : ""; }
  bool is(const char* code, const char* effect = "none") const { return at("code") == code && at("effect") == effect; }
};

struct ConsoleRig {
  MemoryModel chip;
  HostPort port{chip};
  void (*const poll)();
  unsigned number = 0;

  ConsoleRig(EEPROM24Cxx::DeviceVariant part, void (*turn)()) : chip(part), poll(turn) { chip.us = 1000000; }
  /// Turns until nothing comes any more.
  void rest() {
    for (int quiet = 0; quiet < 300; ++quiet) {
      const size_t before = port.out.size() + port.at;
      poll();
      if (port.out.size() + port.at != before) quiet = 0;
    }
  }
  /// What people type and see, without colour and prompt.
  std::string type(const std::string& lines) {
    const size_t before = port.out.size();
    port.in += lines;
    rest();
    std::string text;
    for (size_t i = before; i < port.out.size(); ++i) {
      const char c = port.out[i];
      if (c == '\x1b') i = port.out.find('m', i);
      else if (c != '\r') text += c;
    }
    return text;
  }
  /// Puts a request into the input. Good for a chip hook too.
  void send(const std::string& command) {
    const std::string body = "@" + std::to_string(++number) + " 5c1f09ae " + command;
    char sum[16];
    std::snprintf(sum, sizeof(sum), " *%08x\n", static_cast<unsigned>(testkit::crc32(0, body)));
    port.in += body + sum;
  }
  /// The answer to the request, also if others came during the job.
  Answer ask(const std::string& command) {
    const size_t before = port.out.size();
    send(command);
    return after(before, number);
  }
  Answer after(size_t before, unsigned request) {
    rest();
    Answer answer;
    for (const Keys& record : records(before)) {
      if (record.at("req") != std::to_string(request)) continue;
      if (record.at("type") == "row") answer.rows.push_back(record);
      if (record.at("type") == "done") answer.done = record;
    }
    return answer;
  }
  std::vector<Keys> records(size_t from) const {
    std::vector<Keys> all;
    for (size_t at = from; at < port.out.size();) {
      const size_t end = port.out.find('\n', at);
      const std::string line = port.out.substr(at, end - at);
      at = end == std::string::npos ? port.out.size() : end + 1;
      if (line.compare(0, 4, "@R1 ") != 0) continue;
      const size_t star = line.rfind(" *");
      char sum[16];
      std::snprintf(sum, sizeof(sum), "%08x", static_cast<unsigned>(testkit::crc32(0, line.substr(0, star))));
      if (line.compare(star + 2, 8, sum) != 0) std::printf("[FAIL] checksum of a record\n"), std::exit(1);
      Keys keys;
      for (size_t word = 4; word < star;) {
        const size_t next = std::min(line.find(' ', word), star), equal = line.find('=', word);
        keys[line.substr(word, equal - word)] = line.substr(equal + 1, next - equal - 1);
        word = next + 1;
      }
      all.push_back(keys);
    }
    return all;
  }
};
