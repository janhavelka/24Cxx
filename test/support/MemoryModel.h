// A 24Cxx memory with its bus and clock on the PC. The bytes and times come from the data sheets, not from the driver.
#pragma once

#include <EEPROM24Cxx/Types.h>

#include <functional>
#include <vector>

#include "testkit/testkit_console.h"
#include "testkit/testkit_i2c.h"

/// Answers like the I2C driver of an ESP32: only a probe can say that nobody acknowledged.
class MemoryModel final : public testkit::I2cBus {
 public:
  /// Before: the chip got nothing. After: it took all, but the answer is lost.
  enum class Fault : uint8_t { None, Before, After };

  EEPROM24Cxx::Geometry g;
  std::vector<uint8_t> memory, page, uid;
  uint8_t device = 0x50;
  bool isGone = false, isProtected = false, isLocked = false, isStuck = false;
  bool hasDeadLock = false;      // takes the lock command, but stays open
  bool writesAtRestart = false;  // begins the write cycle at a repeated Start too, against the data sheets
  unsigned refusals = 0;         // so many bytes for the page get no acknowledge, though it is open
  uint64_t us = 0, busyUntil = 0;
  uint32_t pointer = 0;
  unsigned transfers = 0, writes = 0, resets = 0, lockCommands = 0;
  unsigned faultAt = 0;       // number of the transfer, 0: none
  unsigned faultAtWrite = 0;  // or of the write
  Fault fault = Fault::None;
  unsigned faults = 1;                  // how many one after the other
  int forgets = -1;                     // address whose byte never changes
  std::function<void(unsigned)> onTransfer;  // before each one, with its number
  std::function<void(bool, uint32_t)> onWrite;     // for each byte, true: of the Identification Page
  std::function<void(uint8_t*, size_t)> onRead;    // the bytes before the console gets them

  explicit MemoryModel(EEPROM24Cxx::DeviceVariant variant) { setPart(variant); }
  void setPart(EEPROM24Cxx::DeviceVariant variant) {
    g = EEPROM24Cxx::geometryFor(variant);
    memory.resize(g.capacityBytes);
    for (size_t i = 0; i < memory.size(); ++i) memory[i] = static_cast<uint8_t>(i + i / 256 + 1);
    page.assign(EEPROM24Cxx::identificationPageFor(variant).pageBytes, 0xFF);
    uid.clear();
    for (unsigned i = 0; i < 32; ++i) uid.push_back(static_cast<uint8_t>(0xC0 + i));
  }
  bool isBusy() const { return us < busyUntil; }
  /// Power off and on. A write cycle that ran then leaves its page undefined.
  void restart() {
    if (isBusy()) {
      for (uint8_t* byte : written_) *byte = 0xA5;
      if (written_.empty()) isLocked = false;  // it was the lock command
    }
    busyUntil = 0;
    pointer = 0;
  }

  testkit::I2cResult transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t) override {
    using testkit::I2cCause;
    const bool isThis = txSize && !rxSize && ++writesSent_ == faultAtWrite;
    const Fault now = isThis ? begin(txSize), fault : begin(txSize + rxSize);
    testkit::I2cResult failed;
    failed.sent = failed.maybeNack = true;
    failed.raw = 259;
    if (now == Fault::Before || isGone || isBusy() || !selects(address)) return failed;
    if (txSize && !take(address, tx, txSize, rxSize == 0)) return failed;
    if (now == Fault::After || (rxSize && isBusy())) return failed;
    std::vector<uint8_t>& from = (address & 8) == 0 ? memory : isSecret_ ? uid : page;
    if (from.empty()) return failed;
    for (size_t i = 0; i < rxSize; ++i) rx[i] = from[(pointer + i) % from.size()];
    pointer = static_cast<uint32_t>((pointer + rxSize) % from.size());
    if (rxSize && onRead) onRead(rx, rxSize);
    testkit::I2cResult good;
    good.cause = I2cCause::Ok;
    good.sent = true;
    good.received = rxSize;
    return good;
  }
  testkit::I2cResult probe(uint8_t address, uint32_t) override {
    testkit::I2cResult r;
    r.sent = true;
    const Fault now = begin(0);
    r.raw = 259;
    if (now != Fault::None) return r;
    r.cause = isGone || isBusy() || !selects(address) ? testkit::I2cCause::Nack : testkit::I2cCause::Ok;
    return r;
  }
  testkit::I2cReset reset(bool) override {
    ++resets;
    return {isStuck ? testkit::I2cLines::SdaLow : testkit::I2cLines::Free, 0};
  }

 private:
  Fault begin(size_t bytes) {
    ++transfers;
    if (onTransfer) onTransfer(transfers);
    us += 90 * (bytes + 2);  // 100 kHz
    return faultAt && transfers >= faultAt && transfers < faultAt + faults ? fault : Fault::None;
  }
  unsigned bankMask() const { return ((1u << g.bankAddressBits) - 1) << g.bankAddressShift; }
  bool selects(uint8_t address) const {
    if ((address & 0x78) != 0x50 && ((address & 0x78) != 0x58 || page.empty())) return false;
    return ((address ^ device) & 7 & ~bankMask()) == 0;
  }
  /// The bytes behind the address up to Stop or a repeated Start. False: one of them got no acknowledge.
  bool take(uint8_t address, const uint8_t* tx, size_t size, bool withStop) {
    const bool isPage = (address & 8) != 0;
    uint32_t to = tx[0];
    if (g.wordAddressBytes == 2 && size > 1) to = to << 8 | tx[1];
    isSecret_ = isPage && (tx[0] & 4);
    std::vector<uint8_t>& target = isPage ? page : memory;
    if (!isPage) to |= ((address & bankMask()) >> g.bankAddressShift) << (8 * g.wordAddressBytes);
    pointer = static_cast<uint32_t>(to % target.size());
    if (isSecret_) pointer = 0;
    if (size <= g.wordAddressBytes) return true;
    if (isPage && isLocked) return false;
    if (isPage && refusals) return --refusals, false;
    if (!withStop && !writesAtRestart) return !isProtected;
    ++writes;
    written_.clear();
    if (isSecret_) {
      ++lockCommands;
      if (isProtected || !(tx[size - 1] & 2)) return true;
      isLocked = !hasDeadLock;
      busyUntil = us + 800 * g.writeCycleMs;
      return true;
    }
    const uint32_t first = pointer - pointer % g.pageSizeBytes;
    for (size_t i = g.wordAddressBytes; i < size; ++i) {
      const uint32_t at = first + (pointer - first + static_cast<uint32_t>(i) - g.wordAddressBytes) % g.pageSizeBytes;
      if (isProtected || (!isPage && static_cast<int>(at) == forgets)) continue;
      target[at] = tx[i];
      if (onWrite) onWrite(isPage, at);
      written_.push_back(&target[at]);
    }
    pointer = first + (pointer - first + static_cast<uint32_t>(size) - g.wordAddressBytes) % g.pageSizeBytes;
    if (!isProtected) busyUntil = us + 800 * g.writeCycleMs;  // 0.8 of the longest time
    return true;
  }

  unsigned writesSent_ = 0;
  std::vector<uint8_t*> written_;
  bool isSecret_ = false;
};
