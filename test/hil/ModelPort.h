// A console as a program on stdin and stdout, with a memory model that has its own clock. The hardware test runner starts it.
#pragma once

#include <cstdio>
#include <string>

#include "../support/MemoryModel.h"
#include "testkit/testkit_program.h"

/// Waits for the memory take no real time, so a run on the PC is short, but the times that the console shows are right.
/// Waits for the next command do, or a transfer by hand would reach its limit before the command is there. No transfer for
/// 20 ms is such a wait, because a write cycle in the tests takes at most 10.
class ModelPort : public testkit::ProgramPort {
 public:
  explicit ModelPort(MemoryModel& chip) : chip_(chip) {}
  uint32_t now() override { return static_cast<uint32_t>(chip_.us / 1000); }
  void sleep() override {
    chip_.us += 1000;
    quiet_ = chip_.transfers == seen_ ? quiet_ + 1 : 0;
    if (quiet_ > 20 || ++pauses_ % 64 == 0) waitForLine();  // the second one: a long job can be cancelled
    seen_ = chip_.transfers;
  }
  size_t write(const char* data, size_t size) override {
    for (size_t i = 0; i < size; ++i) {
      line_ += data[i];
      if (data[i] == '\n') say();
    }
    return size;
  }

  std::string oldText, newText;  // each record says the new one instead, with a right checksum

 protected:
  /// For faults in what the console says. False: nothing of the line arrives.
  virtual bool arrives(std::string&) { return true; }

 private:
  void say() {
    const size_t at = oldText.empty() ? std::string::npos : line_.find(oldText), sum = line_.rfind(" *");
    if (at < sum && sum != std::string::npos) {
      std::string text = line_.substr(0, sum).replace(at, oldText.size(), newText);
      char checksum[16];
      std::snprintf(checksum, sizeof(checksum), " *%08x\n", static_cast<unsigned>(testkit::crc32(0, text)));
      line_ = text + checksum;
    }
    if (arrives(line_)) ProgramPort::write(line_.data(), line_.size());
    std::fflush(stdout);
    line_.clear();
  }

  MemoryModel& chip_;
  unsigned seen_ = 0, quiet_ = 0, pauses_ = 0;
  std::string line_;
};
