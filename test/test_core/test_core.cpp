#include "EEPROM24Cxx/EEPROM24Cxx.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <type_traits>
#include <vector>

namespace e = EEPROM24Cxx;
static_assert(!std::is_copy_constructible<e::EEPROM24Cxx>::value, "Driver state must not alias");
static int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::printf("[FAIL] %s:%d %s\n", __func__, __LINE__, #expr); ++failures; return; } } while (false)

// Silicon model wraps page writes and bank-local read pointers. Crossing those
// boundaries in the driver therefore corrupts the independently modeled data.
struct Bus {
  struct Frame { uint8_t slave; uint32_t address; size_t length; char op; };
  e::Geometry geometry = e::geometryFor(e::DeviceVariant::ZETTA_ZD24C02B);
  std::vector<uint8_t> memory = std::vector<uint8_t>(524288, 0xFF);
  std::vector<Frame> frames;
  uint32_t ms = 0, busyUntil = 0, callbackAdvance = 0, observedTimeout = 0, pointer = 0;
  uint32_t probeReturnDelay = 0; // Time between the answer on the bus and the callback's return.
  uint32_t clockStep = 1, clockOrigin = 0;
  bool busy = false;
  unsigned calls = 0, writes = 0, reads = 0, probes = 0, failAt = 0;
  bool failAll = false, acceptFailedWrite = false, writeProtected = false;
  e::TransportResult failure = e::TransportResult::Error(e::TransportCode::TIMEOUT, 77);
  bool ready() { if (busy && (ms - busyUntil) < 0x80000000UL) busy = false; return !busy; }
  bool failing() const { return failAll || (failAt && failAt == calls); }
  uint32_t address(uint8_t slave, const uint8_t* tx) const {
    const uint32_t bank = (static_cast<uint32_t>(slave) >> geometry.bankAddressShift) &
        ((uint32_t{1} << geometry.bankAddressBits) - uint32_t{1});
    const uint32_t word = geometry.wordAddressBytes == 1 ? tx[0] : (static_cast<uint32_t>(tx[0]) << 8U) | tx[1];
    return (bank << (8U * geometry.wordAddressBytes)) | word;
  }
  static uint32_t clock(void* p) { auto& b = *static_cast<Bus*>(p); return b.ms - (b.ms - b.clockOrigin) % b.clockStep; }
  static e::TransportResult write(uint8_t slave, const uint8_t* tx, size_t length, uint32_t timeout, void* p) {
    auto& b = *static_cast<Bus*>(p); ++b.calls; ++b.writes; b.observedTimeout = timeout; b.ms += b.callbackAdvance;
    if (!b.ready()) return e::TransportResult::Error(e::TransportCode::NACK_ADDRESS, 0, e::WriteCommit::NOT_COMMITTED);
    if (length <= b.geometry.wordAddressBytes || !timeout) return e::TransportResult::Error(e::TransportCode::IO_ERROR);
    const uint32_t a = b.address(slave, tx); const size_t n = length - b.geometry.wordAddressBytes;
    b.frames.push_back({slave, a, n, 'w'});
    if (!b.failing() || b.acceptFailedWrite) {
      if (!b.writeProtected) {
        const uint32_t pageStart = a - a % b.geometry.pageSizeBytes;
        for (size_t i = 0; i < n; ++i)
          b.memory[pageStart + static_cast<uint32_t>((a + i) % b.geometry.pageSizeBytes)] = tx[b.geometry.wordAddressBytes + i];
      }
      b.busy = true; b.busyUntil = b.ms + b.geometry.writeCycleMs;
      b.pointer = a - a % b.geometry.pageSizeBytes + static_cast<uint32_t>((a + n) % b.geometry.pageSizeBytes);
    }
    return b.failing() ? b.failure : e::TransportResult::Ok(length, 0);
  }
  static e::TransportResult read(uint8_t slave, const uint8_t* tx, size_t txLen, uint8_t* rx, size_t n, uint32_t timeout, void* p) {
    auto& b = *static_cast<Bus*>(p); ++b.calls; ++b.reads; b.observedTimeout = timeout; b.ms += b.callbackAdvance;
    if (!b.ready()) return e::TransportResult::Error(e::TransportCode::NACK_ADDRESS);
    if ((txLen != 0 && txLen != b.geometry.wordAddressBytes) || !n || !timeout || (txLen == 0 && tx))
      return e::TransportResult::Error(e::TransportCode::IO_ERROR);
    const uint32_t bankSize = std::min(uint32_t{1} << (8U * b.geometry.wordAddressBytes), b.geometry.capacityBytes);
    const uint32_t bank = (static_cast<uint32_t>(slave) >> b.geometry.bankAddressShift) &
        ((uint32_t{1} << b.geometry.bankAddressBits) - uint32_t{1});
    const uint32_t a = txLen ? b.address(slave, tx) : bank * bankSize + b.pointer % bankSize;
    b.frames.push_back({slave, a, n, txLen ? 'r' : 'c'});
    if (b.failing()) { std::fill(rx, rx + n, 0xAB); return b.failure; }
    const uint32_t bankStart = a - a % bankSize;
    for (size_t i = 0; i < n; ++i) rx[i] = b.memory[bankStart + static_cast<uint32_t>((a + i) % bankSize)];
    b.pointer = bankStart + static_cast<uint32_t>((a + n) % bankSize);
    return e::TransportResult::Ok(txLen, n);
  }
  static e::TransportResult probe(uint8_t slave, uint32_t timeout, void* p) {
    auto& b = *static_cast<Bus*>(p); ++b.calls; ++b.probes; b.observedTimeout = timeout; b.ms += b.callbackAdvance;
    b.frames.push_back({slave, 0, 0, 'p'});
    const bool ready = b.ready(); b.ms += b.probeReturnDelay;
    if (b.failing()) return b.failure;
    return ready ? e::TransportResult::Ok(0, 0) : e::TransportResult::Error(e::TransportCode::NACK_ADDRESS, 0, e::WriteCommit::NOT_COMMITTED);
  }
  e::Config config(e::DeviceVariant variant = e::DeviceVariant::ZETTA_ZD24C02B) {
    geometry = e::geometryFor(variant); e::Config c; c.variant = variant;
    c.i2cWrite = write; c.i2cWriteRead = read; c.i2cUser = this; c.nowMs = clock; c.timeUser = this; return c;
  }
};
static e::TransferResult finish(e::EEPROM24Cxx& d, Bus& b, size_t budget = 1) {
  for (unsigned i = 0; i < 200000 && d.settingsSnapshot().transferActive; ++i) {
    const auto calls = b.calls; d.poll(b.ms, budget);
    if (b.calls - calls > budget) { std::printf("[FAIL] callback budget\n"); ++failures; break; }
    ++b.ms;
  }
  e::TransferResult r;
  if (!d.takeResult(r).ok()) { std::printf("[FAIL] no completion\n"); ++failures; }
  return r;
}
static void lifecycleAndValidation() {
  Bus b; e::EEPROM24Cxx d; uint8_t data[4] = {};
  CHECK(d.state() == e::DriverState::UNINIT); CHECK(d.startRead(0, data, 1).is(e::Err::NOT_INITIALIZED));
  auto c = b.config(); CHECK(d.bind(c).ok()); CHECK(b.calls == 0); auto s = d.settingsSnapshot();
  CHECK(s.variant == e::DeviceVariant::ZETTA_ZD24C02B && s.capacityBytes == 256 && s.pageSizeBytes == 8);
  CHECK(s.maxWriteDataBytes == 8 && s.wordAddressBytes == 1 && s.writeCycleMs == 5);
  CHECK(d.startRead(255, data, 2).is(e::Err::ADDRESS_OUT_OF_RANGE));
  CHECK(d.startRead(UINT32_MAX, data, 1).is(e::Err::ADDRESS_OUT_OF_RANGE));
  CHECK(d.startRead(1, data, std::numeric_limits<size_t>::max()).is(e::Err::ADDRESS_OUT_OF_RANGE));
  CHECK(d.startWrite(0, nullptr, 1).is(e::Err::INVALID_PARAM));
  CHECK(d.startRead(0, data, 1, 0x80000000UL).is(e::Err::INVALID_PARAM)); CHECK(b.calls == 0);
  c.i2cWrite = nullptr; CHECK(d.bind(c).is(e::Err::INVALID_CONFIG));
  CHECK(d.isBound()); CHECK(d.probe().ok()); CHECK(b.calls == 1 && d.settingsSnapshot().totalSuccess == 0);
  CHECK(d.startRead(256, nullptr, 0).ok()); CHECK(d.startRead(0, data, 1).is(e::Err::BUSY));
  e::TransferResult r; CHECK(d.takeResult(r).ok()); CHECK(r.state == e::TransferState::SUCCEEDED);
  r.address = 99; CHECK(d.takeResult(r).is(e::Err::NO_RESULT)); CHECK(r.address == 99);
  CHECK(d.startRead(0, data, 1).ok()); CHECK(d.bind(b.config()).is(e::Err::BUSY));
  const auto before = b.calls; d.end(); CHECK(b.calls == before && !d.isBound());
  CHECK(d.bind(b.config()).is(e::Err::BUSY)); CHECK(d.takeResult(r).ok() && r.state == e::TransferState::CANCELLED);
  CHECK(d.bind(b.config()).ok());
}
static void geometryValidation() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(e::DeviceVariant::C16); c.i2cAddress = 0x51;
  CHECK(d.bind(c).is(e::Err::INVALID_CONFIG)); c = b.config(e::DeviceVariant::MICROCHIP_24LC1025); c.i2cAddress = 0x54;
  CHECK(d.bind(c).is(e::Err::INVALID_CONFIG)); c.i2cAddress = 0x53; CHECK(d.bind(c).ok());
  c.variant = e::DeviceVariant::CUSTOM; c.customGeometry = {256, 16, 1, 0, 0, 10}; c.writeCycleMs = 5;
  CHECK(d.bind(c).is(e::Err::INVALID_CONFIG)); c.writeCycleMs = 10; CHECK(d.bind(c).ok());
  CHECK(d.settingsSnapshot().pageSizeBytes == 16); c.customGeometry.bankAddressBits = 1;
  CHECK(d.bind(c).is(e::Err::INVALID_CONFIG)); c.customGeometry = {256, 7, 1, 0, 0, 5};
  CHECK(d.bind(c).is(e::Err::INVALID_CONFIG)); c.customGeometry = {256, 8, 3, 0, 0, 5};
  CHECK(d.bind(c).is(e::Err::INVALID_CONFIG)); c = b.config(e::DeviceVariant::C32); c.maxTxBytes = 2;
  CHECK(d.bind(c).is(e::Err::INVALID_CONFIG)); c.maxTxBytes = 3; c.maxRxBytes = 0;
  CHECK(d.bind(c).is(e::Err::INVALID_CONFIG)); c = b.config(); c.variant = static_cast<e::DeviceVariant>(255);
  CHECK(d.bind(c).is(e::Err::INVALID_CONFIG)); CHECK(b.calls == 0);
}
static void pagesAndAllPresets() {
  for (unsigned variant = 0; variant <= static_cast<unsigned>(e::DeviceVariant::ST_M24M01); ++variant) {
    Bus b; e::EEPROM24Cxx d; auto c = b.config(static_cast<e::DeviceVariant>(variant)); c.maxTxBytes = 7; c.maxRxBytes = 3;
    CHECK(d.bind(c).ok()); uint8_t data[37], out[37] = {};
    for (size_t i = 0; i < sizeof(data); ++i) data[i] = static_cast<uint8_t>(i * 13 + 7);
    const uint32_t start = b.geometry.pageSizeBytes - 2U;
    CHECK(d.startWrite(start, data, sizeof(data), true).ok()); CHECK(b.calls == 0); auto r = finish(d, b, 4);
    CHECK(r.status.ok() && r.bytesAccepted == sizeof(data) && r.bytesCompleted == sizeof(data));
    CHECK(r.bytesVerified == sizeof(data) && r.match && r.writeCommit == e::WriteCommit::VERIFIED);
    CHECK(std::equal(data, data + sizeof(data), b.memory.begin() + start));
    for (const auto& f : b.frames) if (f.op == 'w') {
      CHECK(f.length + b.geometry.wordAddressBytes <= c.maxTxBytes);
      CHECK(f.address / b.geometry.pageSizeBytes == (f.address + f.length - 1) / b.geometry.pageSizeBytes);
    }
    CHECK(d.startRead(start, out, sizeof(out)).ok()); r = finish(d, b, 2);
    CHECK(r.status.ok() && std::equal(data, data + sizeof(data), out)); CHECK(b.observedTimeout == c.i2cTimeoutMs);
  }
}
static void bankBoundaries() {
  struct Case { e::DeviceVariant v; uint32_t boundary; uint8_t upperSlave; };
  const Case cases[] = {{e::DeviceVariant::C04, 256, 0x51}, {e::DeviceVariant::C08, 768, 0x53},
    {e::DeviceVariant::C16, 1792, 0x57}, {e::DeviceVariant::MICROCHIP_24LC1025, 65536, 0x54}, {e::DeviceVariant::ST_M24M01, 65536, 0x51}};
  for (const auto& item : cases) {
    Bus b; e::EEPROM24Cxx d; CHECK(d.bind(b.config(item.v)).ok()); uint8_t data[20];
    for (size_t i = 0; i < sizeof(data); ++i) data[i] = static_cast<uint8_t>(i);
    CHECK(d.startWrite(item.boundary - 4, data, sizeof(data), true).ok()); auto r = finish(d, b); CHECK(r.status.ok());
    bool seen = false;
    for (const auto& f : b.frames) {
      if (f.address >= item.boundary && f.slave == item.upperSlave) seen = true;
      const uint32_t bank = uint32_t{1} << (8U * b.geometry.wordAddressBytes);
      CHECK(f.address / bank == (f.address + f.length - 1) / bank);
    }
    CHECK(seen);
  }
}
static void timingAndAckPolling() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.i2cProbe = Bus::probe;
  CHECK(d.bind(c).ok()); uint8_t bytes[10] = {}; CHECK(d.startWrite(0, bytes, sizeof(bytes)).ok());
  CHECK(d.poll(0).inProgress()); CHECK(b.writes == 1 && b.probes == 0);
  CHECK(d.transferSnapshot().bytesAccepted == 8 && d.transferSnapshot().bytesCompleted == 0);
  b.ms = 1; CHECK(d.poll(b.ms, 50).inProgress()); CHECK(b.probes == 1 && b.writes == 1);
  auto s = d.settingsSnapshot(); CHECK(s.writeBusyPolls == 1 && s.totalFailures == 0 && s.totalSuccess == 1);
  b.ms = 5; CHECK(d.poll(b.ms).inProgress()); CHECK(b.probes == 2 && b.writes == 1);
  CHECK(d.transferSnapshot().bytesCompleted == 8); auto r = finish(d, b); CHECK(r.status.ok() && b.writes == 2);
  CHECK(d.settingsSnapshot().totalFailures == 0);
  Bus slow; e::EEPROM24Cxx timer; auto tc = slow.config(); tc.nowMs = nullptr; tc.i2cTimeoutMs = 50;
  slow.callbackAdvance = 50; CHECK(timer.bind(tc).ok()); CHECK(timer.startWrite(0, bytes, 1).ok());
  CHECK(timer.poll(0).inProgress()); CHECK(slow.ms == 50 && timer.settingsSnapshot().writeReadyAtMs == 6);
  timer.tick(50); CHECK(timer.settingsSnapshot().writeReadyAtMs == 56); // Counts from the first time after the write.
  timer.tick(55); CHECK(timer.settingsSnapshot().writeCyclePending); CHECK(timer.poll(56).ok());
  CHECK(timer.takeResult(r).ok()); CHECK(r.bytesCompleted == 1 && slow.calls == 1);
  CHECK(timer.startRead(0, bytes, 1, 1).is(e::Err::INVALID_CONFIG)); CHECK(slow.calls == 1);
  // A single poll can complete an ACK and start another write. The time of this
  // poll is older than both writes and must not start the wait.
  Bus multi; e::EEPROM24Cxx md; auto mc = multi.config(); mc.nowMs = nullptr; mc.i2cProbe = Bus::probe;
  multi.callbackAdvance = 10; CHECK(md.bind(mc).ok()); CHECK(md.startWrite(0, bytes, sizeof(bytes)).ok());
  CHECK(md.poll(0, 3).inProgress()); CHECK(multi.writes == 2 && multi.probes == 1);
  CHECK(md.settingsSnapshot().writeReadyAtMs == 6); r = finish(md, multi); CHECK(r.status.ok());
}
static void clocklessWaitStartsAfterWrite() {
  uint8_t byte = 0x5A; e::TransferResult r;
  // The task is stopped for 10 ms between its clock reading and the bus: STOP comes at 10 ms, not at 0.
  for (const bool ended : {false, true}) {
    Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.nowMs = nullptr; c.i2cTimeoutMs = 1; b.callbackAdvance = 10;
    CHECK(d.bind(c).ok()); CHECK(d.startWrite(0, &byte, 1).ok()); CHECK(d.poll(0, 50).inProgress());
    CHECK(b.ms == 10 && b.writes == 1); b.callbackAdvance = 0;
    if (ended) { // Without a clock the next work is taken and waits: BUSY could last for ever.
      CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok()); d.end(); CHECK(d.bind(c).ok()); CHECK(d.startWrite(8, &byte, 1).ok());
    }
    d.tick(0); // The same reading again says nothing about the time after the write.
    for (uint32_t t = 10; t < 16; ++t) {
      d.tick(t); CHECK(d.settingsSnapshot().writeCyclePending && d.transferSnapshot().bytesCompleted == 0);
      CHECK(d.poll(t, 50).inProgress() && b.calls == 1);
    }
    b.ms = 16; CHECK(b.ready()); d.tick(16); CHECK(!d.settingsSnapshot().writeCyclePending && b.calls == 1);
    if (ended) { CHECK(d.poll(16).inProgress() && b.writes == 2 && b.memory[8] == byte); }
    else { CHECK(d.poll(16).ok()); CHECK(d.takeResult(r).ok() && r.bytesCompleted == 1); }
  }
}
// A write from start to start + 10. No time that is not later than start can begin its wait.
static void clocklessWaitNeedsLaterTime() {
  uint8_t bytes[9] = {}, out = 0; e::TransferResult r;
  for (const uint32_t start : {100U, 3U, 0xFFFFFFF8U, 70000U}) for (const bool cancelled : {false, true}) {
    Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.nowMs = nullptr; b.ms = start; b.callbackAdvance = 10;
    CHECK(d.bind(c).ok()); CHECK(d.startWrite(0, bytes, 9).ok()); CHECK(d.poll(start).inProgress()); b.callbackAdvance = 0;
    if (cancelled) { CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok()); CHECK(d.startRead(0, &out, 1).ok()); }
    for (const uint32_t older : {0U, 1U, 10U, 60000U}) { d.tick(start - older); CHECK(d.poll(start, 50).inProgress() && b.calls == 1); }
    for (uint32_t t = start + 10; t != start + 16; ++t) { b.ms = t; CHECK(d.poll(t, 50).inProgress() && b.calls == 1); }
    b.ms = start + 16; const auto next = d.poll(b.ms); CHECK(b.calls == 2 && (cancelled ? next.ok() : next.inProgress()));
  }
}
// The first later time can come from another clock than the one of the write. Its step counts then.
static void clockChangesDuringClocklessWait() {
  enum class Way { END, REBIND, CLOCKLESS_FIRST, FAILED_BINDS };
  struct Case { Way way; uint32_t oldStep, newStep, cycle, wait; };
  uint8_t byte = 0x5A; e::TransferResult r;
  for (const uint32_t base : {0U, 0xFFFFFF9CU, 0xFFFFFF90U}) // The time wraps between or before the readings.
    for (const Case x : {Case{Way::END, 1, 10, 0, 20}, Case{Way::REBIND, 1, 10, 0, 20}, Case{Way::CLOCKLESS_FIRST, 1, 10, 0, 20},
             Case{Way::FAILED_BINDS, 1, 10, 0, 20}, Case{Way::END, 1, 10, 14, 30}, Case{Way::END, 10, 1, 0, 20}, Case{Way::END, 1, 1, 0, 6}}) {
      Bus b; e::EEPROM24Cxx d; auto old = b.config(); old.nowMs = nullptr; old.clockStepMs = x.oldStep; old.writeCycleMs = x.cycle;
      auto c = b.config(); if (x.cycle) b.geometry.writeCycleMs = x.cycle; // The chip needs that long too.
      c.clockStepMs = x.newStep; b.clockStep = x.newStep; b.clockOrigin = base; b.ms = base + 99; b.callbackAdvance = 10;
      CHECK(d.bind(old).ok()); CHECK(d.startWrite(0, &byte, 1).ok()); CHECK(d.poll(b.ms).inProgress() && b.ms == base + 109); b.callbackAdvance = 0;
      CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok()); const uint32_t firstTime = Bus::clock(&b); const auto calls = b.calls;
      if (x.way != Way::REBIND) d.end();
      if (x.way == Way::CLOCKLESS_FIRST) { auto between = c; between.nowMs = nullptr; CHECK(d.bind(between).ok()); }
      if (x.way == Way::FAILED_BINDS) {
        auto bad = c; for (const uint32_t step : {0U, 1001U}) { bad.clockStepMs = step; CHECK(d.bind(bad).is(e::Err::INVALID_CONFIG) && d.begin(bad).is(e::Err::INVALID_CONFIG)); }
        bad = c; bad.i2cWrite = nullptr; CHECK(d.bind(bad).is(e::Err::BUSY));
      }
      if (x.way == Way::REBIND || x.way == Way::CLOCKLESS_FIRST) CHECK(d.bind(c).ok());
      for (; b.ms != firstTime + x.wait; ++b.ms) {
        const auto s = d.isBound() ? d.readByte(0, byte) : d.begin(c);
        CHECK(s.is(e::Err::BUSY) && b.calls == calls && d.settingsSnapshot().writeReadyAtMs == firstTime + x.wait);
      }
      CHECK(b.ready() && d.begin(c).ok() && b.calls == calls + 1);
    }
}
static void pendingWriteCycleWithoutClock() {
  uint8_t byte = 0x5A, out = 0xCC; e::TransferResult r;
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.nowMs = nullptr; c.i2cProbe = Bus::probe; c.supportsCurrentAddressRead = true;
  CHECK(d.bind(c).ok()); CHECK(d.startWrite(0, &byte, 1).ok()); CHECK(d.poll(100).inProgress());
  CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok()); const auto calls = b.calls;
  // These calls need the chip now. They stay BUSY until tick() or poll() brings a time.
  auto other = c; other.i2cAddress = 0x51;
  for (const e::Status s : {d.readByte(0, out), d.probe(), d.recover(), d.begin(other), d.startCurrentRead(&out, 1)})
    CHECK(s.is(e::Err::BUSY) && s.detail == static_cast<int32_t>(e::BusyDetail::WRITE_CYCLE));
  CHECK(out == 0xCC && d.getConfig().i2cAddress == 0x50 && b.calls == calls);
  CHECK(d.startRead(0, &out, 1).ok()); // Taken, and it does not probe for the end of earlier work.
  for (const uint32_t t : {100U, 103U, 105U, 108U}) CHECK(d.poll(t, 50).inProgress() && b.calls == calls);
  CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok());
  CHECK(r.bytesCompleted == 0 && r.failedChunkLength == 0 && r.writeCommit == e::WriteCommit::NOT_APPLICABLE);
  CHECK(d.startRead(0, &out, 1).ok()); b.busy = false;
  CHECK(d.poll(109).ok() && b.calls == calls + 1 && out == byte); CHECK(d.takeResult(r).ok() && r.bytesCompleted == 1);
}
static void pendingWriteCycleWithClock() {
  uint8_t byte = 0x5A, out = 0; e::TransferResult r; Bus b; e::EEPROM24Cxx d; auto c = b.config();
  const auto isBusy = [](const e::Status& s) { return s.is(e::Err::BUSY) && s.detail == static_cast<int32_t>(e::BusyDetail::WRITE_CYCLE); };
  const auto cancelledWrite = [&]() {
    return d.startWrite(0, &byte, 1).ok() && d.poll(b.ms).inProgress() && d.cancel().ok() && d.takeResult(r).ok();
  };
  CHECK(d.bind(c).ok()); CHECK(cancelledWrite()); auto calls = b.calls;
  b.ms = 5; CHECK(isBusy(d.startRead(0, &out, 1)) && isBusy(d.readByte(0, out)) && isBusy(d.bind(c)) && isBusy(d.begin(c)));
  CHECK(b.calls == calls && d.settingsSnapshot().writeCyclePending);
  b.ms = 6; CHECK(d.startRead(0, &out, 1).ok()); CHECK(b.calls == calls); // Nobody called tick().
  CHECK(d.poll(6).ok() && out == byte); CHECK(d.takeResult(r).ok());
  CHECK(cancelledWrite()); b.ms = 12; CHECK(d.readByte(0, out).ok());
  CHECK(cancelledWrite()); d.end(); b.ms = 17; CHECK(isBusy(d.bind(c)) && !d.isBound()); b.ms = 18; CHECK(d.bind(c).ok());
  CHECK(cancelledWrite()); b.ms = 24; CHECK(d.begin(c).ok());
  // Running work and an unread result come first in the answer.
  CHECK(d.startRead(0, &out, 1).ok()); calls = b.calls; CHECK(d.bind(c).detail == static_cast<int32_t>(e::BusyDetail::TRANSFER_ACTIVE));
  CHECK(d.cancel().ok()); CHECK(d.bind(c).detail == static_cast<int32_t>(e::BusyDetail::RESULT_PENDING) && b.calls == calls);
}
static void clockSteps() {
  const uint8_t byte = 0; Bus b; e::EEPROM24Cxx d; auto c = b.config();
  CHECK(c.clockStepMs == 1); c.clockStepMs = 0; CHECK(d.bind(c).is(e::Err::INVALID_CONFIG));
  c.clockStepMs = 1001; CHECK(d.bind(c).is(e::Err::INVALID_CONFIG)); CHECK(b.calls == 0);
  struct Case { uint32_t step, cycle, wait; };
  for (const Case x : {Case{1, 5, 6}, Case{1, 14, 15}, Case{10, 5, 20}, Case{10, 10, 20}, Case{10, 11, 30}, Case{16, 5, 32}, Case{1000, 1000, 2000}}) {
    Bus m; e::EEPROM24Cxx e; auto k = m.config(); k.clockStepMs = x.step; k.writeCycleMs = x.cycle; m.ms = 1000;
    CHECK(e.bind(k).ok()); CHECK(e.startWrite(0, &byte, 1).ok()); CHECK(e.poll(1000).inProgress());
    CHECK(e.settingsSnapshot().writeReadyAtMs == 1000 + x.wait);
    m.ms = 999 + x.wait; CHECK(e.poll(m.ms).inProgress()); ++m.ms; CHECK(e.poll(m.ms).ok());
    e::TransferResult r; CHECK(e.takeResult(r).ok()); k.clockStepMs = 1; k.writeCycleMs = 0; // The next write has its own wait.
    CHECK(e.bind(k).ok()); CHECK(e.startWrite(0, &byte, 1).ok()); CHECK(e.poll(m.ms).inProgress() && e.settingsSnapshot().writeReadyAtMs == m.ms + 6);
  }
}
static void chipRestart() {
  uint8_t byte = 1; e::TransferResult r; Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.supportsCurrentAddressRead = true;
  CHECK(d.invalidateDeviceState().ok()); CHECK(d.bind(c).ok()); CHECK(d.readByte(3, byte).ok() && d.currentAddressKnown());
  CHECK(d.startCurrentRead(&byte, 1).ok()); const auto calls = b.calls;
  CHECK(d.invalidateDeviceState().detail == static_cast<int32_t>(e::BusyDetail::TRANSFER_ACTIVE) && d.currentAddressKnown());
  CHECK(d.cancel().ok()); CHECK(d.invalidateDeviceState().ok()); CHECK(!d.currentAddressKnown() && b.calls == calls);
  CHECK(d.takeResult(r).ok() && r.state == e::TransferState::CANCELLED);
  CHECK(d.startWrite(0, &byte, 1).ok()); CHECK(d.poll(0).inProgress()); CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok());
  CHECK(d.invalidateDeviceState().ok()); CHECK(d.settingsSnapshot().writeCyclePending); // The wait stays.
  b.ms = 5; CHECK(d.startRead(0, &byte, 1).is(e::Err::BUSY)); b.ms = 6; CHECK(d.startRead(0, &byte, 1).ok());
  CHECK(d.poll(6).ok()); CHECK(d.currentAddressKnown()); // The write's pointer did not come back before the read.
}
static void refusedBeforeTraffic() {
  uint8_t byte = 1; e::TransferResult r; Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.offlineThreshold = 3; c.i2cProbe = Bus::probe;
  CHECK(d.bind(c).ok()); CHECK(d.readByte(3, byte).ok()); b.failAll = true;
  b.failure = e::TransportResult::Error(e::TransportCode::TIMEOUT); CHECK(d.recover().is(e::Err::I2C_TIMEOUT)); CHECK(!d.recover().ok());
  b.failAll = false; CHECK(d.consecutiveFailures() == 2); b.failAll = true;
  b.failure = e::TransportResult::Error(e::TransportCode::NOT_STARTED, 9);
  const auto before = d.settingsSnapshot(); b.ms = 50;
  auto s = d.recover(); CHECK(s.is(e::Err::I2C_ERROR) && s.detail == 9); CHECK(d.readByte(0, byte).is(e::Err::I2C_ERROR));
  CHECK(d.startWrite(0, &byte, 1).ok()); CHECK(d.poll(50).is(e::Err::I2C_ERROR)); CHECK(d.takeResult(r).ok());
  CHECK(r.writeCommit == e::WriteCommit::NOT_COMMITTED && r.bytesAccepted == 0 && r.failedChunkLength == 1);
  auto after = d.settingsSnapshot(); CHECK(!after.writeCyclePending && after.state == e::DriverState::DEGRADED);
  CHECK(after.consecutiveFailures == 2 && after.totalFailures == before.totalFailures && after.lastErrorMs == before.lastErrorMs);
  CHECK(after.totalSuccess == before.totalSuccess && after.lastError.is(e::Err::I2C_TIMEOUT));
  // The chip's pointer did not move either, but a claim with completed bytes is not believed.
  b.failAll = false; CHECK(d.readByte(3, byte).ok()); b.failAll = true; CHECK(!d.readByte(9, byte).ok()); CHECK(!d.probe().ok());
  CHECK(d.currentAddressKnown() && d.currentAddress() == 4);
  b.failure = e::TransportResult::Error(e::TransportCode::NOT_STARTED, 0, e::WriteCommit::NOT_COMMITTED, 1);
  CHECK(d.startWrite(0, &byte, 1).ok()); CHECK(d.poll(50).is(e::Err::I2C_ERROR)); CHECK(d.takeResult(r).ok());
  CHECK(r.writeCommit == e::WriteCommit::INDETERMINATE && d.settingsSnapshot().writeCyclePending && d.consecutiveFailures() == 1);
  b.failure = e::TransportResult::Error(e::TransportCode::NOT_STARTED, 0, e::WriteCommit::NOT_COMMITTED, 0, 1);
  b.ms = 100; b.busy = false; CHECK(!d.readByte(0, byte).ok()); CHECK(d.consecutiveFailures() == 2 && !d.currentAddressKnown());
  CHECK(std::strcmp(e::toString(e::TransportCode::NOT_STARTED), "NOT_STARTED") == 0);
}
static void refusedCallsChangeNothing() {
  Bus b; e::EEPROM24Cxx d; uint8_t out[4] = {0xA5, 0xA5, 0xA5, 0xA5}; const uint8_t in[4] = {}; e::TransferResult r; r.address = 0xA5;
  const auto same = [&](e::Err expected, const auto& call) {
    std::vector<uint8_t> before(sizeof(d)); std::memcpy(before.data(), &d, sizeof(d)); const auto calls = b.calls;
    const e::Status s = call();
    return s.is(expected) && b.calls == calls && std::memcmp(before.data(), &d, sizeof(d)) == 0 && r.address == 0xA5 &&
        std::all_of(out, out + 4, [](uint8_t x) { return x == 0xA5; });
  };
  const auto refusedByOwner = [&](e::Err expected) {
    return same(expected, [&] { return d.startRead(0, out, 1); }) && same(expected, [&] { return d.startWrite(0, in, 1); }) &&
        same(expected, [&] { return d.startFill(0, 1, 1); }) && same(expected, [&] { return d.startVerify(0, in, 1); }) &&
        same(expected, [&] { return d.startUpdate(0, in, 1); }) && same(expected, [&] { return d.startCurrentRead(out, 1); }) &&
        same(expected, [&] { return d.requestRead(1, 0, out, 1); }) && same(expected, [&] { return d.read(0, out, 1); }) &&
        same(expected, [&] { return d.readOnce(0, out, 1); }) && same(expected, [&] { return d.readByte(0, out[0]); }) &&
        same(expected, [&] { return d.readCurrentAddress(out, 1); }) && same(expected, [&] { return d.probe(); }) &&
        same(expected, [&] { return d.recover(); });
  };
  CHECK(refusedByOwner(e::Err::NOT_INITIALIZED));
  auto c = b.config(); c.maxRxBytes = 2; CHECK(d.bind(c).ok());
  auto bad = c; bad.i2cWriteRead = nullptr; CHECK(same(e::Err::INVALID_CONFIG, [&] { return d.bind(bad); }));
  CHECK(same(e::Err::INVALID_CONFIG, [&] { return d.begin(bad); }));
  CHECK(same(e::Err::INVALID_PARAM, [&] { return d.startRead(0, nullptr, 1); }) && same(e::Err::INVALID_PARAM, [&] { return d.startWrite(0, nullptr, 1); }));
  CHECK(same(e::Err::INVALID_PARAM, [&] { return d.startRead(0, out, 1, 0x80000000UL); }));
  CHECK(same(e::Err::INVALID_PARAM, [&] { return d.requestRead(0, 0, out, 1); }) && same(e::Err::INVALID_PARAM, [&] { return d.readOnce(0, out, 3); }));
  CHECK(same(e::Err::ADDRESS_OUT_OF_RANGE, [&] { return d.startRead(255, out, 2); }) && same(e::Err::ADDRESS_OUT_OF_RANGE, [&] { return d.read(256, out, 1); }));
  CHECK(same(e::Err::UNSUPPORTED, [&] { return d.startCurrentRead(out, 1); }) && same(e::Err::NO_RESULT, [&] { return d.cancel(); }));
  CHECK(same(e::Err::NO_RESULT, [&] { return d.takeResult(r); }) && same(e::Err::NO_RESULT, [&] { return d.timeoutTransfer(1); }));
  CHECK(d.requestWrite(7, 0, in, 4).ok()); CHECK(d.poll(0).inProgress());
  const auto wrongId = [&] {
    return same(e::Err::BUSY, [&] { return d.pollTransfer(8, 99, 9); }) && same(e::Err::BUSY, [&] { return d.cancelTransfer(8); }) &&
        same(e::Err::BUSY, [&] { return d.timeoutTransfer(8); }) && same(e::Err::BUSY, [&] { return d.takeTransferResult(8, r); });
  };
  CHECK(wrongId()); CHECK(refusedByOwner(e::Err::BUSY)); CHECK(same(e::Err::BUSY, [&] { return d.bind(c); }));
  CHECK(same(e::Err::BUSY, [&] { return d.invalidateDeviceState(); }) && same(e::Err::NO_RESULT, [&] { return d.takeResult(r); }));
  CHECK(d.cancel().ok()); CHECK(wrongId()); CHECK(refusedByOwner(e::Err::BUSY)); CHECK(same(e::Err::BUSY, [&] { return d.begin(c); }));
  CHECK(same(e::Err::BUSY, [&] { return d.cancel(); })); e::TransferResult taken; CHECK(d.takeResult(taken).ok());
  CHECK(refusedByOwner(e::Err::BUSY)); // The write cycle, seen at the same clock reading.
}
static void transfersPerPoll() {
  uint8_t out[300]; e::TransferResult r;
  for (const unsigned budget : {0U, 1U, 2U, 255U}) {
    Bus b; e::EEPROM24Cxx d; auto c = b.config(e::DeviceVariant::C04); c.maxRxBytes = 1; CHECK(d.bind(c).ok());
    CHECK(d.startRead(0, out, sizeof(out)).ok()); CHECK(d.poll(0, budget).inProgress()); CHECK(b.calls == budget);
  }
}
static void expiredWaitStaysExpired() {
  const uint8_t byte = 0; const uint32_t quarter = 0x40000000UL;
  for (const bool answers : {false, true}) {
    Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.i2cProbe = Bus::probe;
    CHECK(d.bind(c).ok()); CHECK(d.startWrite(0, &byte, 1).ok()); CHECK(d.poll(0).inProgress());
    CHECK(d.poll(quarter, 0).inProgress()); b.failAll = !answers;
    b.failure = e::TransportResult::Error(e::TransportCode::NACK_ADDRESS);
    b.busy = false; b.ms = 2 * quarter + 6U; // Half of the 32-bit range after the end of the write time.
    CHECK(d.poll(b.ms).is(answers ? e::Err::OK : e::Err::I2C_NACK_ADDR));
    CHECK(d.settingsSnapshot().writeBusyPolls == 0 && d.settingsSnapshot().totalFailures == (answers ? 0U : 1U));
  }
  // Released by time after a cancel, also when the clock has come round to the write.
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.i2cProbe = Bus::probe; CHECK(d.bind(c).ok());
  CHECK(d.startWrite(0, &byte, 1).ok()); CHECK(d.poll(0).inProgress()); CHECK(d.poll(6, 0).inProgress());
  CHECK(d.cancel().ok()); d.tick(2); CHECK(!d.settingsSnapshot().writeCyclePending);
}
static void expiredDeadlineStaysExpired() {
  const uint8_t byte = 0; const uint32_t quarter = 0x40000000UL; e::TransferResult r;
  Bus b; e::EEPROM24Cxx d; CHECK(d.bind(b.config()).ok());
  CHECK(d.startWrite(0, &byte, 1, false, 1).ok()); CHECK(d.poll(0, 0).inProgress());
  d.tick(quarter); d.tick(2 * quarter); d.tick(3 * quarter);
  CHECK(d.poll(0).is(e::Err::TIMEOUT)); CHECK(b.calls == 0); CHECK(d.takeResult(r).ok());
  CHECK(r.state == e::TransferState::TIMED_OUT && r.bytesAccepted == 0 && !d.settingsSnapshot().writeCyclePending);
  // A time up to 60 s older than the start counts as the start, for the limit and for the wait.
  Bus o; e::EEPROM24Cxx od; CHECK(od.bind(o.config()).ok()); o.ms = 100000;
  CHECK(od.startWrite(0, &byte, 1, false, 500).ok()); CHECK(od.poll(o.ms).inProgress()); CHECK(o.writes == 1);
  od.tick(99999); od.tick(40000); CHECK(od.poll(40000, 0).inProgress()); CHECK(od.settingsSnapshot().writeCyclePending);
  CHECK(od.poll(39999, 0).is(e::Err::TIMEOUT)); // One more millisecond is a gap of 49.7 days.
  CHECK(!od.settingsSnapshot().writeCyclePending);
  // The next job starts with a fresh limit, and a job without a limit never expires.
  CHECK(d.startWrite(0, &byte, 1, false, 1).ok()); CHECK(d.poll(0).inProgress()); CHECK(d.cancel().ok());
  CHECK(d.takeResult(r).ok()); d.tick(6); b.busy = false; uint8_t out = 0;
  CHECK(d.startRead(0, &out, 1).ok()); CHECK(d.poll(6, 0).inProgress()); d.tick(6 + 2 * quarter); CHECK(d.poll(6).ok());
}
static void healthAndReadFailures() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.offlineThreshold = 2; c.maxRxBytes = 4; b.failAll = true;
  CHECK(d.begin(c).is(e::Err::I2C_TIMEOUT)); CHECK(d.isBound() && d.state() == e::DriverState::DEGRADED);
  CHECK(d.probe().is(e::Err::I2C_TIMEOUT)); CHECK(d.settingsSnapshot().totalFailures == 1);
  CHECK(d.recover().is(e::Err::I2C_TIMEOUT)); CHECK(d.state() == e::DriverState::OFFLINE); b.failAll = false;
  uint8_t out[8]; std::fill(out, out + 8, 0xCC); CHECK(d.startRead(0, out, 8).ok()); b.failAt = b.calls + 2;
  auto r = finish(d, b); CHECK(r.status.is(e::Err::I2C_TIMEOUT));
  CHECK(r.bytesCompleted == 4 && r.failedChunkOffset == 4 && r.failedChunkLength == 4);
  CHECK(out[0] == 0xFF && out[3] == 0xFF && out[4] == 0xCC && out[7] == 0xCC);
  CHECK(d.settingsSnapshot().totalSuccess == 1 && d.settingsSnapshot().totalFailures == 3);
  b.failAt = 0; CHECK(d.recover().ok()); CHECK(d.state() == e::DriverState::READY && d.settingsSnapshot().consecutiveFailures == 0);
}
static void writeProtectionAndFill() {
  Bus b; e::EEPROM24Cxx d; CHECK(d.bind(b.config()).ok()); b.writeProtected = true;
  CHECK(d.startFill(3, 0xAA, 20, true).ok()); auto r = finish(d, b);
  CHECK(r.status.is(e::Err::VERIFY_MISMATCH) && !r.match && r.expected == 0xAA && r.actual == 0xFF);
  CHECK(r.bytesAccepted == 20 && r.bytesCompleted == 20 && r.bytesVerified == 0);
  CHECK(r.writeCommit == e::WriteCommit::ACCEPTED && d.settingsSnapshot().totalFailures == 0);
  b.writeProtected = false; CHECK(d.startFill(3, 0xAA, 20, true).ok()); r = finish(d, b);
  CHECK(r.status.ok() && r.match && r.bytesVerified == 20);
  uint8_t data[20]; std::fill(data, data + 20, 0xAA); data[11] = 0xAB;
  CHECK(d.startVerify(3, data, 20).ok()); r = finish(d, b);
  CHECK(r.status.is(e::Err::VERIFY_MISMATCH) && r.bytesVerified == 11 && r.mismatchOffset == 11 && r.bytesCompleted == 11);
}
static void writeEvidenceAndNoReplay() {
  struct Case { e::TransportResult failure; e::WriteCommit expected; size_t accepted; bool pending; };
  const Case cases[] = {
    {e::TransportResult::Error(e::TransportCode::NACK_ADDRESS, 1, e::WriteCommit::NOT_COMMITTED), e::WriteCommit::NOT_COMMITTED, 0, false},
    {e::TransportResult::Error(e::TransportCode::TIMEOUT, 2), e::WriteCommit::INDETERMINATE, 0, true},
    {e::TransportResult::Error(e::TransportCode::BUS_ERROR, 3, e::WriteCommit::ACCEPTED, 5), e::WriteCommit::ACCEPTED, 4, true},
    {e::TransportResult::Error(e::TransportCode::NACK_DATA, 4, e::WriteCommit::ACCEPTED, 5), e::WriteCommit::INDETERMINATE, 0, true},
    {e::TransportResult::Error(e::TransportCode::TIMEOUT, 5, e::WriteCommit::NOT_COMMITTED, 3), e::WriteCommit::INDETERMINATE, 0, true},
    {e::TransportResult::Error(static_cast<e::TransportCode>(255), 6, e::WriteCommit::NOT_COMMITTED), e::WriteCommit::INDETERMINATE, 0, true},
    {e::TransportResult::Error(e::TransportCode::BUS_ERROR, 7, e::WriteCommit::NOT_COMMITTED, 0, 1), e::WriteCommit::INDETERMINATE, 0, true},
    {e::TransportResult::Error(e::TransportCode::IO_ERROR, 8, e::WriteCommit::ACCEPTED, 6), e::WriteCommit::INDETERMINATE, 0, true},
    {e::TransportResult::Error(e::TransportCode::NACK_UNSPECIFIED, 9, e::WriteCommit::ACCEPTED, 5), e::WriteCommit::INDETERMINATE, 0, true},
    {e::TransportResult::Error(e::TransportCode::TIMEOUT, 10, e::WriteCommit::NOT_COMMITTED, 1), e::WriteCommit::NOT_COMMITTED, 0, false},
    {e::TransportResult::Error(e::TransportCode::TIMEOUT, 11, static_cast<e::WriteCommit>(255), 5), e::WriteCommit::INDETERMINATE, 0, true},
    {e::TransportResult::Ok(4, 0), e::WriteCommit::INDETERMINATE, 0, true},
    {e::TransportResult::Ok(6, 0), e::WriteCommit::INDETERMINATE, 0, true}};
  for (const auto& item : cases) {
    Bus b; e::EEPROM24Cxx d; CHECK(d.bind(b.config()).ok()); uint8_t data[4] = {1,2,3,4};
    b.failAt = 1; b.failure = item.failure; b.acceptFailedWrite = item.pending;
    CHECK(d.startWrite(0, data, 4, true).ok()); CHECK(!d.poll(0, 100).ok()); CHECK(b.writes == 1 && b.reads == 0);
    auto r = d.transferSnapshot(); CHECK(r.writeCommit == item.expected && r.lastChunkCommit == item.expected);
    CHECK(r.bytesAccepted == item.accepted && r.bytesCompleted == 0 && r.failedChunkLength == 4);
    CHECK(d.settingsSnapshot().writeCyclePending == item.pending); CHECK(d.takeResult(r).ok());
    if (item.pending) {
      CHECK(d.startRead(0, data, 4).is(e::Err::BUSY)); const auto calls = b.calls;
      d.tick(5); CHECK(d.settingsSnapshot().writeCyclePending); d.tick(6);
      CHECK(!d.settingsSnapshot().writeCyclePending && b.calls == calls);
    }
    b.failAt = 0; b.ms = 6; CHECK(d.startRead(0, data, 4).ok()); r = finish(d, b);
    CHECK(r.status.ok() && b.writes == 1);
  }
  Bus b; e::EEPROM24Cxx d; CHECK(d.bind(b.config()).ok()); uint8_t data[12] = {};
  b.failAt = 2; b.failure = e::TransportResult::Error(e::TransportCode::NACK_ADDRESS, 0, e::WriteCommit::NOT_COMMITTED);
  CHECK(d.startWrite(0, data, 12).ok()); auto r = finish(d, b);
  CHECK(r.bytesAccepted == 8 && r.bytesCompleted == 8 && r.failedChunkOffset == 8 && r.failedChunkLength == 4);
  CHECK(r.writeCommit == e::WriteCommit::ACCEPTED && r.lastChunkCommit == e::WriteCommit::NOT_COMMITTED);
}
static void addressNackWithPointerBytes() {
  const uint8_t data[4] = {1, 2, 3, 4}; e::TransferResult r;
  const auto run = [&](e::DeviceVariant variant, e::TransportCode code, size_t tx, e::WriteCommit expected) {
    Bus b; e::EEPROM24Cxx d; CHECK(d.bind(b.config(variant)).ok()); CHECK(d.startWrite(0, data, 4).ok());
    b.failAll = true; b.failure = e::TransportResult::Error(code, 0, e::WriteCommit::NOT_COMMITTED, tx);
    CHECK(!d.poll(0).inProgress()); CHECK(d.takeResult(r).ok());
    CHECK(r.writeCommit == expected && r.lastChunkCommit == expected && r.bytesAccepted == 0 && b.writes == 1);
    CHECK(d.settingsSnapshot().writeCyclePending == (expected == e::WriteCommit::INDETERMINATE));
  };
  const auto two = e::DeviceVariant::C32; const auto one = e::DeviceVariant::C02;
  // The chip gets the pointer only after its address ACK: the report contradicts itself.
  run(one, e::TransportCode::NACK_ADDRESS, 1, e::WriteCommit::INDETERMINATE);
  run(two, e::TransportCode::NACK_ADDRESS, 1, e::WriteCommit::INDETERMINATE);
  run(two, e::TransportCode::NACK_ADDRESS, 2, e::WriteCommit::INDETERMINATE);
  run(one, e::TransportCode::NACK_ADDRESS, 0, e::WriteCommit::NOT_COMMITTED);
  run(two, e::TransportCode::NACK_ADDRESS, 0, e::WriteCommit::NOT_COMMITTED);
  run(one, e::TransportCode::TIMEOUT, 1, e::WriteCommit::NOT_COMMITTED);
  run(two, e::TransportCode::TIMEOUT, 2, e::WriteCommit::NOT_COMMITTED);
}
static void cancellationDeadlineAndRollover() {
  uint8_t data[12] = {}; e::TransferResult r; Bus b; e::EEPROM24Cxx d; CHECK(d.bind(b.config()).ok());
  CHECK(d.startWrite(0, data, sizeof(data)).ok()); CHECK(d.poll(0).inProgress());
  CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok());
  CHECK(r.state == e::TransferState::CANCELLED && r.bytesAccepted == 8 && r.bytesCompleted == 0);
  CHECK(r.failedChunkOffset == 0 && r.failedChunkLength == 8 && r.writeCommit == e::WriteCommit::ACCEPTED);
  d.end(); CHECK(!d.isBound()); CHECK(d.bind(b.config()).is(e::Err::BUSY)); d.tick(6); b.ms = 6;
  CHECK(d.bind(b.config()).ok()); CHECK(d.startWrite(0, data, 8, false, 2).ok()); CHECK(d.poll(6).inProgress());
  b.ms = 8; CHECK(d.poll(8).is(e::Err::TIMEOUT)); CHECK(d.takeResult(r).ok());
  CHECK(r.state == e::TransferState::TIMED_OUT && r.failedChunkLength == 8);
  CHECK(d.startRead(0, data, 1).is(e::Err::BUSY)); d.tick(12);
  b.ms = UINT32_MAX - 2U; b.busy = false; CHECK(d.startWrite(0, data, 1, false, 20).ok());
  CHECK(d.poll(b.ms).inProgress()); CHECK(d.settingsSnapshot().writeReadyAtMs == 3);
  b.ms = 2; CHECK(d.poll(2).inProgress()); b.ms = 3; CHECK(d.poll(3).ok());
  CHECK(d.takeResult(r).ok() && r.bytesCompleted == 1);
  Bus dl; e::EEPROM24Cxx deadline; auto c = dl.config(); c.maxRxBytes = 1;
  CHECK(deadline.bind(c).ok()); CHECK(deadline.startRead(0, data, 2, 3).ok());
  dl.ms = UINT32_MAX - 1U; CHECK(deadline.poll(dl.ms).inProgress()); dl.ms = 1;
  CHECK(deadline.poll(dl.ms).is(e::Err::TIMEOUT)); CHECK(deadline.takeResult(r).ok() && r.bytesCompleted == 1 && dl.reads == 1);
  CHECK(deadline.startRead(0, data, 1).ok()); const auto calls = dl.calls;
  CHECK(deadline.poll(dl.ms, 0).inProgress() && dl.calls == calls);
  CHECK(deadline.cancel().ok()); CHECK(deadline.takeResult(r).ok());
}
static void ackFaultsAndBufferLimits() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.i2cProbe = Bus::probe;
  CHECK(d.bind(c).ok()); uint8_t data[8] = {}; CHECK(d.startWrite(0, data, sizeof(data)).ok());
  CHECK(d.poll(0).inProgress()); b.failAt = 2; b.failure = e::TransportResult::Error(e::TransportCode::NACK_UNSPECIFIED);
  b.ms = 1; CHECK(d.poll(1).is(e::Err::I2C_NACK));
  CHECK(d.settingsSnapshot().totalFailures == 1 && d.settingsSnapshot().writeBusyPolls == 0);
  e::TransferResult r; CHECK(d.takeResult(r).ok()); CHECK(r.bytesAccepted == 8 && r.bytesCompleted == 0);
  CHECK(d.settingsSnapshot().writeCyclePending);
  Bus absent; e::EEPROM24Cxx ad; auto ac = absent.config(); ac.i2cProbe = Bus::probe;
  CHECK(ad.bind(ac).ok()); CHECK(ad.startWrite(0, data, 8).ok()); CHECK(ad.poll(0).inProgress());
  absent.failAll = true; absent.failure = e::TransportResult::Error(e::TransportCode::NACK_ADDRESS);
  absent.ms = 5; CHECK(ad.poll(5).inProgress());
  CHECK(ad.settingsSnapshot().writeBusyPolls == 1 && ad.settingsSnapshot().totalFailures == 0);
  ad.tick(6); CHECK(ad.settingsSnapshot().writeCyclePending); // Time alone cannot replace final ACK.
  absent.ms = 6; CHECK(ad.poll(6).is(e::Err::I2C_NACK_ADDR));
  CHECK(ad.takeResult(r).ok()); CHECK(r.bytesAccepted == 8 && r.bytesCompleted == 0);
  CHECK(ad.settingsSnapshot().totalFailures == 1);
  ad.tick(6); CHECK(!ad.settingsSnapshot().writeCyclePending);
  Bus large; e::EEPROM24Cxx ld; auto lc = large.config(e::DeviceVariant::ST_M24M01);
  lc.maxTxBytes = std::numeric_limits<size_t>::max(); lc.maxRxBytes = lc.maxTxBytes;
  CHECK(ld.bind(lc).ok()); CHECK(ld.startFill(0, 0x37, 700, true).ok()); r = finish(ld, large, 10);
  CHECK(r.status.ok() && r.bytesVerified == 700); for (const auto& f : large.frames) CHECK(f.length <= 128);
}
static void ackAnswerReturnedAfterWriteTime() {
  uint8_t data[8] = {}; e::TransferResult r;
  for (const bool absent : {false, true}) {
    Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.i2cProbe = Bus::probe; c.offlineThreshold = 1;
    CHECK(d.bind(c).ok()); CHECK(d.startWrite(0, data, sizeof(data)).ok()); CHECK(d.poll(0).inProgress());
    b.ms = 2; b.probeReturnDelay = 4; // Busy answer at 2 ms, returned at 6 ms when tWR and margin are over.
    CHECK(d.poll(2, 50).inProgress()); CHECK(b.ms == 6 && b.probes == 1);
    auto s = d.settingsSnapshot(); CHECK(s.writeBusyPolls == 1 && s.totalFailures == 0 && s.state == e::DriverState::READY);
    CHECK(s.writeCyclePending && d.transferSnapshot().bytesCompleted == 0);
    b.probeReturnDelay = 0; b.failAll = absent; b.failure = e::TransportResult::Error(e::TransportCode::NACK_ADDRESS);
    CHECK(d.poll(6).is(absent ? e::Err::I2C_NACK_ADDR : e::Err::OK)); CHECK(b.probes == 2 && b.writes == 1);
    s = d.settingsSnapshot(); CHECK(s.writeBusyPolls == 1 && s.totalFailures == (absent ? 1U : 0U));
    CHECK(d.takeResult(r).ok()); CHECK(r.bytesCompleted == (absent ? 0U : 8U));
  }
  // The late return still ends a logical deadline, and a generic NACK stays a failure.
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.i2cProbe = Bus::probe; CHECK(d.bind(c).ok());
  CHECK(d.startWrite(0, data, 1, false, 4).ok()); CHECK(d.poll(0).inProgress()); b.ms = 2; b.probeReturnDelay = 4;
  CHECK(d.poll(2).is(e::Err::TIMEOUT)); CHECK(d.settingsSnapshot().totalFailures == 0); CHECK(d.takeResult(r).ok());
  d.tick(6); b.busy = false; b.probeReturnDelay = 0; CHECK(d.startWrite(0, data, 1).ok()); CHECK(d.poll(6).inProgress());
  b.ms = 8; b.probeReturnDelay = 4; b.failAll = true; b.failure = e::TransportResult::Error(e::TransportCode::NACK_UNSPECIFIED);
  CHECK(d.poll(8).is(e::Err::I2C_NACK)); CHECK(d.settingsSnapshot().totalFailures == 1);
}
static void postCallbackDeadlinesAndShortRead() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.maxRxBytes = 1; b.callbackAdvance = 4;
  CHECK(d.bind(c).ok()); uint8_t data[4] = {};
  CHECK(d.startRead(0, data, 4, 3).ok()); CHECK(d.poll(0, 100).is(e::Err::TIMEOUT));
  e::TransferResult r; CHECK(d.takeResult(r).ok()); CHECK(r.bytesCompleted == 1 && b.reads == 1);
  CHECK(d.settingsSnapshot().totalSuccess == 1 && d.settingsSnapshot().totalFailures == 0);
  b.failAt = b.calls + 1; b.failure = e::TransportResult::Ok(1, 0); data[0] = 0x33;
  CHECK(d.startRead(0, data, 1).ok()); CHECK(d.poll(b.ms).is(e::Err::I2C_ERROR));
  CHECK(d.takeResult(r).ok()); CHECK(r.bytesCompleted == 0 && data[0] == 0x33);
  b.failAll = true; b.failure = e::TransportResult::Error(e::TransportCode::BUS_ERROR);
  for (unsigned i = 0; i < 270; ++i) d.recover();
  CHECK(d.settingsSnapshot().consecutiveFailures == 255);
  Bus ack; e::EEPROM24Cxx ad; auto ac = ack.config(); ac.i2cProbe = Bus::probe;
  CHECK(ad.bind(ac).ok()); CHECK(ad.startWrite(0, data, 1, false, 2).ok());
  CHECK(ad.poll(0).inProgress()); ack.callbackAdvance = 3; ack.ms = 1;
  CHECK(ad.poll(1).is(e::Err::TIMEOUT)); CHECK(ad.takeResult(r).ok());
  CHECK(r.bytesAccepted == 1 && r.failedChunkLength == 1 && ack.probes == 1);
  CHECK(ad.settingsSnapshot().writeBusyPolls == 1 && ad.settingsSnapshot().totalFailures == 0);
}
static void verificationEvidenceAndLifecycle() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.maxRxBytes = 1;
  CHECK(d.bind(c).ok()); uint8_t bytes[2] = {0x31, 0x32};
  CHECK(d.startWrite(0, bytes, 2, true).ok());
  auto r = d.transferSnapshot(); CHECK(r.writeStatus.inProgress() && !r.verificationAttempted);
  CHECK(d.cancel().ok()); CHECK(b.calls == 0); CHECK(d.takeResult(r).ok());
  CHECK(r.writeStatus.inProgress() && r.writeCommit == e::WriteCommit::NOT_APPLICABLE && !r.verificationAttempted);

  CHECK(d.startWrite(0, bytes, 2, true).ok()); CHECK(d.poll(0).inProgress());
  b.ms = 6; CHECK(d.poll(b.ms).inProgress());
  r = d.transferSnapshot(); CHECK(r.bytesCompleted == 2 && r.bytesVerified == 1);
  CHECK(r.writeStatus.ok() && r.verificationAttempted && r.verifyStatus.ok());
  CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok());
  CHECK(r.state == e::TransferState::CANCELLED && r.writeStatus.ok() && r.verifyStatus.ok());
  CHECK(r.bytesVerified == 1 && r.writeCommit == e::WriteCommit::ACCEPTED);

  CHECK(d.startWrite(0, bytes, 2, true, 7).ok()); CHECK(d.poll(b.ms).inProgress());
  b.ms = 12; b.callbackAdvance = 2; CHECK(d.poll(b.ms).is(e::Err::TIMEOUT));
  CHECK(d.takeResult(r).ok()); CHECK(r.bytesVerified == 1 && r.verificationAttempted);
  CHECK(r.writeStatus.ok() && r.verifyStatus.ok() && r.state == e::TransferState::TIMED_OUT);

  b.callbackAdvance = 0; b.failAt = b.calls + 1;
  b.failure = e::TransportResult::Error(e::TransportCode::BUS_ERROR, 123);
  CHECK(d.startVerify(0, bytes, 2).ok()); CHECK(d.poll(b.ms).is(e::Err::I2C_BUS));
  CHECK(d.takeResult(r).ok()); CHECK(r.verificationAttempted && r.verifyStatus.is(e::Err::I2C_BUS));
  CHECK(r.verifyStatus.detail == 123 && r.writeCommit == e::WriteCommit::NOT_APPLICABLE);

  b.failAt = 0; bytes[1] ^= 1; CHECK(d.startVerify(0, bytes, 2).ok()); r = finish(d, b);
  CHECK(r.verifyStatus.is(e::Err::VERIFY_MISMATCH) && r.verifyStatus.detail == 1);
  CHECK(r.status.detail == 1 && r.verificationAttempted && r.bytesVerified == 1);
  CHECK(d.startVerify(0, nullptr, 0).ok()); CHECK(d.takeResult(r).ok());
  CHECK(r.match && r.status.ok() && !r.verificationAttempted);
}
static void bankAckAndEndedBarrier() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(e::DeviceVariant::MICROCHIP_24LC1025);
  c.i2cProbe = Bus::probe; CHECK(d.bind(c).ok());
  CHECK(d.startFill(65534, 0x6A, 4).ok()); auto r = finish(d, b, 4);
  CHECK(r.status.ok() && r.bytesAccepted == 4 && r.bytesCompleted == 4);
  uint8_t writtenAddress = 0; bool upperProbe = false;
  for (const auto& frame : b.frames) {
    if (frame.op == 'w') writtenAddress = frame.slave;
    if (frame.op == 'p') {
      CHECK(frame.slave == writtenAddress);
      if (frame.slave == 0x54) upperProbe = true;
    }
  }
  CHECK(upperProbe);
  CHECK(d.startFill(65536, 0x7B, 1).ok()); CHECK(d.poll(b.ms).inProgress());
  const auto readyAt = d.settingsSnapshot().writeReadyAtMs; const auto calls = b.calls;
  d.end(); d.end(); CHECK(b.calls == calls);
  CHECK(d.transferSnapshot().state == e::TransferState::CANCELLED);
  CHECK(d.settingsSnapshot().writeCyclePending && d.settingsSnapshot().writeReadyAtMs == readyAt);
  CHECK(d.settingsSnapshot().variant == e::DeviceVariant::ZETTA_ZD24C02B);
  CHECK(d.settingsSnapshot().capacityBytes == 256 && d.settingsSnapshot().maxAddress == 255);
  CHECK(!d.settingsSnapshot().bound && d.state() == e::DriverState::UNINIT);
  CHECK(d.takeResult(r).ok() && r.bytesAccepted == 1 && r.failedChunkLength == 1);
  CHECK(d.bind(c).is(e::Err::BUSY)); d.tick(readyAt - 1U);
  CHECK(d.bind(c).is(e::Err::BUSY)); d.tick(readyAt); CHECK(d.bind(c).ok());
  CHECK(b.calls == calls && d.settingsSnapshot().bound && d.settingsSnapshot().maxAddress == 131071);
}
static void cachedDiagnosticsAndErrorVocabulary() {
  Bus b; e::EEPROM24Cxx d; e::SettingsSnapshot s; e::TransferResult r;
  CHECK(d.getSettings(s).ok() && !s.bound);
  CHECK(d.capacityBytes() == 0 && d.maxAddress() == 0 && d.driverState() == e::DriverState::UNINIT);
  CHECK(d.maxWriteDataBytes() == 0 && d.maxReadDataBytes() == 0 && std::strcmp(d.variantName(), "unbound") == 0);
  r.address = 123; CHECK(d.getTransferProgress(r).is(e::Err::NO_RESULT) && r.address == 123);
  CHECK(!d.isTransferBusy() && d.getTransferStatus().ok());
  auto c = b.config(e::DeviceVariant::C04); c.offlineThreshold = 1;
  CHECK(d.bind(c).ok()); CHECK(d.getConfig().i2cUser == &b && d.getSettings().bound);
  CHECK(d.getSettingsSnapshot().capacityBytes == 512 && d.capacityBytes() == 512 && d.maxAddress() == 511);
  CHECK(d.maxWriteDataBytes() == 16 && d.maxReadDataBytes() == 128 && std::strcmp(d.variantName(), "24C04") == 0);
  CHECK(d.totalSuccess() == 0 && d.totalFailures() == 0 && d.lastError().ok() && b.calls == 0);
  b.ms = 10; b.failAll = true; b.failure = e::TransportResult::Error(e::TransportCode::NACK_DATA, 37);
  CHECK(d.recover().is(e::Err::I2C_NACK_DATA)); CHECK(d.lastError().detail == 37 && d.lastErrorMs() == 10);
  CHECK(d.driverState() == e::DriverState::OFFLINE && d.isBound() && d.isOnline() && d.isInitialized());
  CHECK(d.totalFailures() == 1 && d.consecutiveFailures() == 1 && d.writeBusyPolls() == 0);
  b.failAll = false; b.ms = 20; CHECK(d.recover().ok());
  const auto calls = b.calls;
  CHECK(d.lastOkMs() == 20 && d.lastErrorMs() == 10 && d.lastError().detail == 37);
  CHECK(d.driverState() == e::DriverState::READY && d.totalSuccess() == 1 && d.totalFailures() == 1);
  CHECK(d.consecutiveFailures() == 0 && d.getSettings(s).ok() && s.state == d.state());
  uint8_t data = 0; CHECK(d.startRead(0, &data, 1).ok());
  CHECK(d.isTransferBusy() && d.getTransferStatus().inProgress());
  CHECK(d.getTransferProgress(r).ok() && r.bytesRequested == 1 && r.kind == e::TransferKind::READ);
  CHECK(b.calls == calls); CHECK(d.cancel().ok());
  CHECK(d.takeTransferResult(r).ok() && !d.isTransferBusy());
  CHECK(d.getTransferProgress(r).is(e::Err::NO_RESULT) && r.state == e::TransferState::CANCELLED);
  d.end(); CHECK(d.lastError().ok() && d.totalFailures() == 0 && b.calls == calls);
  CHECK(std::strcmp(e::toString(e::Err::I2C_NACK), "I2C_NACK") == 0);
  CHECK(std::strcmp(e::toString(e::WriteCommit::INDETERMINATE), "INDETERMINATE") == 0);
  CHECK(std::strcmp(e::toString(e::DriverState::OFFLINE), "OFFLINE") == 0);
  CHECK(std::strcmp(e::toString(e::TransferKind::VERIFIED_FILL), "VERIFIED_FILL") == 0);
  CHECK(std::strcmp(e::toString(e::TransferState::TIMED_OUT), "TIMED_OUT") == 0);
  CHECK(std::strcmp(e::toString(e::TransportCode::NACK_UNSPECIFIED), "NACK_UNSPECIFIED") == 0);
  CHECK(std::strcmp(e::toString(static_cast<e::TransportCode>(255)), "UNKNOWN") == 0);
}
static void requestIdentityAndStaleActions() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.nowMs = nullptr;
  CHECK(d.bind(c).ok()); uint8_t bytes[2] = {0x11, 0x22};
  CHECK(d.requestVerifiedWrite(42, 0, bytes, 2).ok());
  CHECK(d.transferSnapshot().requestId == 42 && b.calls == 0);
  CHECK(d.pollTransfer(42, 0, 1).inProgress());
  CHECK(d.settingsSnapshot().writeCyclePending && d.settingsSnapshot().writeReadyAtMs == 6);
  const auto calls = b.calls;
  const auto mismatch = static_cast<int32_t>(e::BusyDetail::REQUEST_ID_MISMATCH);
  auto s = d.pollTransfer(41, 1000, 50); CHECK(s.is(e::Err::BUSY) && s.detail == mismatch);
  s = d.cancelTransfer(41); CHECK(s.is(e::Err::BUSY) && s.detail == mismatch);
  s = d.timeoutTransfer(41); CHECK(s.is(e::Err::BUSY) && s.detail == mismatch);
  e::TransferResult r; r.requestId = 123;
  s = d.takeTransferResult(41, r); CHECK(s.is(e::Err::BUSY) && s.detail == mismatch && r.requestId == 123);
  CHECK(d.isTransferBusy() && d.settingsSnapshot().writeCyclePending && b.calls == calls);
  CHECK(d.transferSnapshot().bytesCompleted == 0 && d.transferSnapshot().bytesAccepted == 2);
  CHECK(d.timeoutTransfer(42).ok());
  CHECK(d.getTransferStatus().is(e::Err::TIMEOUT) && d.settingsSnapshot().writeCyclePending);
  s = d.takeTransferResult(41, r); CHECK(s.is(e::Err::BUSY) && r.requestId == 123);
  CHECK(d.takeTransferResult(42, r).ok());
  CHECK(r.requestId == 42 && r.state == e::TransferState::TIMED_OUT && r.bytesAccepted == 2);
  CHECK(r.bytesCompleted == 0 && r.failedChunkLength == 2 && r.writeCommit == e::WriteCommit::ACCEPTED);
  CHECK(r.writeStatus.ok() && !r.verificationAttempted && d.totalFailures() == 0);
  CHECK(d.pollTransfer(42, 1000, 50).is(e::Err::NO_RESULT));
  CHECK(d.settingsSnapshot().writeCyclePending && b.calls == calls);
  CHECK(d.cancelTransfer(42).is(e::Err::NO_RESULT) && d.timeoutTransfer(42).is(e::Err::NO_RESULT));
  CHECK(d.takeTransferResult(42, r).is(e::Err::NO_RESULT) && r.requestId == 42);
  d.tick(55); d.tick(60); CHECK(d.settingsSnapshot().writeCyclePending); d.tick(61);
  CHECK(!d.settingsSnapshot().writeCyclePending && b.calls == calls);
  CHECK(d.requestRead(43, 0, bytes, 2).ok());
  CHECK(d.cancelTransfer(42).detail == mismatch && d.isTransferBusy());
  CHECK(d.cancelTransfer(43).ok()); CHECK(d.takeTransferResult(43, r).ok());
  CHECK(r.state == e::TransferState::CANCELLED && b.calls == calls);
}
static void requestIdsAndAdmissionValidation() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); CHECK(d.bind(c).ok());
  uint8_t byte = 0; const auto automatic = e::AUTOMATIC_REQUEST_ID_FIRST;
  CHECK(d.requestRead(0, 0, &byte, 1).is(e::Err::INVALID_PARAM));
  CHECK(d.requestWrite(automatic, 0, &byte, 1).is(e::Err::INVALID_PARAM));
  CHECK(d.requestFill(UINT32_MAX, 0, 0, 1).is(e::Err::INVALID_PARAM));
  CHECK(d.requestVerify(0, 0, &byte, 1).is(e::Err::INVALID_PARAM));
  CHECK(d.requestVerifiedWrite(automatic, 0, &byte, 1).is(e::Err::INVALID_PARAM));
  CHECK(d.requestVerifiedFill(0, 0, 0, 1).is(e::Err::INVALID_PARAM));
  CHECK(d.requestWrite(7, 0, nullptr, 1).is(e::Err::INVALID_PARAM));
  CHECK(d.requestRead(7, 256, &byte, 1).is(e::Err::ADDRESS_OUT_OF_RANGE));
  CHECK(!d.isTransferBusy() && b.calls == 0);
  CHECK(d.requestVerifiedWrite(7, 256, nullptr, 0).ok());
  auto r = d.transferSnapshot(); CHECK(r.requestId == 7 && r.state == e::TransferState::SUCCEEDED && r.match);
  CHECK(d.cancelTransfer(7).is(e::Err::BUSY) && d.timeoutTransfer(7).is(e::Err::BUSY));
  CHECK(d.takeTransferResult(7, r).ok());
  CHECK(d.requestRead(0, &byte, 1).ok()); CHECK(d.transferSnapshot().requestId == automatic);
  d.end(); CHECK(d.takeTransferResult(automatic, r).ok() && r.state == e::TransferState::CANCELLED);
  CHECK(d.bind(c).ok()); CHECK(d.startRead(0, nullptr, 1).is(e::Err::INVALID_PARAM));
  CHECK(d.startRead(0, &byte, 1).ok()); CHECK(d.transferSnapshot().requestId == automatic + 1U);
  CHECK(d.cancelTransfer().ok()); CHECK(d.takeResult(r).ok());
  CHECK(d.bind(c).ok()); CHECK(d.requestFill(0, 0x77, 1).ok());
  CHECK(d.transferSnapshot().requestId == automatic + 2U && b.calls == 0);
  CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok());
  CHECK(d.requestRead(automatic - 1U, 0, &byte, 1, 2).ok());
  CHECK(d.pollTransfer(automatic - 2U, 1000, 0).is(e::Err::BUSY));
  CHECK(d.pollTransfer(automatic - 1U, 0, 0).inProgress());
  b.ms = 1; CHECK(d.pollTransfer(automatic - 1U, 1, 1).ok());
  CHECK(d.takeTransferResult(automatic - 1U, r).ok() && r.bytesCompleted == 1 && b.calls == 1);
}
static void siblingRequestOperations() {
  Bus b; e::EEPROM24Cxx d; CHECK(d.bind(b.config()).ok()); uint8_t data[20], out[20];
  std::fill(data, data + sizeof(data), 0x19);
  CHECK(d.requestVerifiedWrite(1, 3, data, sizeof(data)).ok()); auto r = finish(d, b, 4);
  CHECK(r.requestId == 1 && r.status.ok() && r.writeCommit == e::WriteCommit::VERIFIED);
  CHECK(d.requestVerifiedFill(2, 3, 0xA9, sizeof(data)).ok()); r = finish(d, b, 4);
  CHECK(r.requestId == 2 && r.status.ok() && r.match && r.bytesVerified == sizeof(data));
  std::fill(data, data + sizeof(data), 0xA9);
  CHECK(d.requestVerify(3, 3, data, sizeof(data)).ok()); r = finish(d, b);
  CHECK(r.requestId == 3 && r.status.ok() && r.match && r.verificationAttempted);
  CHECK(d.requestWrite(4, 3, data, sizeof(data)).ok()); r = finish(d, b, 4);
  CHECK(r.requestId == 4 && r.status.ok() && !r.verificationAttempted);
  CHECK(d.requestFill(5, 3, 0xB7, sizeof(data)).ok()); r = finish(d, b, 4);
  CHECK(r.requestId == 5 && r.status.ok() && r.bytesCompleted == sizeof(data));
  CHECK(d.requestRead(3, out, sizeof(out)).ok()); r = finish(d, b, 4);
  CHECK(r.status.ok() && r.requestId >= e::AUTOMATIC_REQUEST_ID_FIRST && out[0] == 0xB7 && out[19] == 0xB7);
  CHECK(d.requestWrite(3, data, sizeof(data)).ok()); r = finish(d, b, 4); CHECK(r.status.ok());
  CHECK(d.requestVerify(3, data, sizeof(data)).ok()); r = finish(d, b, 4); CHECK(r.status.ok() && r.match);
}
static void synchronousReadContracts() {
  Bus b; e::EEPROM24Cxx d; uint8_t out[8]; std::fill(out, out + 8, 0xCC);
  CHECK(d.readByte(0, out[0]).is(e::Err::NOT_INITIALIZED));
  auto c = b.config(e::DeviceVariant::C04); c.maxRxBytes = 3; CHECK(d.init(c).ok());
  CHECK(d.pageSizeBytes() == 16 && d.pageRemaining(15) == 1 && d.pageRemaining(512) == 0);
  CHECK(d.readOnce(0, out, 0).is(e::Err::INVALID_PARAM));
  CHECK(d.readOnce(0, out, 4).is(e::Err::INVALID_PARAM));
  CHECK(d.readOnce(255, out, 2).is(e::Err::INVALID_PARAM));
  CHECK(d.read(510, out, 3).is(e::Err::ADDRESS_OUT_OF_RANGE));
  CHECK(d.read(0, nullptr, 1).is(e::Err::INVALID_PARAM));
  CHECK(d.read(512, nullptr, 0).ok());
  const auto before = b.calls; CHECK(d.read(254, out, 8).ok()); CHECK(b.calls == before + 3);
  CHECK(out[0] == 0xFF && out[7] == 0xFF && d.currentAddressKnown() && d.currentAddress() == 262);
  CHECK(d.readCurrentAddress(out[0]).is(e::Err::UNSUPPORTED));
  std::fill(out, out + 8, 0xCC); b.failAt = b.calls + 2;
  CHECK(d.read(0, out, 8).is(e::Err::I2C_TIMEOUT));
  CHECK(out[2] == 0xFF && out[3] == 0xCC && out[7] == 0xCC && !d.currentAddressKnown());
  CHECK(d.startRead(0, out, 1).ok()); const auto held = b.calls;
  CHECK(d.readByte(0, out[0]).is(e::Err::BUSY) && b.calls == held);
  CHECK(d.cancel().ok()); CHECK(d.readByte(0, out[0]).is(e::Err::BUSY));
  e::TransferResult r; CHECK(d.takeResult(r).ok()); d.unbind();
  CHECK(!d.isBound() && !d.currentAddressKnown() && d.pageRemaining(0) == 0 && d.pageSizeBytes() == 0);
}
static void currentReadTrackingAndBudgets() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.supportsCurrentAddressRead = true; c.maxRxBytes = 3;
  CHECK(d.bind(c).ok()); uint8_t out[8]{};
  for (uint32_t a = 0; a < 256; ++a) b.memory[a] = static_cast<uint8_t>(a);
  CHECK(d.settingsSnapshot().supportsCurrentAddressRead && !d.currentAddressKnown());
  CHECK(d.startCurrentRead(out, 1).is(e::Err::INVALID_PARAM)); CHECK(b.calls == 0);
  CHECK(d.readByte(254, out[0]).ok() && out[0] == 254);
  CHECK(d.currentAddress() == 255 && d.currentAddressKnown());
  CHECK(d.readCurrentAddress(out[0]).ok() && out[0] == 255 && d.currentAddress() == 0);
  CHECK(b.frames.back().op == 'c' && b.frames.back().address == 255);
  CHECK(d.requestCurrentRead(71, out, 5).ok()); const auto before = b.calls;
  CHECK(d.pollTransfer(70, b.ms, 1).is(e::Err::BUSY) && b.calls == before);
  CHECK(d.pollTransfer(71, b.ms, 1).inProgress()); CHECK(b.calls == before + 1);
  CHECK(d.currentAddress() == 3 && d.transferSnapshot().kind == e::TransferKind::CURRENT_READ);
  auto r = finish(d, b); CHECK(r.requestId == 71 && r.status.ok() && r.bytesCompleted == 5 && r.address == 0);
  CHECK(out[0] == 0 && out[4] == 4 && d.currentAddress() == 5);
  const auto cached = b.calls; d.invalidateCurrentAddress(); CHECK(!d.currentAddressKnown() && b.calls == cached);
  CHECK(d.requestCurrentRead(out, 1).is(e::Err::INVALID_PARAM));
  CHECK(d.readByte(7, out[0]).ok()); CHECK(d.startCurrentRead(out, 2).ok());
  d.invalidateCurrentAddress(); const auto invalidated = b.calls;
  CHECK(d.poll(b.ms).is(e::Err::INVALID_PARAM) && b.calls == invalidated);
  CHECK(d.takeResult(r).ok() && r.bytesCompleted == 0);
  CHECK(d.readByte(7, out[0]).ok()); CHECK(d.startCurrentRead(out, 2).ok());
  CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok()); CHECK(d.currentAddress() == 8);
  b.failAt = b.calls + 1; std::fill(out, out + 8, 0xCC);
  CHECK(d.readCurrentAddress(out, 2).is(e::Err::I2C_TIMEOUT));
  CHECK(out[0] == 0xCC && out[1] == 0xCC && !d.currentAddressKnown());
  b.failAt = 0; CHECK(d.readByte(254, out[0]).ok());
  const auto range = b.calls; CHECK(d.startCurrentRead(out, 2).is(e::Err::ADDRESS_OUT_OF_RANGE));
  CHECK(d.readCurrentAddress(out, 2).is(e::Err::ADDRESS_OUT_OF_RANGE) && b.calls == range);
  CHECK(d.readCurrentAddress(nullptr, 0).ok() && d.currentAddress() == 255);
  CHECK(d.probe().ok() && !d.currentAddressKnown()); // Fallback random-read probes don't seed ownership.
  c.i2cProbe = Bus::probe; CHECK(d.bind(c).ok()); CHECK(d.readByte(3, out[0]).ok());
  CHECK(d.probe().ok() && d.currentAddress() == 4 && d.currentAddressKnown());
  b.failAt = b.calls + 1; CHECK(!d.probe().ok() && !d.currentAddressKnown());
}
static void currentWritePointerAndGenericBanks() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.supportsCurrentAddressRead = true;
  CHECK(d.bind(c).ok()); uint8_t bytes[4] = {1, 2, 3, 4};
  CHECK(d.startWrite(6, bytes, 2).ok()); CHECK(d.poll(0).inProgress());
  CHECK(!d.currentAddressKnown() && d.settingsSnapshot().writeCyclePending);
  CHECK(d.readCurrentAddress(bytes[0]).is(e::Err::BUSY));
  b.ms = 6; CHECK(d.poll(6, 0).ok()); e::TransferResult r; CHECK(d.takeResult(r).ok());
  CHECK(d.currentAddressKnown() && d.currentAddress() == 0);
  CHECK(d.readCurrentAddress(bytes[0]).ok() && b.frames.back().address == 0);
  CHECK(d.startWrite(14, bytes, 2).ok()); CHECK(d.poll(b.ms).inProgress());
  CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok()); b.ms += 6; d.tick(b.ms);
  CHECK(d.currentAddressKnown() && d.currentAddress() == 8);
  CHECK(d.startWrite(22, bytes, 2).ok()); CHECK(d.poll(b.ms).inProgress());
  d.invalidateCurrentAddress(); b.ms += 6; CHECK(d.poll(b.ms).ok()); CHECK(d.takeResult(r).ok());
  CHECK(!d.currentAddressKnown());
  CHECK(d.startWrite(30, bytes, 2).ok()); CHECK(d.poll(b.ms).inProgress());
  d.end(); CHECK(d.takeResult(r).ok()); b.ms += 6; d.tick(b.ms); CHECK(!d.currentAddressKnown());
  c = b.config(e::DeviceVariant::C04); c.supportsCurrentAddressRead = true; CHECK(d.bind(c).ok());
  CHECK(d.readOnce(250, bytes, 2).ok() && d.currentAddress() == 252);
  CHECK(d.startCurrentRead(bytes, 5).is(e::Err::ADDRESS_OUT_OF_RANGE));
  CHECK(d.startCurrentRead(bytes, 4).ok()); r = finish(d, b);
  CHECK(r.status.ok() && b.frames.back().slave == 0x50 && !d.currentAddressKnown());
  CHECK(d.readByte(256, bytes[0]).ok() && d.currentAddress() == 257);
  CHECK(d.readCurrentAddress(bytes[0]).ok() && b.frames.back().slave == 0x51 && b.frames.back().address == 257);
  CHECK(d.startWrite(258, bytes, 1).ok()); r = finish(d, b); CHECK(r.status.ok() && !d.currentAddressKnown());
}
static void updateSkipsAndVerification() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); CHECK(d.bind(c).ok());
  uint8_t data[20]; std::fill(data, data + 20, 0xFF);
  CHECK(d.startUpdate(3, data, 20).ok()); CHECK(b.calls == 0);
  auto r = finish(d, b, 1);
  CHECK(r.status.ok() && r.kind == e::TransferKind::UPDATE && r.bytesSkipped == 20 && r.bytesCompleted == 20);
  CHECK(r.bytesAccepted == 0 && r.bytesCompared == 20 && r.comparisonAttempted && r.compareStatus.ok());
  CHECK(r.writeCommit == e::WriteCommit::NOT_APPLICABLE && r.writeStatus.ok() && b.writes == 0);
  data[6] = 0x12; // Changes just the middle page chunk; first/last remain untouched.
  CHECK(d.requestUpdate(71, 3, data, 20, true).ok()); r = finish(d, b, 2);
  CHECK(r.status.ok() && r.requestId == 71 && r.kind == e::TransferKind::VERIFIED_UPDATE);
  CHECK(r.bytesSkipped == 12 && r.bytesAccepted == 8 && r.bytesCompleted == 20 && r.bytesCompared == 20);
  CHECK(r.bytesVerified == 20 && r.verificationAttempted && r.match && r.writeCommit == e::WriteCommit::VERIFIED);
  CHECK(b.writes == 1 && std::equal(data, data + 20, b.memory.begin() + 3));
  c.maxRxBytes = 3; c.maxTxBytes = 5; CHECK(d.bind(c).ok());
  data[0] = 0x44; CHECK(d.requestUpdate(3, data, 20).ok()); r = finish(d, b, 3);
  CHECK(r.status.ok() && r.bytesSkipped == 17 && r.bytesAccepted == 3 && r.bytesCompared == 20);
  const auto writes = b.writes;
  CHECK(d.startUpdate(256, nullptr, 0, true).ok()); CHECK(d.takeResult(r).ok());
  CHECK(r.status.ok() && r.match && b.writes == writes && !r.comparisonAttempted);
  CHECK(d.startUpdate(0, nullptr, 1).is(e::Err::INVALID_PARAM));
  CHECK(d.requestUpdate(0, 0, data, 1).is(e::Err::INVALID_PARAM));
}
static void updateFailuresAndDeadlines() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); CHECK(d.bind(c).ok()); uint8_t data[16]{};
  CHECK(d.startUpdate(0, data, 16).ok()); CHECK(d.poll(0, 1).inProgress());
  CHECK(b.reads == 1 && b.writes == 0 && d.transferSnapshot().bytesCompared == 8);
  CHECK(d.cancel().ok()); e::TransferResult r; CHECK(d.takeResult(r).ok());
  CHECK(r.compareStatus.ok() && r.writeStatus.inProgress() && r.bytesAccepted == 0 && !d.settingsSnapshot().writeCyclePending);
  b.failAt = b.calls + 1;
  CHECK(d.startUpdate(0, data, 16).ok()); r = finish(d, b);
  CHECK(r.status.is(e::Err::I2C_TIMEOUT) && r.compareStatus.is(e::Err::I2C_TIMEOUT));
  CHECK(r.bytesCompared == 0 && r.failedChunkLength == 8 && b.writes == 0);
  b.failAt = b.calls + 2; b.acceptFailedWrite = true;
  CHECK(d.startUpdate(0, data, 16, true).ok()); r = finish(d, b, 4);
  CHECK(r.writeStatus.is(e::Err::I2C_TIMEOUT) && r.compareStatus.ok() && r.bytesCompared == 8);
  CHECK(r.writeCommit == e::WriteCommit::INDETERMINATE && b.writes == 1 && !r.verificationAttempted);
  CHECK(d.settingsSnapshot().writeCyclePending); b.ms += 6; d.tick(b.ms);
  b.failAt = 0; b.acceptFailedWrite = false; b.callbackAdvance = 4;
  CHECK(d.startUpdate(8, data, 8, false, 3).ok()); r = finish(d, b, 4);
  CHECK(r.state == e::TransferState::TIMED_OUT && r.bytesCompared == 8 && b.writes == 1);
  CHECK(r.writeStatus.inProgress() && r.compareStatus.ok() && !d.settingsSnapshot().writeCyclePending);
  b.callbackAdvance = 0; b.writeProtected = true;
  CHECK(d.startUpdate(8, data, 8, true).ok()); r = finish(d, b);
  CHECK(r.status.is(e::Err::VERIFY_MISMATCH) && r.bytesAccepted == 8 && r.bytesSkipped == 0);
  CHECK(r.writeCommit == e::WriteCommit::ACCEPTED && r.verifyStatus.is(e::Err::VERIFY_MISMATCH));
}
static void skippedUpdateEndsAtDeadline() {
  uint8_t data[8]; std::memset(data, 0xFF, sizeof(data)); e::TransferResult r;
  for (const bool verify : {false, true}) for (const bool equal : {true, false}) {
    Bus b; e::EEPROM24Cxx d; CHECK(d.bind(b.config()).ok()); b.callbackAdvance = 3; b.memory[7] = equal ? 0xFF : 0;
    CHECK(d.startUpdate(0, data, 8, verify, 3).ok()); CHECK(d.poll(0, 50).is(e::Err::TIMEOUT));
    CHECK(d.takeResult(r).ok() && r.compareStatus.ok() && r.bytesCompared == 8 && b.writes == 0);
    CHECK(r.writeStatus.is(equal ? e::Err::OK : e::Err::IN_PROGRESS)); // A different byte still needs its write.
    CHECK(r.bytesSkipped == (equal ? 8U : 0U) && r.bytesCompleted == r.bytesSkipped);
    CHECK(r.bytesAccepted == 0 && r.bytesVerified == 0 && r.writeCommit == e::WriteCommit::NOT_APPLICABLE);
  }
  // One equal chunk of two says nothing about the write of the other one.
  Bus b; e::EEPROM24Cxx d; CHECK(d.bind(b.config()).ok()); b.callbackAdvance = 3; uint8_t two[16]{};
  std::memset(two, 0xFF, 8); CHECK(d.startUpdate(0, two, 16, false, 3).ok()); CHECK(d.poll(0, 50).is(e::Err::TIMEOUT));
  CHECK(d.takeResult(r).ok() && r.bytesSkipped == 8 && r.writeStatus.inProgress());
}
static void currentReadFaultsAndWriteReadiness() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); c.supportsCurrentAddressRead = true; c.i2cProbe = Bus::probe;
  CHECK(d.bind(c).ok()); uint8_t data[2] = {0xCC, 0xCC}; e::TransferResult r;
  CHECK(d.readByte(3, data[0]).ok()); b.failure = e::TransportResult::Ok(1, 2); b.failAt = b.calls + 1;
  CHECK(d.startCurrentRead(data, 2).ok()); CHECK(d.poll(b.ms).is(e::Err::I2C_ERROR));
  CHECK(d.takeResult(r).ok() && r.bytesCompleted == 0 && data[1] == 0xCC && !d.currentAddressKnown());
  b.failAt = 0; CHECK(d.readByte(3, data[0]).ok());
  CHECK(d.startCurrentRead(data, 2, 2).ok()); b.callbackAdvance = 3;
  CHECK(d.poll(b.ms).is(e::Err::TIMEOUT)); CHECK(d.takeResult(r).ok());
  CHECK(r.bytesCompleted == 2 && d.currentAddressKnown() && d.currentAddress() == 6);
  b.callbackAdvance = 0; CHECK(d.startWrite(6, data, 2).ok()); CHECK(d.poll(b.ms).inProgress());
  b.failAt = b.calls + 1; b.failure = e::TransportResult::Error(e::TransportCode::BUS_ERROR);
  CHECK(d.poll(b.ms).is(e::Err::I2C_BUS)); CHECK(d.takeResult(r).ok());
  CHECK(!d.currentAddressKnown() && d.settingsSnapshot().writeCyclePending);
  b.ms += 6; d.tick(b.ms); CHECK(!d.currentAddressKnown() && !d.settingsSnapshot().writeCyclePending);
  b.failAt = 0; CHECK(d.readByte(3, data[0]).ok());
  CHECK(d.requestCurrentRead(8, nullptr, 0).ok()); CHECK(d.takeTransferResult(8, r).ok());
  CHECK(r.kind == e::TransferKind::CURRENT_READ && r.bytesCompleted == 0 && d.currentAddress() == 4);
}
static void updateCancellationAndSkipEvidence() {
  Bus b; e::EEPROM24Cxx d; auto c = b.config(); CHECK(d.bind(c).ok()); uint8_t data[16]{};
  std::fill(data, data + 8, 0xFF); CHECK(d.startUpdate(0, data, 16, true).ok());
  CHECK(d.poll(0, 2).inProgress()); CHECK(b.reads == 2 && b.writes == 0);
  CHECK(d.transferSnapshot().bytesSkipped == 8 && d.transferSnapshot().bytesCompared == 16);
  CHECK(d.poll(0, 1).inProgress()); CHECK(d.cancel().ok()); e::TransferResult r; CHECK(d.takeResult(r).ok());
  CHECK(r.bytesCompleted == 8 && r.bytesSkipped == 8 && r.bytesAccepted == 8 && r.failedChunkOffset == 8);
  CHECK(r.failedChunkLength == 8 && r.compareStatus.ok() && r.writeStatus.ok() && !r.verificationAttempted);
  const auto calls = b.calls; d.end(); CHECK(d.bind(c).is(e::Err::BUSY)); d.tick(6); b.ms = 6;
  CHECK(d.bind(c).ok() && b.calls == calls);
  CHECK(d.startUpdate(0, data, 16, true).ok()); CHECK(d.poll(6, 2).inProgress());
  CHECK(d.transferSnapshot().bytesSkipped == 16 && d.transferSnapshot().writeStatus.ok());
  CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok());
  CHECK(r.bytesAccepted == 0 && r.bytesCompleted == 16 && r.writeCommit == e::WriteCommit::NOT_APPLICABLE);
  CHECK(!r.verificationAttempted && b.writes == 1 && !d.settingsSnapshot().writeCyclePending);
}
int main() {
  struct Test { const char* name; void (*run)(); };
  const Test tests[] = {{"lifecycle and validation", lifecycleAndValidation}, {"geometry validation", geometryValidation},
    {"pages and all presets", pagesAndAllPresets}, {"bank boundaries", bankBoundaries},
    {"timing and ACK polling", timingAndAckPolling}, {"passive health and read failure", healthAndReadFailures},
    {"WP readback and fill", writeProtectionAndFill}, {"write evidence and no replay", writeEvidenceAndNoReplay},
    {"cancellation deadlines rollover", cancellationDeadlineAndRollover}, {"ACK faults and buffer limits", ackFaultsAndBufferLimits},
    {"ACK answer returned after the write time", ackAnswerReturnedAfterWriteTime},
    {"clockless wait starts after the write", clocklessWaitStartsAfterWrite},
    {"clockless wait needs a later time", clocklessWaitNeedsLaterTime},
    {"clock change during a clockless wait", clockChangesDuringClocklessWait},
    {"pending write cycle without a clock", pendingWriteCycleWithoutClock},
    {"pending write cycle with a clock", pendingWriteCycleWithClock}, {"clock steps", clockSteps},
    {"chip restart", chipRestart}, {"refused before traffic", refusedBeforeTraffic},
    {"refused calls change nothing", refusedCallsChangeNothing}, {"transfers per poll", transfersPerPoll},
    {"an expired wait stays expired", expiredWaitStaysExpired},
    {"an expired deadline stays expired", expiredDeadlineStaysExpired},
    {"address NACK with pointer bytes", addressNackWithPointerBytes},
    {"a skipped update ends at its deadline", skippedUpdateEndsAtDeadline},
    {"post-callback deadlines and short reads", postCallbackDeadlinesAndShortRead},
    {"verification evidence and lifecycle", verificationEvidenceAndLifecycle},
    {"bank ACK and ended barrier", bankAckAndEndedBarrier},
    {"cached diagnostics and error vocabulary", cachedDiagnosticsAndErrorVocabulary},
    {"request identity and stale actions", requestIdentityAndStaleActions},
    {"request IDs and admission validation", requestIdsAndAdmissionValidation},
    {"sibling request operations", siblingRequestOperations},
    {"synchronous read contracts", synchronousReadContracts},
    {"current read tracking and budgets", currentReadTrackingAndBudgets},
    {"current write pointer and generic banks", currentWritePointerAndGenericBanks},
    {"update skips and verification", updateSkipsAndVerification},
    {"update failures and deadlines", updateFailuresAndDeadlines},
    {"current read faults and write readiness", currentReadFaultsAndWriteReadiness},
    {"update cancellation and skip evidence", updateCancellationAndSkipEvidence}};
  for (const auto& test : tests) { const int before = failures; test.run(); if (before == failures) std::printf("[PASS] %s\n", test.name); }
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
