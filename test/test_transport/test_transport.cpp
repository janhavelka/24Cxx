#include "EEPROM24Cxx/EEPROM24Cxx.h"
#include "MemoryBus.h"
#include "WriteProtect.h"
#include <cstdio>
#include <string>

using namespace EEPROM24Cxx;
#define CHECK(x) do { if (!(x)) { std::printf("[FAIL] transport line %d: %s\n", __LINE__, #x); return 1; } } while (false)

// Gives the next result, whatever is asked.
struct FixedBus final : testkit::I2cBus {
  testkit::I2cResult next;
  std::string asked;
  testkit::I2cResult transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t*, size_t rxSize, uint32_t limitMs) override {
    return ask(txSize && rxSize ? "writeRead" : rxSize ? "read" : "write", address, limitMs, tx ? txSize : 0, rxSize);
  }
  testkit::I2cResult probe(uint8_t address, uint32_t limitMs) override { return ask("probe", address, limitMs, 0, 0); }
  testkit::I2cReset reset(bool) override { return {testkit::I2cLines::Free, 0}; }
  testkit::I2cResult ask(const char* what, unsigned address, unsigned limitMs, size_t tx, size_t rx) {
    char text[64];
    std::snprintf(text, sizeof(text), "%s %02x %u %u %u", what, address, limitMs, static_cast<unsigned>(tx), static_cast<unsigned>(rx));
    asked = text;
    return next;
  }
};
static testkit::I2cResult result(testkit::I2cCause cause, bool sent = true, int32_t raw = 7) {
  testkit::I2cResult r;
  r.cause = cause; r.sent = sent; r.raw = raw; r.received = cause == testkit::I2cCause::Ok ? 4 : 0;
  return r;
}
static testkit::Effect reported;

// What the driver and the console learn from each answer of the shared bus.
static int adapter() {
  using testkit::Effect;
  using testkit::I2cCause;
  struct Case { I2cCause cause; bool sent; TransportCode code; WriteCommit commit; Effect effect; };
  const Case cases[] = {
      {I2cCause::Ok, true, TransportCode::OK, WriteCommit::NOT_APPLICABLE, Effect::Changed},
      {I2cCause::Nack, true, TransportCode::NACK_ADDRESS, WriteCommit::NOT_COMMITTED, Effect::None},
      {I2cCause::Timeout, true, TransportCode::TIMEOUT, WriteCommit::INDETERMINATE, Effect::Unknown},
      {I2cCause::Error, true, TransportCode::IO_ERROR, WriteCommit::INDETERMINATE, Effect::Unknown},
      {I2cCause::Error, false, TransportCode::NOT_STARTED, WriteCommit::NOT_COMMITTED, Effect::None},
  };
  FixedBus wire;
  example::MemoryBus bus(wire);
  bus.report = [](Effect effect) { reported = effect; };
  Config config;
  bus.attach(config);
  uint8_t data[4]{};
  for (const Case& c : cases) {
    wire.next = result(c.cause, c.sent);
    const auto counted = [&] { return bus.counters.writes + bus.counters.reads + bus.counters.probes; };
    const uint32_t before = counted(), failed = bus.counters.failed;
    // 0x58 to 0x5F are the Identification Page.
    const TransportResult write = config.i2cWrite(0x5F, data, 3, 50, config.i2cUser);
    CHECK(wire.asked == "write 5f 50 3 0" && write.code == c.code && write.writeCommit == c.commit && reported == c.effect);
    CHECK(write.completedTxBytes == (c.cause == I2cCause::Ok ? 3U : 0U) && write.detail == (c.cause == I2cCause::Ok ? 0 : 7));
    const TransportResult read = config.i2cWriteRead(0x50, data, 2, data, 4, 9, config.i2cUser);
    CHECK(wire.asked == "writeRead 50 9 2 4" && read.code == c.code && read.writeCommit == WriteCommit::NOT_APPLICABLE && reported == Effect::None);
    CHECK(read.completedTxBytes == (c.cause == I2cCause::Ok ? 2U : 0U) && read.completedRxBytes == (c.cause == I2cCause::Ok ? 4U : 0U));
    CHECK(config.i2cWriteRead(0x50, nullptr, 0, data, 4, 9, config.i2cUser).code == c.code && wire.asked == "read 50 9 0 4");
    const TransportResult probe = config.i2cProbe(0x50, 1, config.i2cUser);
    CHECK(wire.asked == "probe 50 1 0 0" && probe.code == c.code && probe.completedRxBytes == wire.next.received && reported == Effect::None);
    CHECK(counted() - before == (c.sent ? 4U : 0U) && bus.counters.failed - failed == (c.cause == I2cCause::Ok ? 0U : 4U));
  }
  CHECK(bus.counters.writes == 4 && bus.counters.reads == 8 && bus.counters.probes == 4 && bus.counters.late == 0);
  std::puts("[PASS] answers of the shared bus");
  return 0;
}

// ZD24C02B rev. 1.1 p. 13: WP setup and hold are 1.2 us each.
static int protectPin() {
  example::BoardProtectPin pin;
  gpio.us = 100;
  pin.begin(7);
  CHECK(gpio.pin == 7 && gpio.outputs == 1 && !gpio.wasLowAsOutput && pin.isProtected());
  CHECK(gpio.us - gpio.changedAt >= 2);
  // The call may come right after a Stop, and a Start may follow it.
  gpio.changedAt = gpio.us;
  CHECK(pin.set(false) && !pin.isProtected() && gpio.heldBefore >= 2 && gpio.us - gpio.changedAt >= 2);
  gpio.changedAt = gpio.us;
  CHECK(pin.set(true) && pin.isProtected() && gpio.heldBefore >= 2 && gpio.us - gpio.changedAt >= 2);
  gpio.isStuckLow = true;
  CHECK(!pin.set(true) && !pin.isProtected());
  std::puts("[PASS] write protect pin");
  return 0;
}

int main() { return adapter() || protectPin(); }
