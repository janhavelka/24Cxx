#include "EEPROM24Cxx/BlockingMemory.h"
#include <cstdio>
#include <cstring>
#include <cmath>
#include <functional>
#include <limits>

namespace e = EEPROM24Cxx;
namespace m = EEPROM24Cxx::memory;
#define CHECK(x) do { if (!(x)) { std::printf("[FAIL] field helpers line %d: %s\n", __LINE__, #x); return 1; } } while (false)

struct Model {
  uint8_t data[256]{};
  uint8_t pointer = 0;
  uint32_t ms = 0, readyAt = 0;
  unsigned writes = 0, calls = 0, failAt = 0;
  uint32_t waitOverrun = 0, callMs = 0;
  bool wp = false, stalled = false, advanceClockSample = false;
  // One call under test: its limit counts from its first look at the clock.
  uint32_t limit = 0, started = 0; unsigned samples = 0, jumpAt = 0; bool late = false;
  void watch(uint32_t newLimit, unsigned newJumpAt) { limit = newLimit; samples = 0; jumpAt = newJumpAt; late = false; }
  static uint32_t clock(void* user) {
    auto& model = *static_cast<Model*>(user);
    if (model.advanceClockSample) ++model.ms;
    if (++model.samples == model.jumpAt) model.ms += 100;
    if (model.samples == 1) model.started = model.ms;
    return model.ms;
  }
  void frame() { ++calls; if (limit && ms - started >= limit) late = true; ms += callMs; }
  static void wait(uint32_t milliseconds, void* user) {
    auto& model = *static_cast<Model*>(user);
    if (!model.stalled) model.ms += milliseconds + model.waitOverrun;
  }
  static e::TransportResult read(uint8_t, const uint8_t* tx, size_t txLength,
      uint8_t* rx, size_t length, uint32_t, void* user) {
    auto& model = *static_cast<Model*>(user);
    model.frame();
    if (model.ms - model.readyAt >= 0x80000000U) return e::TransportResult::Error(e::TransportCode::NACK_ADDRESS);
    if (model.failAt == model.calls) {
      std::memset(rx, 0xDE, length);
      return e::TransportResult::Error(e::TransportCode::TIMEOUT);
    }
    if (txLength) model.pointer = tx[0];
    for (size_t i = 0; i < length; ++i) rx[i] = model.data[model.pointer++];
    return e::TransportResult::Ok(txLength, length);
  }
  static e::TransportResult write(uint8_t, const uint8_t* tx, size_t length, uint32_t, void* user) {
    auto& model = *static_cast<Model*>(user);
    ++model.writes; model.frame();
    if (model.ms - model.readyAt >= 0x80000000U) return e::TransportResult::Error(e::TransportCode::NACK_ADDRESS, 0, e::WriteCommit::NOT_COMMITTED);
    if (model.failAt == model.calls) return e::TransportResult::Error(e::TransportCode::TIMEOUT);
    const uint8_t page = static_cast<uint8_t>(tx[0] & 0xF8U);
    for (size_t i = 1; i < length; ++i) {
      const uint8_t address = static_cast<uint8_t>(page | ((tx[0] + i - 1U) & 7U));
      if (!model.wp) model.data[address] = tx[i];
    }
    model.pointer = static_cast<uint8_t>(page | ((tx[0] + length - 1U) & 7U));
    model.readyAt = model.ms + 5;
    return e::TransportResult::Ok(length, 0);
  }
  e::Config config() {
    e::Config c;
    c.i2cWrite = write; c.i2cWriteRead = read; c.i2cUser = this;
    c.nowMs = clock; c.timeUser = this; c.maxRxBytes = 3; c.maxTxBytes = 6;
    c.supportsCurrentAddressRead = true;
    return c;
  }
};

// An earlier write cycle costs the next call time out of its own deadline, not an answer BUSY.
static int earlierWriteCycle() {
  Model model; e::EEPROM24Cxx device; e::BlockingMemory field(device, Model::wait, &model);
  CHECK(field.bind(model.config()).ok());
  constexpr int32_t WRITE_CYCLE = 10, TRANSFER_ACTIVE = 2, RESULT_PENDING = 7;
  const uint8_t value = 0x5A; uint8_t bytes[4]{}; uint32_t number = 0, leftAt = 0; unsigned calls = 0;
  // Leaves a write cycle behind. The driver waits 5 ms for it from now, the model needs 4 ms.
  const auto leaveCycle = [&]() {
    const bool left = field.writeByte(0, value, 1).is(e::Err::TIMEOUT) && device.settingsSnapshot().writeCyclePending;
    leftAt = model.ms; calls = model.calls; return left;
  };
  const std::function<e::Status(uint32_t)> methods[] = {
      [&](uint32_t limit) { return field.read(0, bytes, 4, limit); },
      [&](uint32_t limit) { return field.readByte(0, bytes[0], limit); },
      [&](uint32_t limit) { return field.readOnce(0, bytes, 1, limit); },
      [&](uint32_t limit) { return field.readCurrentAddress(bytes, 1, limit); },
      [&](uint32_t limit) { return field.readUint32Le(0, number, limit); },
      [&](uint32_t limit) { return field.verify(0, &value, 1, limit); },
      [&](uint32_t limit) { return field.verifyOnce(0, &value, 1, limit); },
      [&](uint32_t limit) { return field.crc32(0, 8, number, limit); },
      [&](uint32_t limit) { return field.write(0, &value, 1, limit); },
      [&](uint32_t limit) { return field.writeOnce(0, &value, 1, limit); },
      [&](uint32_t limit) { return field.fill(0, value, 1, limit); },
      [&](uint32_t limit) { return field.writeVerify(0, &value, 1, limit); },
      [&](uint32_t limit) { return field.fillVerify(0, value, 1, limit); },
      [&](uint32_t limit) { return field.update(0, &value, 1, true, limit); },
  };
  for (const auto& method : methods) {
    CHECK(leaveCycle() && method(1000).ok() && model.ms >= leftAt + 5);
    // The deadline comes first: nothing is sent and the evidence of the earlier write stays.
    CHECK(leaveCycle()); const auto request = field.lastResult().requestId; const e::Status late = method(5);
    CHECK(late.is(e::Err::TIMEOUT) && late.detail == WRITE_CYCLE && model.ms == leftAt + 5 && model.calls == calls);
    CHECK(field.lastResult().requestId == request && field.lastResult().bytesAccepted == 1);
    // One deadline covers the wait and the transfer: 1 ms is left for a callback that takes 1 ms.
    CHECK(leaveCycle()); model.callMs = 1; const e::Status shared = method(6); model.callMs = 0;
    CHECK(shared.is(e::Err::TIMEOUT) && shared.detail == 0 && model.ms == leftAt + 6 && model.calls == calls + 1 && field.waitUntilReady().ok());
  }
  CHECK(leaveCycle() && field.readByte(0, bytes[0], 6).ok() && bytes[0] == value && model.ms == leftAt + 5);
  CHECK(leaveCycle()); const e::Status shared = field.writeByte(1, 0x33, 6);
  CHECK(shared.is(e::Err::TIMEOUT) && shared.detail == 0 && model.ms == leftAt + 6 && model.calls == calls + 1);
  CHECK(field.lastResult().address == 1 && field.lastResult().bytesAccepted == 1 && field.waitUntilReady().ok() && model.data[1] == 0x33);
  // A clock that stands still ends the wait too.
  CHECK(leaveCycle()); model.stalled = true;
  CHECK(field.readByte(0, bytes[0]).is(e::Err::TIMEOUT) && model.calls == calls); model.stalled = false;
  // A wrong argument has its own answer. A missing buffer does not even wait.
  CHECK(field.read(0, nullptr, 1).is(e::Err::INVALID_PARAM) && model.ms == leftAt);
  CHECK(field.read(255, bytes, 2).is(e::Err::ADDRESS_OUT_OF_RANGE) && model.calls == calls);
  // Only the owner can end his transfer and take his result: BUSY at once, also during its write cycle.
  CHECK(device.startWrite(0, &value, 1).ok() && device.poll(model.ms, 1).inProgress()); leftAt = model.ms; calls = model.calls;
  for (const int32_t detail : {TRANSFER_ACTIVE, RESULT_PENDING}) {
    for (const auto& method : methods) { const e::Status owned = method(1000); CHECK(owned.is(e::Err::BUSY) && owned.detail == detail); }
    if (detail == TRANSFER_ACTIVE) CHECK(device.cancel().ok());
  }
  e::TransferResult result; CHECK(device.takeResult(result).ok());
  const e::Status rebind = field.begin(model.config()); // Has no deadline.
  CHECK(rebind.is(e::Err::BUSY) && rebind.detail == WRITE_CYCLE && model.ms == leftAt && model.calls == calls);
  CHECK(field.readByte(0, bytes[0]).ok());
  // No frame starts at or after the limit of the call, wherever the clock moves on: with
  // every look at it, or in one jump because the task was stopped. Also when it wraps.
  for (const uint32_t startMs : {1000U, 0xFFFFFFF0U}) for (const bool cycle : {false, true}) for (const auto& method : methods) {
    for (uint32_t limit = 1; limit <= 40; ++limit) for (const unsigned jumpAt : {0U, 2U, 3U, 4U, 5U, 6U, 7U, 8U}) {
      CHECK(field.waitUntilReady().ok()); model.ms = model.readyAt = startMs; // Nothing is pending any more.
      CHECK(field.readByte(0, bytes[0]).ok()); if (cycle) CHECK(leaveCycle());
      calls = model.calls; model.watch(limit, jumpAt); model.advanceClockSample = jumpAt == 0;
      const e::Status s = method(limit); const bool sent = model.calls != calls;
      model.advanceClockSample = false; CHECK(!model.late && (s.ok() || s.is(e::Err::TIMEOUT)));
      if (!cycle && (jumpAt == 2 || jumpAt == 3)) // Between the start of the call and its first poll.
        CHECK(!sent && s.is(e::Err::TIMEOUT) && s.detail == 0 && field.lastResult().state == e::TransferState::TIMED_OUT && field.lastResult().bytesAccepted == 0);
      if (cycle && jumpAt == 0 && limit <= 5) CHECK(!sent && s.detail == WRITE_CYCLE && field.lastResult().bytesAccepted == 1); // The wait took it all.
      CHECK(!device.settingsSnapshot().resultPending && !device.isTransferBusy()); model.watch(0, 0);
    }
  }
  return 0;
}

int main() {
  if (earlierWriteCycle() != 0) return 1;
  uint8_t bytes[8]{};
  m::encodeUint32Le(0x78563412U, bytes);
  CHECK(bytes[0] == 0x12 && bytes[1] == 0x34 && bytes[2] == 0x56 && bytes[3] == 0x78);
  CHECK(m::decodeUint32Le(bytes) == 0x78563412U && m::decodeUint32Be(bytes) == 0x12345678U);
  m::encodeUint64Be(UINT64_C(0x0123456789ABCDEF), bytes);
  CHECK(bytes[0] == 1 && bytes[7] == 0xEF && m::decodeUint64Be(bytes) == UINT64_C(0x0123456789ABCDEF));
  m::encodeInt32Le(INT32_MIN, bytes); CHECK(m::decodeInt32Le(bytes) == INT32_MIN);
  m::encodeInt64Le(INT64_MIN, bytes); CHECK(m::decodeInt64Le(bytes) == INT64_MIN);
  m::encodeFloatLe(1.0F, bytes); CHECK(m::decodeUint32Le(bytes) == 0x3F800000U);
  m::encodeDoubleLe(-0.0, bytes); CHECK(m::decodeUint64Le(bytes) == UINT64_C(0x8000000000000000));
  CHECK(std::signbit(m::decodeDoubleLe(bytes)));
  const uint8_t vector[]{'1','2','3','4','5','6','7','8','9'};
  CHECK(m::crc32(vector, sizeof(vector)) == 0xCBF43926U);
  CHECK((m::crc32Update(m::crc32Update(0xFFFFFFFFU, vector, 4), vector + 4, 5) ^ 0xFFFFFFFFU) == 0xCBF43926U);
  CHECK(m::crc32(nullptr, 0) == 0);
  CHECK(m::fitsRange(256, 256, 0) && !m::fitsRange(256, 255, 2));
  CHECK(!m::fitsRange(256, UINT32_MAX, 1) && !m::fitsRange(256, 1, std::numeric_limits<size_t>::max()));
  const auto geometry = e::geometryFor(e::DeviceVariant::ZETTA_ZD24C02B);
  CHECK(m::pageStart(geometry, 255) == 248 && m::pageRemaining(geometry, 255) == 1);
  CHECK(m::bankRemaining(geometry, 255) == 1 && m::bankRemaining(geometry, 256) == 0);

  Model model; e::EEPROM24Cxx device; e::BlockingMemory field(device, Model::wait, &model);
  CHECK(field.bind(model.config()).ok() && model.calls == 0);
  e::BlockingMemory missingWait(device, nullptr);
  CHECK(missingWait.writeByte(0, 1).is(e::Err::INVALID_CONFIG) && model.calls == 0);
  CHECK(field.writeByte(0, 1, 0).is(e::Err::INVALID_PARAM) && model.calls == 0);
  CHECK(field.writeUint32Le(6, 0x78563412U).ok());
  CHECK(model.writes == 2 && model.ms >= model.readyAt);
  CHECK(model.data[6] == 0x12 && model.data[9] == 0x78);
  CHECK(field.lastResult().bytesCompleted == 4 && !device.isTransferBusy());
  uint32_t u32 = 0;
  CHECK(field.readUint32Le(6, u32).ok() && u32 == 0x78563412U);
  const auto calls = model.calls;
  CHECK(field.writeOnce(7, bytes, 2).is(e::Err::INVALID_PARAM));
  CHECK(field.readOnce(0, bytes, 4).is(e::Err::INVALID_PARAM));
  CHECK(field.readOnce(0, bytes, 0).is(e::Err::INVALID_PARAM));
  CHECK(field.writeOnce(0, bytes, 0).is(e::Err::INVALID_PARAM));
  CHECK(field.writeUint32Le(254, 1).is(e::Err::ADDRESS_OUT_OF_RANGE));
  CHECK(model.calls == calls);
  model.failAt = model.calls + 2;
  u32 = 0xCAFEBABEU;
  CHECK(field.readUint32Le(6, u32).is(e::Err::I2C_TIMEOUT) && u32 == 0xCAFEBABEU);
  CHECK(field.lastResult().bytesCompleted == 3);
  model.failAt = 0;
  CHECK(field.writeFloat32Le(15, 1.25F).ok()); float f32 = 0;
  CHECK(field.readFloat32Le(15, f32).ok() && f32 == 1.25F);
  CHECK(field.writeFloat64Le(23, -8.125).ok()); double f64 = 0;
  CHECK(field.readFloat64Le(23, f64).ok() && f64 == -8.125);
  CHECK(field.writeBool(40, true).ok()); bool flag = false;
  CHECK(field.readBool(40, flag).ok() && flag);
  std::memcpy(model.data + 64, vector, sizeof(vector));
  uint32_t crc = 0;
  CHECK(field.crc32(64, sizeof(vector), crc).ok() && crc == 0xCBF43926U);
  model.failAt = model.calls + 2; crc = 0xCAFEU;
  CHECK(field.crc32(0, sizeof(model.data), crc).is(e::Err::I2C_TIMEOUT) && crc == 0xCAFEU);
  model.failAt = 0;
  CHECK(field.readByte(63, bytes[0]).ok());
  CHECK(field.readCurrentAddress(bytes[0]).ok() && bytes[0] == '1');
  model.advanceClockSample = true; crc = 0xCAFEU;
  CHECK(field.crc32(64, 1, crc, 4).is(e::Err::TIMEOUT) && crc == 0xCAFEU);
  model.advanceClockSample = false;

  const unsigned writesBeforeUpdate = model.writes;
  CHECK(field.update(64, vector, sizeof(vector)).ok());
  CHECK(model.writes == writesBeforeUpdate && field.lastResult().bytesSkipped == sizeof(vector));
  CHECK(field.updateByte(64, 0xEE).ok() && model.writes == writesBeforeUpdate + 1 && model.data[64] == 0xEE);
  model.wp = true;
  CHECK(field.writeVerify(64, vector, sizeof(vector)).is(e::Err::VERIFY_MISMATCH));
  CHECK(field.lastResult().writeStatus.ok() && field.lastResult().verifyStatus.is(e::Err::VERIFY_MISMATCH));
  model.wp = false;

  // Owner work cannot be consumed by a convenience call that fails admission.
  CHECK(device.requestRead(77, 0, bytes, 1).ok());
  CHECK(field.readByte(0, bytes[1]).is(e::Err::BUSY));
  const unsigned beforeOwnerWait = model.calls;
  const auto activeWait = field.waitUntilReady();
  CHECK(activeWait.is(e::Err::BUSY) && activeWait.detail == static_cast<int32_t>(e::BusyDetail::TRANSFER_ACTIVE));
  CHECK(device.transferSnapshot().requestId == 77);
  CHECK(device.cancelTransfer(77).ok()); e::TransferResult result;
  const auto pendingWait = field.waitUntilReady();
  CHECK(pendingWait.is(e::Err::BUSY) && pendingWait.detail == static_cast<int32_t>(e::BusyDetail::RESULT_PENDING));
  CHECK(device.transferSnapshot().requestId == 77 && model.calls == beforeOwnerWait);
  CHECK(device.takeTransferResult(77, result).ok());

  // Local typed buffers are released even when a write times out mid-cycle.
  CHECK(field.writeUint32Le(80, 0x12345678U, 1).is(e::Err::TIMEOUT));
  CHECK(!device.isTransferBusy() && !device.settingsSnapshot().resultPending && device.settingsSnapshot().writeCyclePending);
  const unsigned afterTimeout = model.writes;
  CHECK(field.waitUntilReady().ok() && model.writes == afterTimeout);
  CHECK(field.lastResult().status.is(e::Err::TIMEOUT));
  model.failAt = model.calls + 1;
  CHECK(field.writeByte(90, 0x11).is(e::Err::I2C_TIMEOUT));
  CHECK(field.lastResult().writeCommit == e::WriteCommit::INDETERMINATE);
  CHECK(field.waitUntilReady().ok() && model.writes == afterTimeout + 1);
  model.failAt = 0;
  model.stalled = true;
  CHECK(field.writeByte(100, 0x55).is(e::Err::TIMEOUT));
  CHECK(model.writes == afterTimeout + 2 && device.settingsSnapshot().writeCyclePending);
  CHECK(field.waitUntilReady().is(e::Err::TIMEOUT));
  model.stalled = false;
  CHECK(field.waitUntilReady().ok());

  // A scheduler delay can exceed the requested wait and the caller's deadline.
  CHECK(field.writeByte(101, 0x66, 1).is(e::Err::TIMEOUT));
  const unsigned beforeOverrun = model.calls;
  const auto timedOutRequest = field.lastResult().requestId;
  model.waitOverrun = 10;
  CHECK(field.waitUntilReady(2).is(e::Err::TIMEOUT));
  CHECK(model.calls == beforeOverrun && !device.settingsSnapshot().writeCyclePending);
  CHECK(field.lastResult().requestId == timedOutRequest && field.lastResult().status.is(e::Err::TIMEOUT));
  CHECK(field.waitUntilReady(2).ok());
  std::puts("[PASS] field codecs, typed access, CRC, update, deadlines and retained write evidence");
  return 0;
}
