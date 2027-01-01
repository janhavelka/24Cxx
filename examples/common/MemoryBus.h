// The I2C callbacks of the driver on the shared bus in testkit/. The console uses the same way for its raw transfers.
#pragma once

#include <EEPROM24Cxx/Config.h>
#include <EEPROM24Cxx/Status.h>

#include "testkit/testkit_console.h"
#include "testkit/testkit_i2c.h"

namespace example {

/// What the driver says, as answer of a row. BUSY and CANCELLED without DRIVER_ are words of the console and mean its job.
inline testkit::Result answer(const EEPROM24Cxx::Status& s) {
  using EEPROM24Cxx::Err;
  if (s.ok() || s.inProgress()) return {};
  const char* const name = s.is(Err::BUSY) ? "DRIVER_BUSY" : s.is(Err::CANCELLED) ? "DRIVER_CANCELLED" : EEPROM24Cxx::errorName(s.code);
  return {name, static_cast<int32_t>(s.code), s.detail, s.msg};
}

class MemoryBus {
 public:
  struct Counters {
    uint32_t reads = 0, writes = 0, probes = 0, failed = 0, late = 0;
  };

  explicit MemoryBus(testkit::I2cBus& bus) : bus_(bus) {}

  void attach(EEPROM24Cxx::Config& config) {
    config.i2cWrite = write;
    config.i2cWriteRead = writeRead;
    config.i2cProbe = probe;
    config.i2cUser = this;
  }

  /// txSize and rxSize 0: only the address byte.
  testkit::I2cResult transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs) {
    using testkit::Effect;
    const bool isWrite = txSize && !rxSize;
    const testkit::I2cResult r = txSize || rxSize ? bus_.transfer(address, tx, txSize, rx, rxSize, limitMs) : bus_.probe(address, limitMs);
    if (r.sent) ++(isWrite ? counters.writes : rxSize ? counters.reads : counters.probes);
    if (!r.ok()) ++counters.failed;
    if (r.late) ++counters.late;
    if (report) report(!isWrite || r.noEffect() ? Effect::None : r.ok() ? Effect::Changed : Effect::Unknown);
    return r;
  }
  testkit::I2cReset reset() { return bus_.reset(); }

  Counters counters;
  void (*report)(testkit::Effect effect) = nullptr;  // after every transfer

 private:
  using Result = EEPROM24Cxx::TransportResult;
  using Commit = EEPROM24Cxx::WriteCommit;

  static Result answer(const testkit::I2cResult& r, size_t txSize, Commit failed) {
    using Code = EEPROM24Cxx::TransportCode;
    using testkit::I2cCause;
    if (r.ok()) return Result::Ok(txSize, r.received);
    const Code code = !r.sent                       ? Code::NOT_STARTED
                      : r.cause == I2cCause::Nack    ? Code::NACK_ADDRESS
                      : r.cause == I2cCause::Timeout ? Code::TIMEOUT
                                                     : Code::IO_ERROR;
    return Result::Error(code, r.raw, failed);
  }
  static Result write(uint8_t address, const uint8_t* data, size_t size, uint32_t limitMs, void* user) {
    const testkit::I2cResult r = static_cast<MemoryBus*>(user)->transfer(address, data, size, nullptr, 0, limitMs);
    return answer(r, size, r.noEffect() ? Commit::NOT_COMMITTED : Commit::INDETERMINATE);
  }
  static Result writeRead(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs, void* user) {
    return answer(static_cast<MemoryBus*>(user)->transfer(address, tx, txSize, rx, rxSize, limitMs), txSize, Commit::NOT_APPLICABLE);
  }
  // Only NACK_ADDRESS means that the memory still writes. Every other error ends the polling.
  static Result probe(uint8_t address, uint32_t limitMs, void* user) {
    return answer(static_cast<MemoryBus*>(user)->transfer(address, nullptr, 0, nullptr, 0, limitMs), 0, Commit::NOT_APPLICABLE);
  }

  testkit::I2cBus& bus_;
};

}  // namespace example
