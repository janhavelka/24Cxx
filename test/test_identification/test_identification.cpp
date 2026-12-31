// Identification Page, unique ID and permanent lock against a chip model. The
// model takes its bytes from the data sheets, never from the driver.
#include "EEPROM24Cxx/BlockingMemory.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <type_traits>
#include <vector>

namespace e = EEPROM24Cxx;
using V = e::DeviceVariant;
using Bytes = std::vector<uint8_t>;
using Code = e::TransportCode;
using Lock = e::IdentificationLock;
using Commit = e::WriteCommit;
static int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::printf("[FAIL] %s %s:%d %s\n", e::variantName(p.variant), __func__, __LINE__, #expr); ++failures; return; } } while (false)

struct Part {
  V variant;
  uint32_t capacity, page, writeMs;
  uint8_t straps;  // Address pins that the test ties high.
  bool showsLock, hasUniqueId;
};
static const Part parts[] = {
    {V::ZETTA_ZD24C32A, 4096, 32, 3, 5, false, true},
    {V::ZETTA_ZD24C128A, 16384, 64, 5, 5, false, false},
    {V::ZETTA_ZD24C256A, 32768, 64, 5, 5, false, false},
    {V::ZETTA_ZD24C512A, 65536, 128, 5, 5, false, false},
    {V::ZETTA_ZD24C1MA, 131072, 256, 5, 4, false, false},
    {V::ST_M24M01_D, 131072, 256, 5, 4, true, false},
};
static constexpr auto CONSENT = e::PermanentLock::LOCK_IDENTIFICATION_PAGE_FOREVER;
// Neither a number nor a flag nor nothing at all can stand for the consent.
static_assert(!std::is_convertible<int, e::PermanentLock>::value && !std::is_convertible<bool, e::PermanentLock>::value &&
              !std::is_convertible<uint32_t, e::PermanentLock>::value, "the consent must be named");
static_assert(e::PermanentLock{} == e::PermanentLock::NOT_CONFIRMED, "the default must not lock");

enum class Fault { NONE, NOT_STARTED, LOST_COMMAND, LOST_ANSWER, LOST_ANSWER_COUNTED };
struct Chip {
  const Part& part;
  Bytes memory, page, uid;
  bool locked = false, writeProtect = false, ignoresLock = false, namesNack = true, stopSlipsIn = false, polling = false;
  uint32_t ms = 0, readyAt = 0, callMs = 0;
  std::vector<Bytes> writes, reads, probes;  // Slave address first.
  std::vector<size_t> readLengths;
  std::vector<uint32_t> times;               // One entry per bus access.
  unsigned lockAttempts = 0;                 // Every data byte that went to the lock address.
  Fault writeFault = Fault::NONE;            // For the next write, then NONE.
  int readFaultAfter = -1;                   // Reads that work before one fails with readFault.
  e::TransportResult readFault = e::TransportResult::Error(Code::TIMEOUT);
  unsigned samples = 0, jumpAt = 0;          // The clock jumps by 1000 ms before the reading with this number.

  explicit Chip(const Part& p) : part(p), memory(p.capacity, 0xFF), page(p.page, 0xFF) {
    for (unsigned i = 0; i < 32; ++i) uid.push_back(static_cast<uint8_t>(0xC0 + i));
  }
  bool selected(uint8_t slave) const {
    const bool two = part.capacity == 131072; // A16 is in bit 0 of the address, the page does not care.
    return ms >= readyAt && (slave >> 4U) == 5U && ((slave ^ part.straps) & (two ? 6U : 7U)) == 0;
  }
  // Takes the bytes after the slave address up to the STOP. False = a data byte got no ACK.
  bool store(uint8_t slave, const uint8_t* tx, size_t n) {
    const bool id = (slave & 8U) != 0;
    if (id && (tx[0] & 4U) && n > 2) ++lockAttempts;
    if (writeProtect || (id && locked)) return n <= 2;
    if (n <= 2) return true;
    readyAt = ms + part.writeMs;
    if (id && (tx[0] & 4U)) { if (n == 3 && (tx[2] & 2U) && !ignoresLock) locked = true; return true; }
    const uint32_t at = (id ? 0U : (static_cast<uint32_t>(part.capacity == 131072 ? slave & 1U : 0U) << 16U)) | (static_cast<uint32_t>(tx[0]) << 8U) | tx[1];
    Bytes& target = id ? page : memory;
    const size_t start = at % target.size(), first = start - start % part.page;
    for (size_t i = 2; i < n; ++i) target[first + (start - first + i - 2) % part.page] = tx[i]; // Wraps in the page.
    return true;
  }
  e::TransportResult nack(size_t tx) const {
    if (tx == 0) return e::TransportResult::Error(namesNack ? Code::NACK_ADDRESS : Code::NACK_UNSPECIFIED, 0, Commit::NOT_COMMITTED);
    return namesNack ? e::TransportResult::Error(Code::NACK_DATA, 0, Commit::NOT_COMMITTED, tx) : e::TransportResult::Error(Code::NACK_UNSPECIFIED);
  }
  static uint32_t clock(void* u) { Chip& c = *static_cast<Chip*>(u); if (++c.samples == c.jumpAt) c.ms += 1000; return c.ms; }
  static void wait(uint32_t n, void* u) { static_cast<Chip*>(u)->ms += n; }
  static e::TransportResult probe(uint8_t slave, uint32_t, void* u) {
    Chip& c = *static_cast<Chip*>(u); c.probes.push_back({slave}); c.times.push_back(c.ms);
    return c.selected(slave) ? e::TransportResult::Ok(0, 0) : e::TransportResult::Error(Code::NACK_ADDRESS);
  }
  static e::TransportResult write(uint8_t slave, const uint8_t* tx, size_t n, uint32_t, void* u) {
    Chip& c = *static_cast<Chip*>(u); Bytes frame(tx, tx + n); frame.insert(frame.begin(), slave);
    const Fault fault = c.writeFault; c.writeFault = Fault::NONE;
    if (fault == Fault::NOT_STARTED) return e::TransportResult::Error(Code::NOT_STARTED);
    c.writes.push_back(frame); c.times.push_back(c.ms); c.ms += c.callMs;
    if (fault == Fault::LOST_COMMAND) return e::TransportResult::Error(Code::TIMEOUT);
    if (!c.selected(slave)) return c.nack(0);
    const bool taken = c.store(slave, tx, n);
    if (fault == Fault::LOST_ANSWER) return e::TransportResult::Error(Code::TIMEOUT);
    if (fault == Fault::LOST_ANSWER_COUNTED) return e::TransportResult::Error(Code::TIMEOUT, 0, Commit::ACCEPTED, n);
    return taken ? e::TransportResult::Ok(n, 0) : c.nack(2);
  }
  static e::TransportResult read(uint8_t slave, const uint8_t* tx, size_t n, uint8_t* rx, size_t rxLen, uint32_t, void* u) {
    Chip& c = *static_cast<Chip*>(u); Bytes frame(tx, tx + n); frame.insert(frame.begin(), slave);
    c.reads.push_back(frame); c.readLengths.push_back(rxLen); c.times.push_back(c.ms); c.ms += c.callMs;
    if (c.readFaultAfter >= 0 && c.readFaultAfter-- == 0) return c.readFault;
    if (!c.selected(slave)) return c.nack(0);
    if (n > 2) { // Data bytes before a repeated START: the chip answers them and drops the write.
      if ((slave & 8U) && (tx[0] & 4U)) ++c.lockAttempts;
      if (c.writeProtect || ((slave & 8U) && c.locked)) return c.nack(2);
      if (c.stopSlipsIn) { c.store(slave, tx, n); return e::TransportResult::Error(Code::BUS_ERROR); }
      std::memset(rx, 0xEE, rxLen); return e::TransportResult::Ok(n, rxLen);
    }
    const size_t at = n < 2 ? 0 : ((static_cast<size_t>(tx[0]) << 8U) | tx[1]);
    const Bytes& source = !(slave & 8U) ? c.memory : (n && (tx[0] & 4U)) ? c.uid : c.page;
    for (size_t i = 0; i < rxLen; ++i) rx[i] = source[(at + i) % source.size()];
    return e::TransportResult::Ok(n, rxLen);
  }
  e::Config config() {
    e::Config c; c.i2cWrite = write; c.i2cWriteRead = read; c.i2cProbe = polling ? probe : nullptr; c.i2cUser = this;
    c.nowMs = clock; c.timeUser = this; c.variant = part.variant; c.i2cAddress = static_cast<uint8_t>(0x50 + part.straps);
    c.maxTxBytes = 130; c.maxRxBytes = 128; return c;
  }
  size_t frames() const { return writes.size() + reads.size() + probes.size(); }
  uint8_t pageAddress() const { return static_cast<uint8_t>(0x58 + part.straps); }
  Bytes lockCommand() const { return {pageAddress(), 0x04, 0x00, 0x02}; }
};
struct Rig {
  Chip chip; e::EEPROM24Cxx d; e::TransferResult r;
  explicit Rig(const Part& p, bool polling = false) : chip(p) { chip.polling = polling; bound = d.bind(chip.config()).ok(); }
  bool bound = false;
  // Runs an admitted transfer, one bus access per poll and one millisecond between them.
  // True only with the result of this transfer: r can still hold an older one.
  bool finish(const e::Status& admitted) {
    if (!admitted.ok()) return false;
    const uint32_t id = d.transferSnapshot().requestId;
    for (unsigned i = 0; i < 1000; ++i) {
      d.poll(chip.ms, 1); ++chip.ms;
      if (d.takeTransferResult(id, r).ok()) return true;
    }
    return false;
  }
  bool lock() { return finish(d.startLockIdentificationPagePermanently(CONSENT)); }
};
static Bytes pattern(size_t n, unsigned seed) {
  Bytes b; for (size_t i = 0; i < n; ++i) b.push_back(static_cast<uint8_t>(seed + i * 7U)); return b;
}

// The helper itself: a transfer that does not end must not pass with the result before it.
static void rigNeedsItsOwnResult(const Part& p) {
  const uint8_t four[4] = {1, 2, 3, 4};
  struct Case { uint32_t cycle; bool ends; }; // The wait is one step longer, and the 1000 polls see 0 to 999 ms.
  for (const Case x : {Case{0, true}, Case{998, true}, Case{999, false}, Case{1000, false}}) {
    Rig t(p); e::Config c = t.chip.config(); c.writeCycleMs = x.cycle; CHECK(t.d.bind(c).ok());
    CHECK(t.finish(t.d.startWriteIdentificationPage(p.page, nullptr, 0)) && t.r.status.ok()); const uint32_t before = t.r.requestId; t.chip.ms = 0;
    CHECK(t.finish(t.d.startWriteIdentificationPage(p.page - 4, four, 4)) == x.ends && t.d.isTransferBusy() == !x.ends && t.chip.writes.size() == 1);
    CHECK(x.ends ? t.r.status.ok() && t.r.requestId != before && t.r.bytesCompleted == 4 : t.r.requestId == before);
  }
}
static void pageWriteAndRead(const Part& p) {
  Rig t(p); const Bytes data = pattern(p.page, 3); Bytes back(p.page); CHECK(t.bound);
  CHECK(t.d.identificationPage().pageBytes == p.page);
  CHECK(t.finish(t.d.startWriteIdentificationPage(0, data.data(), data.size())) && t.r.status.ok() && t.r.kind == e::TransferKind::IDENTIFICATION_WRITE);
  CHECK(t.chip.page == data && t.r.bytesAccepted == p.page && t.r.bytesCompleted == p.page && t.r.writeCommit == Commit::ACCEPTED);
  CHECK(t.chip.memory == Bytes(p.capacity, 0xFF)); // The main memory has the same offsets.
  CHECK(t.chip.writes.size() == (p.page == 256 ? 2U : 1U) && t.chip.writes[0][0] == t.chip.pageAddress() && t.chip.writes[0][1] == 0 && t.chip.writes[0][2] == 0);
  if (p.page == 256) CHECK(t.chip.writes[1][0] == t.chip.pageAddress() && t.chip.writes[1][1] == 0 && t.chip.writes[1][2] == 128);
  CHECK(t.finish(t.d.startReadIdentificationPage(0, back.data(), back.size())) && t.r.status.ok() && t.r.bytesCompleted == p.page && back == data);
  CHECK(t.chip.reads[0] == Bytes({t.chip.pageAddress(), 0, 0}));
  // In part, with a small bus buffer and with readback; the largest offset has bit 10 clear.
  e::Config c = t.chip.config(); c.maxTxBytes = 7; c.maxRxBytes = 3; CHECK(t.d.bind(c).ok()); t.chip.writes.clear(); t.chip.reads.clear();
  const Bytes tail = pattern(6, 90); CHECK(t.finish(t.d.startWriteIdentificationPage(p.page - 6, tail.data(), 6, true)));
  CHECK(t.r.status.ok() && t.r.match && t.r.bytesVerified == 6 && t.r.writeCommit == Commit::VERIFIED && t.r.address == p.page - 6);
  CHECK(t.chip.writes.size() == 2 && t.chip.writes[1] == Bytes({t.chip.pageAddress(), 0, static_cast<uint8_t>(p.page - 1), tail[5]}) && t.chip.reads.size() == 2);
  CHECK(std::memcmp(&t.chip.page[p.page - 6], tail.data(), 6) == 0 && std::memcmp(t.chip.page.data(), data.data(), p.page - 6) == 0);
  // Only the high straps move with the memory address: both use the same pins.
  CHECK(t.chip.probes.empty() && t.chip.lockAttempts == 0);
}
static void pageEnd(const Part& p) {
  Rig t(p); uint8_t four[4] = {1, 2, 3, 4};
  // The chip itself wraps, so the driver must not send such a write.
  const uint8_t raw[] = {0, static_cast<uint8_t>(p.page - 2), 1, 2, 3, 4}; CHECK(Chip::write(t.chip.pageAddress(), raw, 6, 0, &t.chip).ok());
  CHECK(t.chip.page[p.page - 1] == 2 && t.chip.page[0] == 3 && t.chip.page[1] == 4); t.chip.ms += 10; const size_t frames = t.chip.frames();
  Bytes large(p.page + 1U);
  struct { uint32_t offset; size_t length; } const outside[] = {{p.page - 2, 4}, {p.page, 1}, {p.page + 1, 0}, {0, p.page + 1U}, {1024, 1}, {UINT32_MAX, 2}};
  for (const auto& range : outside) {
    CHECK(t.d.startWriteIdentificationPage(range.offset, large.data(), range.length).code == e::Err::ADDRESS_OUT_OF_RANGE);
    CHECK(t.d.startReadIdentificationPage(range.offset, large.data(), range.length).code == e::Err::ADDRESS_OUT_OF_RANGE);
  }
  CHECK(t.d.startWriteIdentificationPage(0, nullptr, 1).code == e::Err::INVALID_PARAM && t.d.startReadIdentificationPage(0, nullptr, 1).code == e::Err::INVALID_PARAM);
  CHECK(t.finish(t.d.startWriteIdentificationPage(p.page, nullptr, 0)) && t.r.status.ok() && t.chip.frames() == frames);
  CHECK(t.finish(t.d.startWriteIdentificationPage(p.page - 4, four, 4)) && t.r.status.ok() && t.r.bytesCompleted == 4);
}
static void ownerRequests(const Part& p) {
  Rig t(p); uint8_t b[8] = {1, 2, 3, 4, 5, 6, 7, 8}; CHECK(t.bound);
  for (const uint32_t id : {0U, 0x80000000U}) {
    CHECK(t.d.requestReadIdentificationPage(id, 0, b, 8).code == e::Err::INVALID_PARAM && t.d.requestWriteIdentificationPage(id, 0, b, 8).code == e::Err::INVALID_PARAM);
    CHECK(t.d.requestReadUniqueId(id, b, 8).code == e::Err::INVALID_PARAM && t.d.requestReadIdentificationLock(id).code == e::Err::INVALID_PARAM);
    CHECK(t.d.requestLockIdentificationPagePermanently(id, CONSENT).code == e::Err::INVALID_PARAM);
  }
  CHECK(t.finish(t.d.requestWriteIdentificationPage(1, 0, b, 8)) && t.r.requestId == 1 && t.r.kind == e::TransferKind::IDENTIFICATION_WRITE);
  CHECK(t.finish(t.d.requestWriteIdentificationPage(2, 0, b, 8, true)) && t.r.requestId == 2 && t.r.kind == e::TransferKind::VERIFIED_IDENTIFICATION_WRITE && t.r.match);
  CHECK(t.finish(t.d.requestReadIdentificationPage(3, 0, b, 8)) && t.r.requestId == 3 && t.r.kind == e::TransferKind::IDENTIFICATION_READ);
  if (p.showsLock) CHECK(t.finish(t.d.requestReadIdentificationLock(4)) && t.r.requestId == 4 && t.r.kind == e::TransferKind::IDENTIFICATION_LOCK_READ);
  if (p.hasUniqueId) CHECK(t.finish(t.d.requestReadUniqueId(5, b, 8)) && t.r.requestId == 5 && t.r.kind == e::TransferKind::UNIQUE_ID_READ);
  CHECK(t.d.requestLockIdentificationPagePermanently(6, e::PermanentLock::NOT_CONFIRMED).code == e::Err::INVALID_PARAM && t.chip.lockAttempts == 0);
  CHECK(t.finish(t.d.requestLockIdentificationPagePermanently(6, CONSENT)) && t.r.requestId == 6 && t.r.kind == e::TransferKind::IDENTIFICATION_LOCK && t.chip.locked);
  // The deadline of the caller reaches the transfer.
  CHECK(t.d.startReadIdentificationPage(0, b, 8, 20).ok() && t.d.poll(t.chip.ms, 0).inProgress() && t.d.poll(t.chip.ms + 20, 0).code == e::Err::TIMEOUT);
}
static void lockOnce(const Part& p) {
  Rig t(p); const Bytes data = pattern(8, 40); Bytes back(8); CHECK(t.bound);
  CHECK(t.finish(t.d.startWriteIdentificationPage(0, data.data(), 8)) && t.r.status.ok());
  for (const uint32_t wrong : {0U, 1U, 2U, 0x4C4F434AU, 0xFFFFFFFFU})
    CHECK(t.d.startLockIdentificationPagePermanently(static_cast<e::PermanentLock>(wrong)).code == e::Err::INVALID_PARAM);
  t.chip.writes.clear(); t.chip.reads.clear(); CHECK(t.lock() && t.r.status.ok());
  CHECK(t.chip.locked && t.chip.lockAttempts == 1 && t.chip.writes.size() == 1 && t.chip.writes[0] == t.chip.lockCommand());
  CHECK(t.r.kind == e::TransferKind::IDENTIFICATION_LOCK && t.r.bytesAccepted == 1 && t.r.bytesCompleted == 1 && t.r.writeStatus.ok());
  CHECK(t.r.identificationLock == (p.showsLock ? Lock::LOCKED : Lock::UNKNOWN) && t.r.writeCommit == (p.showsLock ? Commit::VERIFIED : Commit::ACCEPTED));
  CHECK(t.r.verificationAttempted == p.showsLock && t.r.match == p.showsLock && t.r.bytesVerified == (p.showsLock ? 1U : 0U));
  CHECK(t.d.startLockIdentificationPagePermanently(CONSENT).code == e::Err::ALREADY_SENT && t.d.requestLockIdentificationPagePermanently(9, CONSENT).code == e::Err::ALREADY_SENT);
  // A write after the lock: the chip refuses the data bytes, the content stays.
  const Bytes other = pattern(8, 41); CHECK(t.finish(t.d.startWriteIdentificationPage(0, other.data(), 8)));
  CHECK(t.r.status.code == e::Err::I2C_NACK_DATA && t.r.bytesAccepted == 0 && t.r.writeCommit == Commit::NOT_COMMITTED && t.r.failedChunkLength == 8);
  CHECK(t.d.startLockIdentificationPagePermanently(CONSENT).code == e::Err::ALREADY_SENT); // The refusal proves nothing about an open page.
  CHECK(t.finish(t.d.startReadIdentificationPage(0, back.data(), 8)) && t.r.status.ok() && back == data);
  CHECK(t.finish(t.d.startWrite(0x0400, other.data(), 8, true)) && t.r.status.ok()); // The memory stays writable.
  CHECK(t.chip.lockAttempts == 1);
}
// Nothing but the lock call may ever address the lock.
static void onlyTheLockCallLocks(const Part& p) {
  Rig t(p, true); const Bytes twos(p.page, 0x02); Bytes back(p.page); uint8_t id[8]; CHECK(t.bound);
  CHECK(t.d.begin(t.chip.config()).ok() && t.d.probe().ok() && t.d.recover().ok());
  for (const bool verify : {false, true}) {
    for (const uint32_t at : {0U, 0x0400U}) for (const size_t n : {size_t{1}, twos.size()}) {
      CHECK(t.finish(t.d.startWrite(at, twos.data(), n, verify)) && t.r.status.ok()); CHECK(t.finish(t.d.startFill(at, 2, n, verify)) && t.r.status.ok());
      CHECK(t.finish(t.d.startUpdate(at, twos.data(), n, verify)) && t.r.status.ok());
    }
    for (uint32_t at = 0; at < p.page; ++at) CHECK(t.finish(t.d.startWriteIdentificationPage(at, twos.data(), 1, verify)) && t.r.status.ok());
    CHECK(t.finish(t.d.startWriteIdentificationPage(0, twos.data(), p.page, verify)) && t.r.status.ok());
  }
  CHECK(t.finish(t.d.startReadIdentificationPage(0, back.data(), p.page)) && back == twos && t.finish(t.d.startVerify(0x0400, twos.data(), p.page)) && t.r.match);
  t.finish(t.d.startReadIdentificationLock()); t.finish(t.d.startReadUniqueId(id, 8));
  CHECK(t.chip.lockAttempts == 0 && !t.chip.locked);
}
static void lostAnswer(const Part& p) {
  uint8_t byte = 0x33;
  // The command arrived, but its answer did not.
  for (const Fault fault : {Fault::LOST_ANSWER, Fault::LOST_ANSWER_COUNTED}) {
    Rig t(p); t.chip.writeFault = fault; CHECK(t.bound && t.lock()); const uint32_t sentAt = t.chip.times[0];
    CHECK(t.r.status.code == e::Err::I2C_TIMEOUT && t.r.state == e::TransferState::FAILED && t.r.identificationLock == Lock::UNKNOWN);
    CHECK(t.r.writeCommit == (fault == Fault::LOST_ANSWER ? Commit::INDETERMINATE : Commit::ACCEPTED) && t.chip.locked);
    CHECK(t.d.startLockIdentificationPagePermanently(CONSENT).code == e::Err::ALREADY_SENT && t.d.settingsSnapshot().writeCyclePending);
    for (unsigned i = 0; i < 20; ++i) { ++t.chip.ms; CHECK(t.d.poll(t.chip.ms).code == e::Err::NO_RESULT); }
    CHECK(t.chip.frames() == 1); // No repetition by itself.
    CHECK(t.finish(t.d.startWriteIdentificationPage(0, &byte, 1)) && t.r.status.code == e::Err::I2C_NACK_DATA && t.chip.times[1] >= sentAt + p.writeMs);
    if (p.showsLock) CHECK(t.finish(t.d.startReadIdentificationLock()) && t.r.status.ok() && t.r.identificationLock == Lock::LOCKED);
    CHECK(t.d.startLockIdentificationPagePermanently(CONSENT).code == e::Err::ALREADY_SENT && t.chip.lockAttempts == 1);
  }
  // The command itself got lost: only a sign of the chip allows a second one.
  Rig t(p); t.chip.writeFault = Fault::LOST_COMMAND; CHECK(t.bound && t.lock() && !t.chip.locked && t.r.writeCommit == Commit::INDETERMINATE);
  t.chip.ms += 10; CHECK(t.finish(t.d.startReadIdentificationPage(0, &byte, 1)) && t.finish(t.d.startWrite(0, &byte, 1)) && t.r.status.ok());
  t.chip.writeFault = Fault::LOST_ANSWER; CHECK(t.finish(t.d.startWriteIdentificationPage(0, &byte, 1)) && !t.r.status.ok()); t.chip.ms += 10;
  CHECK(t.d.startLockIdentificationPagePermanently(CONSENT).code == e::Err::ALREADY_SENT);
  if (p.showsLock) CHECK(t.finish(t.d.startReadIdentificationLock()) && t.r.identificationLock == Lock::UNLOCKED);
  else CHECK(t.finish(t.d.startWriteIdentificationPage(0, &byte, 1)) && t.r.status.ok());
  CHECK(t.chip.writes.size() >= 2 && t.lock() && t.r.status.ok() && t.chip.locked && t.chip.lockAttempts == 1);
  // A new binding can be another chip.
  CHECK(t.d.bind(t.chip.config()).ok() && t.d.startLockIdentificationPagePermanently(CONSENT).ok() && t.d.cancel().ok());
}
static void lockNotTaken(const Part& p) {
  { Rig t(p); t.chip.writeFault = Fault::NOT_STARTED; CHECK(t.bound && t.lock());
    CHECK(!t.r.status.ok() && t.r.writeCommit == Commit::NOT_COMMITTED && t.chip.frames() == 0 && !t.d.settingsSnapshot().writeCyclePending);
    CHECK(t.lock() && t.r.status.ok() && t.chip.locked); }
  // The write protect pin refuses the data byte of the command.
  { Rig t(p); t.chip.writeProtect = true; CHECK(t.bound && t.lock());
    CHECK(t.r.status.code == e::Err::I2C_NACK_DATA && t.r.writeCommit == Commit::NOT_COMMITTED && !t.chip.locked);
    t.chip.writeProtect = false; CHECK(t.lock() && t.r.status.ok() && t.chip.locked); }
  // The same without knowledge of the refused byte: the driver must not guess.
  { Rig t(p); t.chip.writeProtect = true; t.chip.namesNack = false; CHECK(t.bound && t.lock());
    CHECK(t.r.status.code == e::Err::I2C_NACK && t.r.writeCommit == Commit::INDETERMINATE && t.d.startLockIdentificationPagePermanently(CONSENT).code == e::Err::ALREADY_SENT); }
  // Cancelled before the first poll: nothing went out.
  { Rig t(p); CHECK(t.bound && t.d.startLockIdentificationPagePermanently(CONSENT).ok() && t.d.cancel().ok() && t.d.takeResult(t.r).ok());
    CHECK(t.chip.frames() == 0 && t.lock() && t.chip.locked); }
  // Cancelled in the write cycle: it went out.
  { Rig t(p); CHECK(t.bound && t.d.startLockIdentificationPagePermanently(CONSENT).ok() && t.d.poll(0, 1).inProgress() && t.d.cancel().ok() && t.d.takeResult(t.r).ok());
    t.chip.ms += 10; CHECK(t.d.startLockIdentificationPagePermanently(CONSENT).code == e::Err::ALREADY_SENT); }
  if (!p.showsLock) return;
  // The chip took the command but shows an open page. That is the one byte that failed.
  { Rig t(p); t.chip.ignoresLock = true; CHECK(t.bound && t.lock());
    CHECK(t.r.status.code == e::Err::VERIFY_MISMATCH && t.r.verifyStatus.code == e::Err::VERIFY_MISMATCH && t.r.identificationLock == Lock::UNLOCKED);
    CHECK(t.r.writeCommit == Commit::ACCEPTED && t.r.verificationAttempted && !t.r.match && t.r.bytesVerified == 0 && t.r.state == e::TransferState::FAILED);
    CHECK(t.r.failedChunkOffset == 0 && t.r.failedChunkLength == 1 && t.r.mismatchOffset == 0);
    t.chip.ignoresLock = false; CHECK(t.lock() && t.r.status.ok() && t.chip.locked); }
  // The chip is gone after the lock: the answer stays open, the lock evidence too.
  { Rig t(p); t.chip.readFaultAfter = 0; CHECK(t.bound && t.lock());
    CHECK(t.r.status.code == e::Err::I2C_TIMEOUT && t.r.identificationLock == Lock::UNKNOWN && t.r.writeCommit == Commit::ACCEPTED && t.r.verificationAttempted);
    CHECK(t.d.startLockIdentificationPagePermanently(CONSENT).code == e::Err::ALREADY_SENT && t.chip.lockAttempts == 1); }
}
static void lockStateRead(const Part& p) {
  Rig t(p); CHECK(t.bound);
  if (!p.showsLock) { CHECK(t.d.startReadIdentificationLock().code == e::Err::UNSUPPORTED && t.d.requestReadIdentificationLock(1).code == e::Err::UNSUPPORTED && t.chip.frames() == 0); return; }
  t.chip.page[0] = 0x5A; const uint8_t slave = t.chip.pageAddress();
  CHECK(t.d.startReadIdentificationLock().ok() && t.d.poll(0, 0).inProgress() && t.chip.frames() == 0);
  CHECK(t.d.poll(0, 1).inProgress() && t.chip.frames() == 1 && t.d.poll(0, 1).ok() && t.chip.writes.empty());
  CHECK(t.chip.reads.size() == 2 && t.chip.reads[0] == Bytes({slave, 0, 0}) && t.chip.reads[1] == Bytes({slave, 0, 0, 0x5A})); // The byte that is there already.
  CHECK(t.chip.readLengths[1] == 1 && t.d.takeResult(t.r).ok() && t.r.identificationLock == Lock::UNLOCKED && t.r.bytesCompleted == 1 && t.r.writeCommit == Commit::NOT_APPLICABLE);
  CHECK(!t.d.settingsSnapshot().writeCyclePending && t.chip.page[0] == 0x5A);
  // Locked: a refusal, then a read that shows the chip.
  { t.chip.locked = true; t.chip.reads.clear(); const auto before = t.d.settingsSnapshot();
    CHECK(t.finish(t.d.startReadIdentificationLock()) && t.r.status.ok() && t.r.identificationLock == Lock::LOCKED && t.r.bytesCompleted == 1);
    CHECK(t.chip.reads.size() == 3 && t.chip.reads[2] == Bytes({slave, 0, 0})); const auto after = t.d.settingsSnapshot();
    CHECK(after.totalFailures == before.totalFailures && after.totalSuccess == before.totalSuccess + 2 && !after.writeCyclePending);
  }
  // The chip disappears in one of the steps: no claim about the lock.
  for (const int step : {0, 1, 2}) {
    t.chip.readFaultAfter = step; CHECK(t.finish(t.d.startReadIdentificationLock()) && t.r.status.code == e::Err::I2C_TIMEOUT);
    CHECK(t.r.identificationLock == Lock::UNKNOWN && t.r.bytesCompleted == 0 && t.r.state == e::TransferState::FAILED);
    CHECK(t.r.failedChunkOffset == 0 && t.r.failedChunkLength == 1);
    CHECK(t.d.settingsSnapshot().writeCyclePending == (step == 1)); t.chip.ms += 10; // A STOP can have ended step 1.
  }
  t.chip.readFault = e::TransportResult::Error(Code::NOT_STARTED); t.chip.readFaultAfter = 1; // Refused before the bus: nothing to wait for.
  CHECK(t.finish(t.d.startReadIdentificationLock()) && !t.r.status.ok() && t.r.identificationLock == Lock::UNKNOWN && !t.d.settingsSnapshot().writeCyclePending);
  t.chip.locked = false; t.chip.stopSlipsIn = true; const Bytes before = t.chip.page;
  CHECK(t.finish(t.d.startReadIdentificationLock()) && t.r.status.code == e::Err::I2C_BUS && t.r.identificationLock == Lock::UNKNOWN && t.chip.page == before);
  uint8_t byte = 0; const uint32_t failedAt = t.chip.times.back();
  t.chip.stopSlipsIn = false; while (t.d.settingsSnapshot().writeCyclePending) t.d.tick(++t.chip.ms);
  CHECK(t.chip.ms >= failedAt + p.writeMs && t.finish(t.d.startRead(0, &byte, 1)) && t.r.status.ok());
}
// Only a proven refusal of exactly the data byte shows a lock. Everything else looks the
// same with an open and with a locked page, so the driver must not name a state.
static void lockProof(const Part& p) {
  if (!p.showsLock) return;
  constexpr auto OPEN_END = Commit::INDETERMINATE;
  const struct { e::TransportResult answer; e::Err err; } unproven[] = {
      {e::TransportResult::Error(Code::NACK_DATA, 7, OPEN_END, 0), e::Err::I2C_NACK_DATA},
      {e::TransportResult::Error(Code::NACK_DATA, 7, OPEN_END, 1), e::Err::I2C_NACK_DATA}, // The low pointer byte.
      {e::TransportResult::Error(Code::NACK_DATA, 7, OPEN_END, 3), e::Err::I2C_NACK_DATA},
      {e::TransportResult::Error(Code::NACK_DATA, 7, OPEN_END, 2, 1), e::Err::I2C_NACK_DATA},
      {e::TransportResult::Error(Code::NACK_UNSPECIFIED, 7), e::Err::I2C_NACK}, // All that an ESP32 can tell.
      {e::TransportResult::Error(Code::NACK_UNSPECIFIED, 7, OPEN_END, 2), e::Err::I2C_NACK},
      {e::TransportResult::Error(Code::NACK_UNSPECIFIED, 7, OPEN_END, 3), e::Err::I2C_NACK},
      {e::TransportResult::Error(Code::NACK_ADDRESS, 7), e::Err::I2C_NACK_ADDR},
      {e::TransportResult::Error(Code::BUS_ERROR, 7, OPEN_END, 2), e::Err::I2C_BUS}, // Perhaps a STOP.
      {e::TransportResult::Error(Code::IO_ERROR, 7, OPEN_END, 2), e::Err::I2C_ERROR}};
  for (const auto& u : unproven) for (const bool open : {true, false}) {
    { Rig t(p); t.chip.locked = !open; t.chip.readFault = u.answer; t.chip.readFaultAfter = 1; CHECK(t.bound);
      CHECK(t.finish(t.d.startReadIdentificationLock()) && t.r.status.code == u.err && t.r.status.detail == 7 && t.r.state == e::TransferState::FAILED);
      CHECK(t.r.identificationLock == Lock::UNKNOWN && t.r.bytesCompleted == 0 && t.r.failedChunkOffset == 0 && t.r.failedChunkLength == 1);
      CHECK(t.chip.reads.size() == 2 && t.d.settingsSnapshot().writeCyclePending && !t.r.verificationAttempted); }
    { Rig t(p); t.chip.ignoresLock = open; t.chip.readFault = u.answer; t.chip.readFaultAfter = 1; CHECK(t.bound && t.lock() && t.chip.locked == !open);
      CHECK(t.r.status.code == u.err && t.r.status.detail == 7 && t.r.verificationAttempted && t.r.verifyStatus.code == u.err && t.r.verifyStatus.detail == 7);
      CHECK(t.r.identificationLock == Lock::UNKNOWN && t.r.writeCommit == Commit::ACCEPTED && t.r.writeStatus.ok() && t.r.bytesAccepted == 1);
      CHECK(t.r.bytesVerified == 0 && !t.r.match && t.r.failedChunkOffset == 0 && t.r.failedChunkLength == 1 && t.d.settingsSnapshot().writeCyclePending);
      CHECK(t.d.startLockIdentificationPagePermanently(CONSENT).code == e::Err::ALREADY_SENT && t.chip.lockAttempts == 1); }
  }
  // Cancelled between the steps: the last answer of the chip stays, and no byte failed.
  for (const size_t reads : {size_t{1}, size_t{2}}) {
    Rig t(p); CHECK(t.bound && t.d.startLockIdentificationPagePermanently(CONSENT).ok());
    for (; t.chip.reads.size() < reads; ++t.chip.ms) CHECK(t.d.poll(t.chip.ms, 1).inProgress());
    CHECK(t.d.cancel().ok() && t.d.takeResult(t.r).ok() && t.r.verificationAttempted && t.r.verifyStatus.ok() && t.r.identificationLock == Lock::UNKNOWN);
    CHECK(t.r.failedChunkLength == 0 && t.r.bytesVerified == 0 && t.r.writeCommit == Commit::ACCEPTED && !t.d.settingsSnapshot().writeCyclePending);
  }
}
// The last answer counts only before the deadline, but what the chip showed stays in the result.
static void lockDeadline(const Part& p) {
  if (!p.showsLock) return;
  for (const bool lock : {false, true}) for (const bool locked : {false, true}) {
    if (lock && !locked) continue;
    const auto start = [&](Rig& t, uint32_t limit) {
      t.chip.locked = locked && !lock; t.chip.callMs = 1;
      return lock ? t.d.startLockIdentificationPagePermanently(CONSENT, limit) : t.d.startReadIdentificationLock(limit);
    };
    Rig all(p); CHECK(all.finish(start(all, 0)) && all.r.status.ok()); const uint32_t end = all.chip.times.back() + 1; const size_t frames = all.chip.frames();
    const Lock state = locked ? Lock::LOCKED : Lock::UNLOCKED;
    { Rig t(p); CHECK(t.finish(start(t, end + 1)) && t.r.status.ok() && t.r.identificationLock == state && t.r.match == lock); }
    { Rig t(p); CHECK(t.finish(start(t, end)) && t.r.status.code == e::Err::TIMEOUT && t.r.state == e::TransferState::TIMED_OUT && t.chip.frames() == frames);
      CHECK(t.r.identificationLock == state && !t.r.match && t.r.bytesVerified == (lock ? 1U : 0U) && t.r.bytesCompleted == 1);
      if (lock) CHECK(t.r.verificationAttempted && t.r.verifyStatus.ok() && t.r.writeCommit == Commit::ACCEPTED); }
    { Rig t(p); CHECK(t.finish(start(t, end - 1)) && t.r.status.code == e::Err::TIMEOUT && t.r.identificationLock == Lock::UNKNOWN && t.chip.frames() == frames - 1); }
    { Rig t(p); t.chip.readFaultAfter = locked ? 2 : 1; // A fault at the deadline keeps its own code.
      CHECK(t.finish(start(t, end)) && t.r.status.code == e::Err::I2C_TIMEOUT && t.r.identificationLock == Lock::UNKNOWN); }
    for (const uint32_t limit : {locked ? 5U : 3U, locked ? 6U : 4U}) { // Blocking: 1 ms for each read and 1 ms between them.
      if (lock) continue;
      Rig t(p); t.chip.locked = locked; t.chip.callMs = 1; e::BlockingMemory b(t.d, Chip::wait, &t.chip); Lock out = Lock::UNKNOWN;
      const bool inTime = limit == (locked ? 6U : 4U);
      CHECK(b.readIdentificationLock(out, limit).code == (inTime ? e::Err::OK : e::Err::TIMEOUT) && out == (inTime ? state : Lock::UNKNOWN));
      CHECK(b.lastResult().identificationLock == state);
    }
  }
}
static void chipBusy(const Part& p) {
  const uint8_t memory = static_cast<uint8_t>(0x50 + p.straps); uint8_t byte = 1;
  { Rig t(p, true); CHECK(t.bound && t.lock() && t.r.status.ok()); // ACK polling at the memory address, which every part answers.
    CHECK(t.chip.probes.size() == p.writeMs && t.d.settingsSnapshot().writeBusyPolls == p.writeMs - 1U);
    for (const Bytes& probe : t.chip.probes) CHECK(probe == Bytes({memory}));
    CHECK(t.chip.lockAttempts == 1 && t.d.settingsSnapshot().totalFailures == 0); }
  { Rig t(p); CHECK(t.bound && t.d.startLockIdentificationPagePermanently(CONSENT).ok() && t.d.poll(0, 5).inProgress()); // Timed wait.
    for (t.chip.ms = 1; t.chip.ms <= p.writeMs; ++t.chip.ms) CHECK(t.d.poll(t.chip.ms, 5).inProgress() && t.chip.frames() == 1);
    CHECK(t.d.poll(t.chip.ms, 5).ok() && t.chip.frames() == (p.showsLock ? 4U : 1U)); }
  // Busy with a write of another master: refused as a whole, nothing repeated.
  { Rig t(p); t.chip.readyAt = 50; CHECK(t.bound && t.lock());
    CHECK(t.r.status.code == e::Err::I2C_NACK_ADDR && t.r.writeCommit == Commit::NOT_COMMITTED && t.chip.frames() == 1 && !t.chip.locked);
    CHECK(t.finish(t.d.startWriteIdentificationPage(0, &byte, 1)) && t.r.status.code == e::Err::I2C_NACK_ADDR);
    t.chip.ms = 60; CHECK(t.lock() && t.r.status.ok() && t.chip.locked); }
  // Own write cycle still running: BUSY before the bus.
  { Rig t(p); CHECK(t.bound && t.d.startWriteIdentificationPage(0, &byte, 1).ok() && t.d.poll(0, 1).inProgress() && t.d.cancel().ok() && t.d.takeResult(t.r).ok());
    CHECK(t.d.startLockIdentificationPagePermanently(CONSENT).code == e::Err::BUSY && t.d.startReadIdentificationPage(0, &byte, 1).code == e::Err::BUSY && t.chip.frames() == 1); }
}
static void uniqueId(const Part& p) {
  Rig t(p); uint8_t id[9]; std::memset(id, 0xAA, sizeof(id)); CHECK(t.bound);
  if (!p.hasUniqueId) { CHECK(t.d.startReadUniqueId(id, 8).code == e::Err::UNSUPPORTED && t.d.requestReadUniqueId(1, id, 8).code == e::Err::UNSUPPORTED && t.chip.frames() == 0); return; }
  for (const size_t wrong : {size_t{0}, size_t{7}, size_t{9}, size_t{32}}) CHECK(t.d.startReadUniqueId(id, wrong).code == e::Err::INVALID_PARAM);
  CHECK(t.d.startReadUniqueId(nullptr, 8).code == e::Err::INVALID_PARAM && t.chip.frames() == 0);
  CHECK(t.finish(t.d.startReadUniqueId(id, 8)) && t.r.status.ok() && t.r.bytesCompleted == 8 && std::memcmp(id, t.chip.uid.data(), 8) == 0 && id[8] == 0xAA);
  CHECK(t.chip.reads.size() == 1 && t.chip.reads[0] == Bytes({t.chip.pageAddress(), 0x04, 0x00}) && t.chip.readLengths[0] == 32);
  e::Config c = t.chip.config(); c.maxRxBytes = 32; CHECK(t.d.bind(c).ok() && t.d.startReadUniqueId(id, 8).ok() && t.d.cancel().ok() && t.d.takeResult(t.r).ok());
  c.maxRxBytes = 31; CHECK(t.d.bind(c).ok() && t.d.startReadUniqueId(id, 8).code == e::Err::INVALID_CONFIG);
  // Blocking: the 8 bytes of the caller change only with success, not with bytes that came too late.
  const Bytes untouched(8, 0xAA);
  for (const uint32_t callMs : {1U, 2U}) for (const uint32_t limit : {1U, 2U, 3U}) {
    Rig k(p); e::BlockingMemory b(k.d, Chip::wait, &k.chip); uint8_t own[8]; std::memset(own, 0xAA, 8); k.chip.callMs = callMs;
    CHECK(b.readUniqueId(own, limit).code == (callMs < limit ? e::Err::OK : e::Err::TIMEOUT) && b.lastResult().bytesCompleted == 8);
    CHECK(std::memcmp(own, callMs < limit ? k.chip.uid.data() : untouched.data(), 8) == 0);
    std::memset(own, 0xAA, 8); k.chip.readFaultAfter = 0; CHECK(b.readUniqueId(own, 9).code == e::Err::I2C_TIMEOUT && std::memcmp(own, untouched.data(), 8) == 0);
  }
}
// The page shares the address counter of the memory.
static void currentAddressIsLost(const Part& p) {
  Rig t(p); uint8_t b[2]; e::Config c = t.chip.config(); c.supportsCurrentAddressRead = true; CHECK(t.d.bind(c).ok() && t.d.readByte(5, b[0]).ok());
  CHECK(t.d.settingsSnapshot().currentAddressKnown && t.finish(t.d.startReadIdentificationPage(0, b, 2)) && !t.d.settingsSnapshot().currentAddressKnown);
}
static bool refusedEverywhere(e::EEPROM24Cxx& d, e::Err expected) {
  uint8_t b[8]{};
  return d.startReadIdentificationPage(0, b, 1).code == expected && d.startWriteIdentificationPage(0, b, 1).code == expected &&
      d.startReadUniqueId(b, 8).code == expected && d.startReadIdentificationLock().code == expected &&
      d.startLockIdentificationPagePermanently(CONSENT).code == expected && d.requestReadIdentificationPage(1, 0, b, 1).code == expected &&
      d.requestWriteIdentificationPage(1, 0, b, 1).code == expected && d.requestReadUniqueId(1, b, 8).code == expected &&
      d.requestReadIdentificationLock(1).code == expected && d.requestLockIdentificationPagePermanently(1, CONSENT).code == expected;
}
static void partsWithoutPage() {
  const Part none{V::C64, 8192, 32, 5, 0, false, false}; Chip chip(none); unsigned tested = 0;
  { const Part& p = none; e::EEPROM24Cxx d; CHECK(refusedEverywhere(d, e::Err::NOT_INITIALIZED) && d.identificationPage().pageBytes == 0); }
  for (unsigned v = 0; std::strcmp(e::variantName(static_cast<V>(v)), "invalid") != 0; ++v) {
    const Part p{static_cast<V>(v), 0, 0, 0, 0, false, false}; bool has = false; for (const Part& part : parts) has = has || part.variant == p.variant;
    if (has) continue;
    e::Config c = chip.config(); c.variant = p.variant; c.i2cAddress = 0x50; if (p.variant == V::CUSTOM) c.customGeometry = {4096, 32, 2, 0, 0, 5};
    e::EEPROM24Cxx d; CHECK(d.bind(c).ok() && d.identificationPage().pageBytes == 0 && refusedEverywhere(d, e::Err::UNSUPPORTED)); ++tested;
  }
  const Part& p = none; CHECK(tested == 14 && chip.frames() == 0);
}
static void blocking(const Part& p) {
  Rig t(p); e::BlockingMemory b(t.d, Chip::wait, &t.chip); const Bytes data = pattern(p.page, 11); Bytes back(p.page); uint8_t id[8]; Lock state = Lock::UNKNOWN; CHECK(t.bound);
  CHECK(b.writeIdentificationPage(0, data.data(), p.page).ok() && t.chip.page == data && b.lastResult().writeCommit == Commit::ACCEPTED);
  CHECK(b.readIdentificationPage(0, back.data(), p.page).ok() && back == data);
  CHECK(b.writeVerifyIdentificationPage(1, data.data(), 4).ok() && b.lastResult().match && t.chip.page[1] == data[0]);
  CHECK(b.writeIdentificationPage(p.page - 1, data.data(), 2).code == e::Err::ADDRESS_OUT_OF_RANGE);
  CHECK(b.readUniqueId(id).code == (p.hasUniqueId ? e::Err::OK : e::Err::UNSUPPORTED)); if (p.hasUniqueId) CHECK(std::memcmp(id, t.chip.uid.data(), 8) == 0);
  CHECK(b.readIdentificationLock(state).code == (p.showsLock ? e::Err::OK : e::Err::UNSUPPORTED) && state == (p.showsLock ? Lock::UNLOCKED : Lock::UNKNOWN));
  CHECK(b.lockIdentificationPagePermanently(e::PermanentLock::NOT_CONFIRMED).code == e::Err::INVALID_PARAM && t.chip.lockAttempts == 0);
  CHECK(b.lockIdentificationPagePermanently(CONSENT).ok() && t.chip.locked && t.chip.writes.back() == t.chip.lockCommand());
  CHECK(b.lastResult().identificationLock == (p.showsLock ? Lock::LOCKED : Lock::UNKNOWN));
  if (p.showsLock) {
    CHECK(b.readIdentificationLock(state).ok() && state == Lock::LOCKED); t.chip.readFaultAfter = 0; state = Lock::UNLOCKED;
    CHECK(!b.readIdentificationLock(state).ok() && state == Lock::UNLOCKED); // Unchanged on failure.
  }
  CHECK(b.lockIdentificationPagePermanently(CONSENT).code == e::Err::ALREADY_SENT && b.writeIdentificationPage(0, data.data(), 1).code == e::Err::I2C_NACK_DATA && t.chip.lockAttempts == 1);
}
// The blocking calls wait for an earlier write cycle inside their own deadline.
static void blockingInWriteCycle(const Part& p) {
  Rig t(p); e::BlockingMemory b(t.d, Chip::wait, &t.chip); uint8_t byte = 0x61, id[8]; Lock state = Lock::UNKNOWN; CHECK(t.bound);
  const auto leaveCycle = [&]() { return b.writeIdentificationPage(0, &byte, 1, 1).code == e::Err::TIMEOUT && t.d.settingsSnapshot().writeCyclePending; };
  std::vector<std::function<e::Status(uint32_t)>> methods = {
      [&](uint32_t limit) { return b.readIdentificationPage(0, &byte, 1, limit); },
      [&](uint32_t limit) { return b.writeIdentificationPage(0, &byte, 1, limit); },
      [&](uint32_t limit) { return b.writeVerifyIdentificationPage(0, &byte, 1, limit); }};
  if (p.hasUniqueId) methods.push_back([&](uint32_t limit) { return b.readUniqueId(id, limit); });
  if (p.showsLock) methods.push_back([&](uint32_t limit) { return b.readIdentificationLock(state, limit); });
  methods.push_back([&](uint32_t limit) { return b.lockIdentificationPagePermanently(CONSENT, limit); }); // The last one: it locks.
  for (const auto& method : methods) {
    const bool locks = &method == &methods.back(); if (!locks) CHECK(leaveCycle() && method(1000).ok());
    // A deadline that ends in the wait sends nothing, so not the lock command either.
    CHECK(leaveCycle()); const size_t frames = t.chip.frames(); const e::Status late = method(p.writeMs);
    CHECK(late.code == e::Err::TIMEOUT && late.detail == 10 && t.chip.frames() == frames && t.chip.lockAttempts == 0);
    // The rest of the deadline is left for the transfer: 1 ms, and the callback takes it.
    CHECK(leaveCycle()); const uint32_t leftAt = t.chip.ms; t.chip.callMs = 1; const e::Status shared = method(p.writeMs + 1U); t.chip.callMs = 0;
    CHECK(shared.code == e::Err::TIMEOUT && shared.detail == 0 && t.chip.ms == leftAt + p.writeMs + 1U && t.chip.locked == locks && b.waitUntilReady().ok());
  }
  CHECK(t.chip.lockAttempts == 1 && b.lastResult().bytesAccepted == 1 && b.lockIdentificationPagePermanently(CONSENT).code == e::Err::ALREADY_SENT);
}
// The clock can move between the call and its first bus access. The permanent command must not go out late.
static void lateLock(const Part& p) {
  for (const bool inWriteCycle : {false, true}) for (unsigned jumpAt = 1; jumpAt <= 6; ++jumpAt) {
    Rig t(p); e::BlockingMemory b(t.d, Chip::wait, &t.chip); const uint8_t byte = 1; CHECK(t.bound);
    if (inWriteCycle) CHECK(b.writeIdentificationPage(0, &byte, 1, 1).code == e::Err::TIMEOUT && t.d.settingsSnapshot().writeCyclePending);
    const size_t frames = t.chip.frames(); t.chip.samples = 0; t.chip.jumpAt = jumpAt;
    const e::Status s = b.lockIdentificationPagePermanently(CONSENT, 900); const bool inTime = t.chip.locked;
    // Reading 1 is the start of the call. Without an earlier write, reading 3 is the first poll.
    CHECK(inTime == (jumpAt == 1 || (!inWriteCycle && jumpAt > 3)) && t.chip.lockAttempts == (inTime ? 1U : 0U));
    if (jumpAt == 1) { CHECK(s.ok()); continue; }
    CHECK(s.code == e::Err::TIMEOUT && t.chip.frames() == frames + (inTime ? 1U : 0U) && !t.d.settingsSnapshot().resultPending);
    if (!inTime) { t.chip.jumpAt = 0; CHECK(b.lockIdentificationPagePermanently(CONSENT).ok() && t.chip.locked && t.chip.lockAttempts == 1); }
  }
}
int main() {
  for (const Part& p : parts) {
    rigNeedsItsOwnResult(p); pageWriteAndRead(p); pageEnd(p); ownerRequests(p); lockOnce(p); onlyTheLockCallLocks(p); lostAnswer(p); lockNotTaken(p);
    lockStateRead(p); lockProof(p); lockDeadline(p); lateLock(p); chipBusy(p); uniqueId(p); currentAddressIsLost(p); blocking(p); blockingInWriteCycle(p);
  }
  partsWithoutPage();
  if (failures == 0) std::printf("[PASS] Identification Page\n");
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
