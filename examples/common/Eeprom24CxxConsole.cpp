#if __has_include("git_info.h")  // from the ESP-IDF build, PlatformIO gives the macros itself
#include "git_info.h"
#endif

#include "Eeprom24CxxConsole.h"

#include <EEPROM24Cxx/BlockingMemory.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <optional>

#include "BoardConfig.h"
#include "MemoryBus.h"

#ifndef EEPROM24CXX_GIT_COMMIT_FULL  // 40 digits, from scripts/generate_version.py
#define EEPROM24CXX_GIT_COMMIT_FULL "unknown"
#endif

using namespace testkit;
namespace ee = ::EEPROM24Cxx;  // the driver class has the name of its namespace
using ee::Err;
using ee::Status;
using ee::TransferResult;
using ee::WriteCommit;

namespace example {
namespace {

constexpr size_t BLOCK = 256;     // piece of a long command, and the largest page
constexpr size_t ROW_BYTES = 32;  // data in one row

enum class Area : uint8_t { Memory, Page };

/// Bytes that a test has to put back.
struct Saved {
  Area area = Area::Memory;
  ee::DeviceVariant variant = {};
  uint8_t device = 0;
  uint32_t address = 0;
  size_t size = 0;  // 0: nothing
  uint8_t bytes[BLOCK] = {};
};

void waitMs(uint32_t ms, void*);

struct App {
  explicit App(const Board& given) : board(given), bus(given.bus) {}
  const Board board;
  MemoryBus bus;
  MemoryBus::Counters since;  // of the last "stats reset", so that a job that runs still counts its writes
  ee::EEPROM24Cxx driver;
  ee::BlockingMemory memory{driver, waitMs};
  ee::Config next;              // for the next init
  uint32_t transferLimit = 0;  // of the job rows, 0: none
  uint32_t request = 0;
  bool isByHand = true;
  Call* job = nullptr;  // the command that waits as a job
  Saved saved;
  uint8_t data[BLOCK] = {};
  uint8_t other[BLOCK] = {};
};
std::optional<App> app;

ee::EEPROM24Cxx& driver() { return app->driver; }
uint32_t now() { return app->board.port.now(); }
uint32_t number(Call& c, size_t place) { return static_cast<uint32_t>(c.integer(place)); }
const char* yesNo(bool yes) { return yes ? "yes" : "no"; }
void atEnd(Call& c, const char* key, size_t value) { c.atEnd(key, static_cast<int64_t>(value)); }

// ---------------------------------------------------------------- answers
/// BUSY and CANCELLED without DRIVER_ are words of the console and mean its job.
Result answer(const Status& s) {
  if (s.ok() || s.inProgress()) return {};
  const char* const name = s.is(Err::BUSY) ? "DRIVER_BUSY" : s.is(Err::CANCELLED) ? "DRIVER_CANCELLED" : ee::errorName(s.code);
  return {name, static_cast<int32_t>(s.code), s.detail, s.msg};
}
Result answer(const I2cResult& r) {
  if (r.ok()) return {};
  if (r.cause == I2cCause::Nack) return answer(Status::Error(Err::I2C_NACK_ADDR, "Nobody acknowledged the address", r.raw));
  if (r.cause == I2cCause::Timeout) return answer(Status::Error(Err::I2C_TIMEOUT, "The transfer took too long", r.raw));
  return answer(Status::Error(Err::I2C_ERROR, r.maybeNack ? "The transfer failed, perhaps nobody acknowledged" : "The transfer failed", r.raw));
}
Result different(uint32_t address) { return {"DIFFERENT", -1, static_cast<int32_t>(address), "the memory has other bytes from the address in detail"}; }
Result compare(uint32_t address, const uint8_t* wanted, const uint8_t* found, size_t size) {
  const size_t at = static_cast<size_t>(std::mismatch(wanted, wanted + size, found).first - wanted);
  return at == size ? Result{} : different(address + static_cast<uint32_t>(at));
}

// ---------------------------------------------------------------- times and waiting
const ee::Config& config() { return driver().isBound() ? driver().getConfig() : app->next; }
ee::Geometry layoutOf(const ee::Config& k) { return k.variant == ee::DeviceVariant::CUSTOM ? k.customGeometry : ee::geometryFor(k.variant); }
uint32_t cycleMs() { return config().writeCycleMs ? config().writeCycleMs : layoutOf(config()).writeCycleMs; }

/// The driver calls this while it waits inside of a call. A stop counts after the call.
void waitMs(uint32_t ms, void*) { app->job ? static_cast<void>(app->job->pause(ms)) : app->board.port.sleep(); }
void pauseFor(uint32_t ms) {
  for (const uint32_t start = now(); now() - start <= ms;) waitMs(1, nullptr);
}
/// Raw transfers and the binding go past the driver, so they wait for its write cycle here.
void settle() {
  for (driver().tick(now()); driver().settingsSnapshot().writeCyclePending; driver().tick(now())) waitMs(1, nullptr);
}
/// Regular work of the driver and the console. False: the command has to end.
bool goesOn(Call& c) {
  const bool on = !app->job || c.keepGoing();
  driver().tick(now());
  return on;
}

/// Makes a job of a command, by itself if it can take longer than 100 ms (K12).
struct Work {
  enum Kind : uint8_t { IfLong, Job, Samples, ByHand };
  Work(Call& c, uint64_t bytes, uint64_t writes = 0, Kind kind = IfLong) {
    const size_t most = driver().maxReadDataBytes();
    const uint64_t ms = bytes * 20000 / board::I2C_FREQUENCY_HZ + (most ? bytes / most * 10 : 0) + writes * (cycleMs() + 25);
    if (ms < 100 && kind == IfLong) return;
    const uint32_t limit = static_cast<uint32_t>(kind == ByHand ? DAY_MS : std::min<uint64_t>(10000 + 10 * ms, DAY_MS));
    kind == Samples ? c.startSamples(limit) : c.startJob(limit);
    app->job = &c;
  }
  ~Work() { app->job = nullptr; }
  Work(const Work&) = delete;
  Work& operator=(const Work&) = delete;
};
/// Limit of one blocking call: every write cycle in full, and a scheduler tick of 10 ms for each of up to 512 transfers.
uint32_t callMs(size_t size) {
  const size_t most = std::max<size_t>(driver().maxWriteDataBytes(), 1);
  return 10000 + static_cast<uint32_t>(size / most + 2) * (cycleMs() + 30);
}

// ---------------------------------------------------------------- memory and page
/// Checks the whole range before the first piece of it is sent.
Result checked(Area area, uint32_t address, size_t size) {
  if (!driver().isBound()) return answer(Status::Error(Err::NOT_INITIALIZED, "No memory is bound, type init"));
  const uint32_t capacity = area == Area::Page ? driver().identificationPage().pageBytes : driver().capacityBytes();
  if (!capacity) return answer(Status::Error(Err::UNSUPPORTED, "This model has no Identification Page"));
  if (ee::memory::fitsRange(capacity, address, size)) return {};
  return answer(Status::Error(Err::ADDRESS_OUT_OF_RANGE, "The range ends behind the last byte", static_cast<int32_t>(capacity)));
}
Status readAt(Area area, uint32_t address, uint8_t* out, size_t size) {
  return area == Area::Page ? app->memory.readIdentificationPage(address, out, size, callMs(size)) : app->memory.read(address, out, size, callMs(size));
}

/// Rows of 32 bytes. People see the address, a program counts it from the first one with the index of the row.
void showBytes(Call& c, uint32_t address, const uint8_t* data, size_t size, bool isText = false) {
  for (size_t at = 0; at < size; at += ROW_BYTES) {
    char label[12];
    std::snprintf(label, sizeof(label), "0x%05x", static_cast<unsigned>(address + at));
    const size_t n = std::min(ROW_BYTES, size - at);
    isText ? c.value("text", std::string_view(reinterpret_cast<const char*>(data + at), n), named(label)) : c.bytes("data", data + at, n, named(label));
    c.row();
  }
}
/// Calls use(address, data, size) for each piece of the range.
template <class Use>
Result eachPiece(Call& c, Area area, uint32_t address, size_t size, Use use) {
  Result r = checked(area, address, size);
  for (size_t at = 0; r.ok() && at < size && goesOn(c);) {
    const size_t n = std::min(BLOCK, size - at);
    r = answer(readAt(area, address + static_cast<uint32_t>(at), app->data, n));
    if (r.ok()) use(address + static_cast<uint32_t>(at), app->data, n);
    at += n;
  }
  return r;
}
template <Area AREA, bool IS_TEXT = false>
Result read(Call& c) {
  const Work work(c, number(c, 1));
  return eachPiece(c, AREA, number(c, 0), number(c, 1), [&c](uint32_t at, const uint8_t* data, size_t n) { showBytes(c, at, data, n, IS_TEXT); });
}
Result crcOf(Call& c, uint32_t address, size_t size, uint32_t& crc) {
  if (size <= BLOCK) return answer(app->memory.crc32(address, size, crc, callMs(size)));
  uint32_t state = 0xFFFFFFFF;
  const Result r = eachPiece(c, Area::Memory, address, size, [&state](uint32_t, const uint8_t* data, size_t n) { state = ee::memory::crc32Update(state, data, n); });
  crc = ~state;
  return r;
}
Result crc(Call& c) {
  const Work work(c, number(c, 1));
  uint32_t value = 0;
  const Result r = crcOf(c, number(c, 0), number(c, 1), value);
  if (goesOn(c)) r.ok() ? c.hexValue("crc32", value, 8) : c.notRead("crc32", r);
  return r;
}

/// Reads of the driver that return at once, or after all transfers of the range.
template <Status (*READ)(uint32_t, uint8_t*, size_t), size_t SIZE_PLACE, bool IS_CURRENT = false>
Result readOnce(Call& c) {
  settle();
  const uint32_t address = IS_CURRENT ? driver().currentAddress() : number(c, SIZE_PLACE - 1);
  const size_t size = number(c, SIZE_PLACE);
  const Result r = answer(READ(address, app->data, size));
  if (r.ok()) showBytes(c, address, app->data, size);
  return r;
}
Status blockingOnce(uint32_t address, uint8_t* data, size_t size) { return app->memory.readOnce(address, data, size, callMs(size)); }
Status blockingCurrent(uint32_t, uint8_t* data, size_t size) { return app->memory.readCurrentAddress(data, size, callMs(size)); }
Status syncCurrent(uint32_t, uint8_t* data, size_t size) { return driver().readCurrentAddress(data, size); }
Status syncRead(uint32_t address, uint8_t* data, size_t size) { return driver().read(address, data, size); }
Status syncOnce(uint32_t address, uint8_t* data, size_t size) { return driver().readOnce(address, data, size); }
Result syncByte(Call& c) {
  settle();
  uint8_t value = 0;
  const Result r = answer(driver().readByte(number(c, 0), value));
  c.value("value", r, value);
  return r;
}

Result where(Call& c) {
  const uint32_t address = number(c, 0);
  const Result r = checked(Area::Memory, address, 1);
  if (!r.ok()) return r;
  const ee::Geometry g = layoutOf(config());
  c.value("page_start", ee::memory::pageStart(g, address));
  c.value("page_left", driver().pageRemaining(address));
  c.value("bank_left", ee::memory::bankRemaining(g, address));
  return {};
}

// ---------------------------------------------------------------- write
/// What a row wants in the memory.
struct Order {
  Area area;
  uint32_t address;
  size_t size;
  const uint8_t* data;  // nullptr: every byte is fill
  uint8_t fill = 0;
  bool verify = false, update = false, once = false;
};

Status send(const Order& o, size_t at, size_t n) {
  ee::BlockingMemory& m = app->memory;
  const uint32_t to = o.address + static_cast<uint32_t>(at), limit = callMs(n);
  if (!o.data) return o.verify ? m.fillVerify(to, o.fill, n, limit) : m.fill(to, o.fill, n, limit);
  const uint8_t* const data = o.data + at;
  if (o.area == Area::Page) return o.verify ? m.writeVerifyIdentificationPage(to, data, n, limit) : m.writeIdentificationPage(to, data, n, limit);
  if (o.once) return m.writeOnce(to, data, n, limit);
  if (o.update) return n == 1 ? m.updateByte(to, *data, o.verify, limit) : m.update(to, data, n, o.verify, limit);
  if (o.verify) return m.writeVerify(to, data, n, limit);
  return n == 1 ? m.writeByte(to, *data, limit) : m.write(to, data, n, limit);
}

/// Says what is in the memory after an error. If nobody knows whether a write happened, the bytes are read back first.
void explain(Call& c, const Order& o, size_t base, const TransferResult& t) {
  if (t.status.is(Err::VERIFY_MISMATCH)) {
    atEnd(c, "at", o.address + base + t.mismatchOffset);
    atEnd(c, "expected", t.expected);
    atEnd(c, "actual", t.actual);
  }
  if (t.lastChunkCommit != WriteCommit::INDETERMINATE) return;
  const size_t at = base + t.failedChunkOffset;
  const Status s = readAt(o.area, o.address + static_cast<uint32_t>(at), app->other, t.failedChunkLength);
  bool isEqual = s.ok();
  for (size_t i = 0; isEqual && i < t.failedChunkLength; ++i) isEqual = app->other[i] == (o.data ? o.data[at + i] : o.fill);
  atEnd(c, "at", o.address + at);
  c.atEnd("stored", !s.ok() ? "unknown" : yesNo(isEqual));
}

/// One call of the driver for each page, so that a stop counts before the next one.
Result writeAll(Call& c, const Order& o, size_t& done) {
  Result r;
  for (done = 0; r.ok() && done < o.size && goesOn(c);) {
    const size_t rest = o.size - done;
    const size_t page = o.area == Area::Page ? rest : driver().pageRemaining(o.address + static_cast<uint32_t>(done));
    const size_t n = o.once ? rest : std::min({rest, page, driver().maxWriteDataBytes()});
    const uint32_t last = app->memory.lastResult().requestId;
    const Status s = send(o, done, n);
    // A refused call leaves the result of an earlier one.
    if (app->memory.lastResult().requestId != last && !s.ok()) explain(c, o, done, app->memory.lastResult());
    if (s.ok()) done += n;
    r = answer(s);
  }
  return r;
}
size_t writesFor(size_t size) { return size / std::max<size_t>(driver().maxWriteDataBytes(), 1) + 2; }

Result write(Call& c, const Order& o) {
  Result r = checked(o.area, o.address, o.size);
  if (!r.ok()) return r;
  const Work work(c, 2 * uint64_t{o.size}, writesFor(o.size));
  const uint32_t before = app->bus.counters.writes;
  size_t done = 0;
  r = writeAll(c, o, done);
  atEnd(c, "bytes", done);
  atEnd(c, "writes", app->bus.counters.writes - before);
  c.verified(o.verify && done == o.size);
  return r;
}
enum class How : uint8_t { Plain, Once, Verify, Update, UpdateVerify };
template <How HOW, Area AREA = Area::Memory>
Result write(Call& c) {
  const size_t size = c.hex(1, app->data, BLOCK);
  const bool verify = HOW == How::Verify || HOW == How::UpdateVerify;
  return write(c, {AREA, number(c, 0), size, app->data, 0, verify, HOW == How::Update || HOW == How::UpdateVerify, HOW == How::Once});
}
template <bool VERIFY>
Result fill(Call& c) {
  return write(c, {Area::Memory, number(c, 0), number(c, 2), nullptr, static_cast<uint8_t>(number(c, 1)), VERIFY});
}
template <bool ONCE>
Result verify(Call& c) {
  const uint32_t address = number(c, 0);
  const size_t size = c.hex(1, app->data, BLOCK);
  const uint32_t last = app->memory.lastResult().requestId;
  const Status s = ONCE ? app->memory.verifyOnce(address, app->data, size, callMs(size)) : app->memory.verify(address, app->data, size, callMs(size));
  if (app->memory.lastResult().requestId != last) explain(c, {Area::Memory, address, size, app->data}, 0, app->memory.lastResult());
  return answer(s);
}

// ---------------------------------------------------------------- typed values
using Memory = ee::BlockingMemory;
template <class T>
using ReadValue = Status (Memory::*)(uint32_t, T&, uint32_t);
template <class T>
using WriteValue = Status (Memory::*)(uint32_t, T, uint32_t);

template <class T>
Result getValue(Call& c, ReadValue<T> read) {
  T value{};
  const Result r = answer((app->memory.*read)(number(c, 1), value, callMs(sizeof(T))));
  char text[32];
  if constexpr (std::is_floating_point_v<T>) std::snprintf(text, sizeof(text), "%.*g", std::numeric_limits<T>::max_digits10, static_cast<double>(value));
  else if constexpr (std::is_signed_v<T>) std::snprintf(text, sizeof(text), "%lld", static_cast<long long>(value));
  else std::snprintf(text, sizeof(text), "%llu", static_cast<unsigned long long>(value));
  c.value("value", r, text);
  return r;
}
/// Always reads the value back.
template <class T>
Result putValue(Call& c, WriteValue<T> write, ReadValue<T> read, T value) {
  const uint32_t address = number(c, 1), before = app->bus.counters.writes;
  const Result r = answer((app->memory.*write)(address, value, callMs(sizeof(T))));
  const uint32_t writes = app->bus.counters.writes - before;
  atEnd(c, "writes", writes);
  if (!writes) return r;
  T found{};
  const Result back = answer((app->memory.*read)(address, found, callMs(sizeof(T))));
  const bool isEqual = back.ok() && !std::memcmp(&found, &value, sizeof(T));
  c.verified(isEqual);
  if (!r.ok()) c.atEnd("stored", back.ok() ? yesNo(isEqual) : "unknown");
  return !r.ok() ? r : !back.ok() ? back : isEqual ? Result{} : different(address);
}
template <class T>
Result putInteger(Call& c, WriteValue<T> write, ReadValue<T> read) {
  using Limits = std::numeric_limits<T>;
  constexpr int64_t LOW = std::is_signed_v<T> ? static_cast<int64_t>(Limits::min()) : 0;
  constexpr int64_t HIGH = sizeof(T) < 8 ? static_cast<int64_t>(Limits::max()) : INT64_MAX;
  int64_t value = 0;
  if (!readInteger(c.word(2), LOW, HIGH, value)) return {"BAD_ARGUMENT", -1, 3, "the value does not fit the type"};
  return putValue(c, write, read, static_cast<T>(value));
}
#define INTEGER_TYPES "u8|bool|u16|u32|u64|i32|i64|u16be|u32be|u64be"
Result getNumber(Call& c) {
  switch (c.choice(0)) {
    case 0: return getValue(c, &Memory::readUint8);
    case 1: return getValue(c, &Memory::readBool);
    case 2: return getValue(c, &Memory::readUint16Le);
    case 3: return getValue(c, &Memory::readUint32Le);
    case 4: return getValue(c, &Memory::readUint64Le);
    case 5: return getValue(c, &Memory::readInt32Le);
    case 6: return getValue(c, &Memory::readInt64Le);
    case 7: return getValue(c, &Memory::readUint16Be);
    case 8: return getValue(c, &Memory::readUint32Be);
    case 9: return getValue(c, &Memory::readUint64Be);
    case 10: return getValue(c, &Memory::readFloatLe);
    default: return getValue(c, &Memory::readDoubleLe);
  }
}
Result putNumber(Call& c) {
  switch (c.choice(0)) {
    case 0: return putInteger(c, &Memory::writeUint8, &Memory::readUint8);
    case 1: return putInteger(c, &Memory::writeBool, &Memory::readBool);
    case 2: return putInteger(c, &Memory::writeUint16Le, &Memory::readUint16Le);
    case 3: return putInteger(c, &Memory::writeUint32Le, &Memory::readUint32Le);
    case 4: return putInteger(c, &Memory::writeUint64Le, &Memory::readUint64Le);
    case 5: return putInteger(c, &Memory::writeInt32Le, &Memory::readInt32Le);
    case 6: return putInteger(c, &Memory::writeInt64Le, &Memory::readInt64Le);
    case 7: return putInteger(c, &Memory::writeUint16Be, &Memory::readUint16Be);
    case 8: return putInteger(c, &Memory::writeUint32Be, &Memory::readUint32Be);
    default: return putInteger(c, &Memory::writeUint64Be, &Memory::readUint64Be);
  }
}
Result putFloat(Call& c) {
  if (c.choice(0) == 0) return putValue(c, &Memory::writeFloatLe, &Memory::readFloatLe, c.real(2));
  return putValue(c, &Memory::writeDoubleLe, &Memory::readDoubleLe, static_cast<double>(c.real(2)));
}

// ---------------------------------------------------------------- Identification Page
Result showLock(Call& c, const Result& r, ee::IdentificationLock state) {
  if (r.number == static_cast<int32_t>(Err::UNSUPPORTED) || r.number == static_cast<int32_t>(Err::NOT_INITIALIZED)) return r;
  c.value("lock", ee::identificationLockName(state));
  if (state == ee::IdentificationLock::UNKNOWN) c.line("A locked page stays UNKNOWN on an ESP32, because it cannot prove which byte was refused.");
  return r;
}
Result pageState(Call& c) {
  ee::IdentificationLock state = ee::IdentificationLock::UNKNOWN;
  const Result r = answer(app->memory.readIdentificationLock(state, callMs(1)));
  return showLock(c, r, state);
}
Result uniqueId(Call& c) {
  uint8_t id[ee::cmd::UNIQUE_ID_BYTES] = {};
  const Result r = answer(app->memory.readUniqueId(id, callMs(sizeof(id))));
  if (r.ok()) c.bytes("uid", id, sizeof(id));
  return r;
}

// ---------------------------------------------------------------- driver
Result init(Call& c) {
  const Work work(c, 0, 1);
  settle();
  return answer(app->memory.begin(app->next));
}
Result bind(Call& c) {
  const Work work(c, 0, 1);
  settle();
  return answer(app->memory.bind(app->next));
}
Result unbind(Call&) {
  app->memory.end();
  return {};
}
Result probe(Call& c) {
  settle();
  const Result r = answer(driver().probe());
  c.hexValue("addr", config().i2cAddress, 2);
  c.value("identity", r, "none");
  return r;
}
Result recover(Call&) {
  settle();
  return answer(driver().recover());
}
Result ready(Call& c) {
  const Work work(c, 0, 1);
  return answer(app->memory.waitUntilReady(callMs(0)));
}
Result forget(Call& c) {
  if (c.choice(0)) return answer(driver().invalidateDeviceState());
  driver().invalidateCurrentAddress();
  return {};
}
Result showState(Call& c) {
  const ee::SettingsSnapshot s = driver().settingsSnapshot();
  c.value("state", ee::driverStateName(s.state));
  c.value("model", driver().variantName());
  c.value("ok", s.totalSuccess);
  c.value("failed", s.totalFailures);
  c.value("failed_in_row", s.consecutiveFailures);
  c.value("busy_polls", s.writeBusyPolls);
  c.value("last_error", ee::errorName(s.lastError.code));
  c.value("last_ok_ms", s.lastOkMs);
  c.value("last_error_ms", s.lastErrorMs);
  if (s.currentAddressKnown) c.hexValue("pointer", s.currentAddress, 5);
  else c.value("pointer", "unknown");
  c.value("writing", yesNo(s.writeCyclePending));
  c.value("transfer", ee::transferStateName(driver().transferSnapshot().state));
  c.value("to_restore", app->saved.size);
  return {};
}

// ---------------------------------------------------------------- settings of the driver
void showConfig(Call& c, const char* set, const ee::Config& k) {
  const ee::Geometry g = layoutOf(k);
  c.value("set", set);
  c.value("model", ee::variantName(k.variant));
  c.value("size", g.capacityBytes);
  c.value("page", g.pageSizeBytes);
  c.value("ptr", g.wordAddressBytes);
  c.value("bits", g.bankAddressBits);
  c.value("shift", g.bankAddressShift);
  c.value("cycle_ms", g.writeCycleMs);
  c.hexValue("addr", k.i2cAddress, 2);
  c.value("timeout_ms", k.i2cTimeoutMs);
  c.value("tx", k.maxTxBytes);
  c.value("rx", k.maxRxBytes);
  c.value("writecycle_ms", k.writeCycleMs);
  c.value("offline", k.offlineThreshold);
  c.value("ackpoll", k.i2cProbe ? "on" : "off");
  c.value("clockstep_ms", k.clockStepMs);
  c.value("pointer", k.supportsCurrentAddressRead ? "on" : "off");
}
Result settings(Call& c) {
  showConfig(c, "next", app->next);
  c.row();
  if (driver().isBound()) {
    const ee::IdentificationPage page = driver().identificationPage();
    showConfig(c, "used", driver().getConfig());
    c.value("write_bytes", driver().maxWriteDataBytes());
    c.value("read_bytes", driver().maxReadDataBytes());
    c.value("id_page", page.pageBytes);
    c.value("uid", page.uniqueIdBytes);
    c.value("lock_state", yesNo(page.lockStatusReadable));
    c.row();
  }
  c.value("sda", board::I2C_SDA);
  c.value("scl", board::I2C_SCL);
  c.value("clock_hz", board::I2C_FREQUENCY_HZ);
  c.value("wp_pin", board::WP_PIN);
  return {};
}
Result later(Call& c) {
  c.line("Takes effect with init.");
  return {};
}
using Variant = ee::DeviceVariant;
constexpr Variant MODELS[] = {Variant::ZETTA_ZD24C02B, Variant::C01, Variant::C02, Variant::C04, Variant::C08, Variant::C16, Variant::C32,
                              Variant::C64, Variant::C128, Variant::C256, Variant::C512, Variant::MICROCHIP_24LC1025, Variant::ST_M24M01};
constexpr Variant PAGE_MODELS[] = {Variant::ZETTA_ZD24C32A, Variant::ZETTA_ZD24C128A, Variant::ZETTA_ZD24C256A,
                                   Variant::ZETTA_ZD24C512A, Variant::ZETTA_ZD24C1MA, Variant::ST_M24M01_D};
template <const auto& LIST>
Result setModel(Call& c) {
  app->next.variant = LIST[c.choice(0)];
  return later(c);
}
Result setLayout(Call& c) {
  app->next.variant = Variant::CUSTOM;
  app->next.customGeometry = {number(c, 0), static_cast<uint16_t>(number(c, 1)), static_cast<uint8_t>(number(c, 2)),
                              static_cast<uint8_t>(number(c, 3)), static_cast<uint8_t>(number(c, 4)), number(c, 5)};
  return later(c);
}
Result showAddress(Call& c) {
  c.hexValue("addr", app->next.i2cAddress, 2);
  return {};
}
template <class T, T ee::Config::* FIELD>
Result setNumber(Call& c) {
  app->next.*FIELD = static_cast<T>(number(c, 0));
  return later(c);
}
Result setLimits(Call& c) {
  app->next.maxTxBytes = number(c, 0);
  app->next.maxRxBytes = number(c, 1);
  return later(c);
}
Result setAckPolling(Call& c) {
  app->bus.attach(app->next);
  if (!c.isOn(0)) app->next.i2cProbe = nullptr;
  return later(c);
}
Result setPointerReads(Call& c) {
  app->next.supportsCurrentAddressRead = c.isOn(0);
  return later(c);
}

// ---------------------------------------------------------------- bus
Result scan(Call& c) {
  const Work work(c, 0, 1, Work::Job);
  settle();
  size_t found = 0;
  Result r;
  for (uint8_t device = 0x08; device <= 0x77 && r.ok() && goesOn(c); ++device) {
    const I2cResult answered = app->bus.transfer(device, nullptr, 0, nullptr, 0, config().i2cTimeoutMs);
    if (answered.cause == I2cCause::Nack) continue;
    r = answer(answered);
    if (!r.ok()) continue;
    ++found;
    c.hexValue("addr", device, 2);
    c.value("use", device >= 0x50 && device <= 0x57 ? "memory" : device >= 0x58 && device <= 0x5F ? "id_page" : "other");
  }
  atEnd(c, "found", found);
  return r;
}
Result probeAt(Call& c) {
  settle();
  return answer(app->bus.transfer(static_cast<uint8_t>(number(c, 0)), nullptr, 0, nullptr, 0, config().i2cTimeoutMs));
}
/// As many pointer bytes as the layout has. 0: the pointer does not fit.
size_t putPointer(uint32_t pointer, uint8_t* tx) {
  if (layoutOf(config()).wordAddressBytes == 2) {
    tx[0] = static_cast<uint8_t>(pointer >> 8);
    tx[1] = static_cast<uint8_t>(pointer);
    return 2;
  }
  tx[0] = static_cast<uint8_t>(pointer);
  return pointer > 0xFF ? 0 : 1;
}
Result pointerTooLong() { return {"BAD_ARGUMENT", -1, 2, "this layout has a pointer of one byte"}; }
Result rawRead(Call& c) {
  uint8_t tx[2];
  const size_t pointer = putPointer(number(c, 1), tx), size = number(c, 2);
  if (!pointer) return pointerTooLong();
  settle();
  const I2cResult r = app->bus.transfer(static_cast<uint8_t>(number(c, 0)), tx, pointer, app->data, size, config().i2cTimeoutMs);
  driver().invalidateCurrentAddress();
  if (r.ok()) showBytes(c, number(c, 1), app->data, size);
  return answer(r);
}
Result rawCurrent(Call& c) {
  const size_t size = number(c, 1);
  settle();
  const I2cResult r = app->bus.transfer(static_cast<uint8_t>(number(c, 0)), nullptr, 0, app->data, size, config().i2cTimeoutMs);
  driver().invalidateCurrentAddress();
  if (r.ok()) showBytes(c, 0, app->data, size);
  return answer(r);
}
/// One transfer past the driver, so this waits the write cycle itself.
Result rawWrite(Call& c) {
  uint8_t tx[2 + 64];
  const uint8_t device = static_cast<uint8_t>(number(c, 0));
  const size_t pointer = putPointer(number(c, 1), tx);
  if (!pointer) return pointerTooLong();
  const size_t size = c.hex(2, tx + pointer, sizeof(tx) - pointer);
  const Work work(c, 0, 1);
  settle();
  const I2cResult r = app->bus.transfer(device, tx, pointer + size, nullptr, 0, config().i2cTimeoutMs);
  driver().invalidateDeviceState();
  if (r.noEffect()) return answer(r);
  pauseFor(cycleMs());
  const I2cResult read = app->bus.transfer(device, tx, pointer, app->other, size, config().i2cTimeoutMs);
  const Result back = read.ok() ? compare(number(c, 1), tx + pointer, app->other, size) : answer(read);
  c.verified(back.ok());
  if (!r.ok()) c.atEnd("stored", read.ok() ? yesNo(back.ok()) : "unknown");
  return r.ok() ? back : answer(r);
}
/// The Stop of the reset can start the write of a page that was cut off, so a write cycle follows.
Result freeBus() {
  const I2cReset r = app->bus.reset();
  driver().invalidateDeviceState();
  pauseFor(cycleMs());
  if (r.ok()) return {};
  return answer(Status::Error(Err::I2C_BUS, r.lines == I2cLines::SdaLow ? "SDA stays low" : r.lines == I2cLines::SclLow ? "SCL stays low" : "The I2C driver did not start", r.driver));
}
Result busReset(Call& c) {
  const Work work(c, 0, 1);
  const Result r = freeBus();
  c.effect(r.ok() ? Effect::Changed : Effect::Unknown);
  c.verified(r.ok());
  return r;
}
Result stats(Call& c) {
  const MemoryBus::Counters &n = app->bus.counters, &since = app->since;
  c.value("reads", n.reads - since.reads);
  c.value("writes", n.writes - since.writes);
  c.value("probes", n.probes - since.probes);
  c.value("failed", n.failed - since.failed);
  c.value("late", n.late - since.late);
  return {};
}
Result clearStats(Call&) {
  app->since = app->bus.counters;
  return {};
}

Result noPin() { return answer(Status::Error(Err::UNSUPPORTED, "BoardConfig.h names no write protect pin")); }
Result showProtect(Call& c) {
  if (!app->board.protect) return noPin();
  c.value("wp", app->board.protect->isProtected() ? "on" : "off");
  return {};
}
template <bool ON>
Result setProtect(Call& c) {
  if (!app->board.protect) return c.effect(Effect::None), noPin();
  const bool isGood = app->board.protect->set(ON);
  c.effect(isGood ? Effect::Changed : Effect::Unknown);
  c.verified(isGood);
  return isGood ? Result{} : Result{"WP_PIN", -1, 0, "the pin does not have that level"};
}

// ---------------------------------------------------------------- transfers by hand
void showTransfer(Call& c, const TransferResult& t) {
  c.value("kind", ee::transferKindName(t.kind));
  c.value("state", ee::transferStateName(t.state));
  c.value("done", t.bytesCompleted);
  c.value("accepted", t.bytesAccepted);
  c.value("skipped", t.bytesSkipped);
  c.value("verified", t.bytesVerified);
  c.value("commit", ee::writeCommitName(t.writeCommit));
}
/// Holds the transfer until "job step" and "job go" have moved it to its end.
Result drive(Call& c, const Status& admitted, const Order& o = {Area::Memory, 0, 0, nullptr}) {
  if (!admitted.ok()) return answer(admitted);
  app->isByHand = true;
  const Work work(c, 0, 0, Work::ByHand);
  while (driver().isTransferBusy() && c.pause(app->isByHand ? 20 : 1)) {
    app->isByHand ? driver().tick(now()) : static_cast<void>(driver().pollTransfer(app->request, now(), 1));
  }
  if (driver().isTransferBusy()) driver().cancelTransfer(app->request);
  TransferResult t;
  driver().takeTransferResult(app->request, t);
  showTransfer(c, t);
  if (t.kind == ee::TransferKind::IDENTIFICATION_LOCK_READ) return showLock(c, answer(t.status), t.identificationLock);
  c.row();
  const bool isRead = t.kind == ee::TransferKind::READ || t.kind == ee::TransferKind::CURRENT_READ ||
                      t.kind == ee::TransferKind::IDENTIFICATION_READ || t.kind == ee::TransferKind::UNIQUE_ID_READ;
  if (isRead) showBytes(c, t.address, app->data, t.bytesCompleted);
  if (o.size) explain(c, o, 0, t);
  c.verified(t.writeCommit == WriteCommit::VERIFIED);
  return answer(t.status);
}
uint32_t nextRequest() { return app->request = app->request % 0x7FFFFFFF + 1; }

Result jobRead(Call& c) { return drive(c, driver().requestRead(nextRequest(), number(c, 0), app->data, number(c, 1), app->transferLimit)); }
Result jobCurrent(Call& c) { return drive(c, driver().requestCurrentRead(nextRequest(), app->data, number(c, 0), app->transferLimit)); }
Result jobVerify(Call& c) {
  const Order o{Area::Memory, number(c, 0), c.hex(1, app->data, BLOCK), app->data};
  return drive(c, driver().requestVerify(nextRequest(), o.address, o.data, o.size, app->transferLimit), o);
}
Result jobWrite(Call& c) {
  const Order o{Area::Memory, number(c, 1), c.hex(2, app->data, BLOCK), app->data};
  const uint32_t id = nextRequest();
  return drive(c, c.choice(0) ? driver().requestVerifiedWrite(id, o.address, o.data, o.size, app->transferLimit)
                              : driver().requestWrite(id, o.address, o.data, o.size, app->transferLimit), o);
}
Result jobFill(Call& c) {
  const Order o{Area::Memory, number(c, 1), number(c, 3), nullptr, static_cast<uint8_t>(number(c, 2))};
  const uint32_t id = nextRequest();
  return drive(c, c.choice(0) ? driver().requestVerifiedFill(id, o.address, o.fill, o.size, app->transferLimit)
                              : driver().requestFill(id, o.address, o.fill, o.size, app->transferLimit), o);
}
Result jobUpdate(Call& c) {
  const Order o{Area::Memory, number(c, 1), c.hex(2, app->data, BLOCK), app->data};
  return drive(c, driver().requestUpdate(nextRequest(), o.address, o.data, o.size, c.choice(0) != 0, app->transferLimit), o);
}
Result jobPageRead(Call& c) {
  return drive(c, driver().requestReadIdentificationPage(nextRequest(), number(c, 0), app->data, number(c, 1), app->transferLimit));
}
Result jobPageWrite(Call& c) {
  const Order o{Area::Page, number(c, 1), c.hex(2, app->data, BLOCK), app->data};
  return drive(c, driver().requestWriteIdentificationPage(nextRequest(), o.address, o.data, o.size, c.choice(0) != 0, app->transferLimit), o);
}
Result jobUid(Call& c) { return drive(c, driver().requestReadUniqueId(nextRequest(), app->data, ee::cmd::UNIQUE_ID_BYTES, app->transferLimit)); }
Result jobState(Call& c) { return drive(c, driver().requestReadIdentificationLock(nextRequest(), app->transferLimit)); }

Result jobStep(Call& c) {
  const Status s = driver().pollTransfer(app->request, now(), number(c, 0));
  showTransfer(c, driver().transferSnapshot());
  return answer(s);
}
Result jobGo(Call&) {
  app->isByHand = false;
  return {};
}
Result jobEnd(Call& c) { return answer(c.choice(0) ? driver().timeoutTransfer(app->request) : driver().cancelTransfer(app->request)); }
Result jobLimit(Call& c) {
  app->transferLimit = number(c, 0);
  return {};
}

// ---------------------------------------------------------------- tests
/// Two reads of the same bytes must agree.
Result readTwice(Area area, uint32_t address, size_t size) {
  Result r = answer(readAt(area, address, app->data, size));
  if (r.ok()) r = answer(readAt(area, address, app->other, size));
  return r.ok() ? compare(address, app->data, app->other, size) : r;
}
Result selftest(Call& c) {
  Result r = checked(Area::Memory, 0, 0);
  if (!r.ok()) return r;
  const uint32_t capacity = driver().capacityBytes();
  const Work work(c, 2 * uint64_t{capacity}, 0, Work::Samples);
  const auto check = [&c](const char* name, const Result& result) {
    c.sample(result);
    c.value(name, result.ok() ? "ok" : result.name);
    c.row();
  };
  check("presence", answer(driver().probe()));
  uint32_t first = 0, second = 0;
  r = crcOf(c, 0, capacity, first);
  if (r.ok()) r = crcOf(c, 0, capacity, second);
  if (!goesOn(c)) return {};
  if (r.ok() && first != second) r = {"DIFFERENT", -1, 0, "two reads of the memory differ"};
  check("memory", r);
  if (r.ok()) c.hexValue("crc32", first, 8);
  if (const size_t size = driver().identificationPage().pageBytes) check("id_page", readTwice(Area::Page, 0, size));
  uint8_t id[2][ee::cmd::UNIQUE_ID_BYTES] = {};
  if (driver().identificationPage().uniqueIdBytes) {
    r = answer(app->memory.readUniqueId(id[0], callMs(8)));
    if (r.ok()) r = answer(app->memory.readUniqueId(id[1], callMs(8)));
    check("uid", r.ok() ? compare(0, id[0], id[1], sizeof(id[0])) : r);
  }
  return {};
}
Result stress(Call& c) {
  Result r = checked(Area::Memory, 0, ROW_BYTES);
  if (!r.ok()) return r;
  const uint32_t count = number(c, 0), capacity = driver().capacityBytes();
  const Work work(c, 2 * ROW_BYTES * uint64_t{count}, count, Work::Samples);
  Samples samples("read_ms", 0, "ms");
  for (uint32_t i = 0; i < count && goesOn(c); ++i) {
    const uint32_t start = now();
    r = readTwice(Area::Memory, static_cast<uint32_t>(i * ROW_BYTES % capacity), ROW_BYTES);
    c.sample(samples, r, now() - start);
    if (samples.count() == 100) c.row(samples);
  }
  c.row(samples);
  return {};
}

/// Writes only what differs, then compares all of it.
Result putBack() {
  Saved& s = app->saved;
  Result r;
  if (s.area == Area::Memory) {
    r = answer(app->memory.update(s.address, s.bytes, s.size, true, callMs(s.size)));
  } else {
    r = answer(readAt(s.area, s.address, app->other, s.size));
    if (r.ok() && !compare(s.address, s.bytes, app->other, s.size).ok()) {
      r = answer(app->memory.writeVerifyIdentificationPage(s.address, s.bytes, s.size, callMs(s.size)));
    }
  }
  if (r.ok()) r = answer(readAt(s.area, s.address, app->other, s.size));
  if (r.ok()) r = compare(s.address, s.bytes, app->other, s.size);
  if (r.ok()) s.size = 0;
  return r;
}
/// Saves the bytes and puts them back, also after an error or a stop. If that fails, they stay for "restore".
template <Area AREA>
Result testWrite(Call& c) {
  const uint32_t address = number(c, 0), rounds = number(c, 2);
  const size_t size = number(c, 1);
  Saved& s = app->saved;
  if (s.size) return {"NOT_RESTORED", -1, static_cast<int32_t>(s.address), "an earlier test must be put back first, see restore"};
  Result r = checked(AREA, address, size);
  if (!r.ok()) return r;
  const Work work(c, (rounds + 2) * uint64_t{size} * 2, (rounds + 1) * uint64_t{writesFor(size)}, Work::Samples);
  const uint32_t before = app->bus.counters.writes;
  r = answer(readAt(AREA, address, s.bytes, size));
  if (!r.ok()) return r;
  s.area = AREA;
  s.variant = config().variant;
  s.device = config().i2cAddress;
  s.address = address;
  s.size = size;
  uint32_t noise = app->board.port.random();
  for (uint32_t round = 0; round < rounds && r.ok() && goesOn(c); ++round) {
    for (size_t i = 0; i < size; ++i) {
      noise = noise * 1664525 + 1013904223;
      app->data[i] = static_cast<uint8_t>(round % 2 ? ~app->data[i] : noise >> 24);  // each bit both ways
    }
    size_t done = 0;
    r = writeAll(c, {AREA, address, size, app->data, 0, true}, done);
    if (!r.ok() || done == size) c.sample(r);
  }
  const Result back = putBack();
  c.cleanup(back);
  c.restored(back.ok());
  atEnd(c, "writes", app->bus.counters.writes - before);
  return r.ok() ? back : r;
}
Result restore(Call& c) {
  const Saved& s = app->saved;
  if (!s.size) return {"NO_SAVE", -1, 0, "no test has left bytes to put back"};
  if (!driver().isBound() || s.variant != config().variant || s.device != config().i2cAddress) {
    return {"OTHER_MEMORY", -1, s.device, "init with the model and address of the test first"};
  }
  const Work work(c, 4 * uint64_t{s.size}, writesFor(s.size));
  const uint32_t before = app->bus.counters.writes;
  const Result r = putBack();
  c.restored(r.ok());
  atEnd(c, "writes", app->bus.counters.writes - before);
  return r;
}

// ---------------------------------------------------------------- table
#define ADDRESS "<addr:0..524287>"
#define BYTES " <data:hex 1..64>"
constexpr const char* MEMORY_CHANGES = "bytes of the memory are written and stay without power";
constexpr const char* PAGE_CHANGES = "bytes of the Identification Page are written and stay without power";
constexpr const char* HAND = "job read,job current,job verify,job write,job fill,job update,job pageread,job pagewrite,job uid,job state";

constexpr Row TABLE[] = {
    HELP.example("help memory"), VERSION, STATUS(showState), RESULT, CANCEL, COLOR,

    Row("init", "", Class::Setting, "driver", "Bind the settings, then look for the memory", init).alias("begin"),
    Row("bind", "", Class::Setting, "driver", "Bind the settings without a transfer", bind),
    Row("end", "", Class::Setting, "driver", "Release the driver, the memory keeps all", unbind).alias("unbind"),
    Row("probe", "", Class::Read, "driver", "Does the memory answer? It has no identity", probe),
    Row("recover", "", Class::Setting, "driver", "Look for the memory and count the answer", recover),
    Row("ready", "", Class::Read, "driver", "Wait for the end of a write cycle", ready),
    Row("forget", "<pointer|chip>", Class::Read, "driver", "Forget the read pointer, or say that the chip has restarted", forget).example("forget chip"),
    Row("settings", "", Class::Cached, "driver", "Settings for the next init, in use, pins", settings),

    Row("model", "<zetta|24c01|24c02|24c04|24c08|24c16|24c32|24c64|24c128|24c256|24c512|24lc1025|m24m01>", Class::Cached, "setup", "Model", setModel<MODELS>)
        .example("model 24c256"),
    Row("model", "<zd24c32a|zd24c128a|zd24c256a|zd24c512a|zd24c1ma|m24m01d>", Class::Cached, "setup", "Model with Identification Page", setModel<PAGE_MODELS>)
        .example("model zd24c32a"),
    Row("layout", "<size:128..524288> <page:1..256> <ptr:1..2> <bits:0..3> <shift:0..2> <ms:1..1000>", Class::Cached, "setup", "Own model", setLayout)
        .example("layout 32768 64 2 0 0 5"),
    Row("addr", "", Class::Cached, "setup", "Address for the next init", showAddress),
    Row("addr", "<0x50..0x57>", Class::Cached, "setup", "Address A2 to A0, bank bits must be 0", setNumber<uint8_t, &ee::Config::i2cAddress>).example("addr 0x51"),
    Row("timeout", "<ms:1..1000>", Class::Cached, "setup", "Limit of one transfer", setNumber<uint32_t, &ee::Config::i2cTimeoutMs>).example("timeout 50"),
    Row("limits", "<tx:2..130> <rx:1..128>", Class::Cached, "setup", "Longest transfer, tx with the pointer bytes", setLimits).example("limits 34 32"),
    Row("writecycle", "<ms:0..1000>", Class::Cached, "setup", "Longer write cycle, 0 is that of the model", setNumber<uint32_t, &ee::Config::writeCycleMs>).example("writecycle 10"),
    Row("offline", "<0..255>", Class::Cached, "setup", "Errors in a row that count as OFFLINE, 0 none", setNumber<uint8_t, &ee::Config::offlineThreshold>).example("offline 3"),
    Row("ackpoll", "<on|off>", Class::Cached, "setup", "Ask the memory for the end of its write cycle", setAckPolling).example("ackpoll off"),
    Row("clockstep", "<ms:1..1000>", Class::Cached, "setup", "Step of the clock that the driver allows for", setNumber<uint32_t, &ee::Config::clockStepMs>).example("clockstep 10"),
    Row("pointer", "<on|off>", Class::Cached, "setup", "Allow reads at the pointer of the chip", setPointerReads).example("pointer on"),

    Row("scan", "", Class::Read, "bus", "Look for all devices, 0x08 to 0x77", scan),
    Row("probe", "<addr:0x00..0x7f>", Class::Read, "bus", "Does this address answer?", probeAt).example("probe 0x58"),
    Row("raw read", "<addr:0x50..0x5f> <pointer:0..0xffff> <size:1..128>", Class::Read, "bus", "One transfer past the driver", rawRead).example("raw read 0x50 0 16"),
    Row("raw current", "<addr:0x50..0x5f> <size:1..128>", Class::Read, "bus", "One read without a pointer", rawCurrent).example("raw current 0x50 1"),
    Row("raw write", "<addr:0x50..0x57> <pointer:0..0xffff>" BYTES, Class::Stored, "bus", "One transfer", rawWrite).change(MEMORY_CHANGES).example("raw write 0x50 0 0102 confirm"),
    Row("busreset", "", Class::Bus, "bus", "Free a stuck bus and start its driver again", busReset).change("all devices on the bus see Start and Stop"),
    Row("stats", "", Class::Cached, "bus", "Transfers since the start or since stats reset", stats),
    Row("stats reset", "", Class::Cached, "bus", "Counters of the transfers to zero", clearStats),
    Row("wp", "", Class::Cached, "bus", "Level of the write protect pin", showProtect),
    Row("wp", "on", Class::Setting, "bus", "Protect the memory", setProtect<true>).off(),
    Row("wp", "off", Class::Setting, "bus", "Allow writes", setProtect<false>),

    Row("read", ADDRESS " <size:1..524288>", Class::Read, "memory", "Bytes, 32 in a row", read<Area::Memory>).example("read 0 64"),
    Row("read once", ADDRESS " <size:1..128>", Class::Read, "memory", "Bytes with one transfer", readOnce<blockingOnce, 1>).example("read once 0 16"),
    Row("sync read", ADDRESS " <size:1..128>", Class::Read, "memory", "Read of the driver without waiting", readOnce<syncRead, 1>).example("sync read 0 16"),
    Row("sync once", ADDRESS " <size:1..128>", Class::Read, "memory", "The same with one transfer", readOnce<syncOnce, 1>).example("sync once 0 16"),
    Row("sync byte", ADDRESS, Class::Read, "memory", "The same for one byte", syncByte).example("sync byte 0"),
    Row("sync current", "<size:1..128>", Class::Read, "memory", "The same at the pointer of the chip", readOnce<syncCurrent, 0, true>).example("sync current 1"),
    Row("current", "<size:1..128>", Class::Read, "memory", "Bytes at the pointer of the chip", readOnce<blockingCurrent, 0, true>).example("current 1"),
    Row("text", ADDRESS " <size:1..524288>", Class::Read, "memory", "Bytes as text, 32 in a row", read<Area::Memory, true>).example("text 32 64"),
    Row("crc", ADDRESS " <size:1..524288>", Class::Read, "memory", "CRC-32 of the bytes", crc).example("crc 0 128"),
    Row("verify", ADDRESS BYTES, Class::Read, "memory", "Compare bytes", verify<false>).example("verify 0 0102"),
    Row("verify once", ADDRESS BYTES, Class::Read, "memory", "Compare bytes with one transfer", verify<true>).example("verify once 0 0102"),
    Row("get", "<" INTEGER_TYPES "|f32|f64> " ADDRESS, Class::Read, "memory", "Typed value", getNumber).example("get u16 0"),
    Row("put", "<" INTEGER_TYPES "> " ADDRESS " <value:text 24>", Class::Stored, "memory", "Typed integer", putNumber).change(MEMORY_CHANGES).example("put u16 0 1234 confirm"),
    Row("put", "<f32|f64> " ADDRESS " <value:float>", Class::Stored, "memory", "Typed float, read back", putFloat).change(MEMORY_CHANGES).example("put f32 0 1.5 confirm"),
    Row("write", ADDRESS BYTES, Class::Stored, "memory", "Write bytes, nothing is read back", write<How::Plain>).change(MEMORY_CHANGES).example("write 0 0102 confirm"),
    Row("write once", ADDRESS BYTES, Class::Stored, "memory", "Write bytes with one transfer", write<How::Once>).change(MEMORY_CHANGES).example("write once 0 0102 confirm"),
    Row("wverify", ADDRESS BYTES, Class::Stored, "memory", "Write bytes and read them back", write<How::Verify>).change(MEMORY_CHANGES).example("wverify 0 0102 confirm"),
    Row("update", ADDRESS BYTES, Class::Stored, "memory", "Write only pages that differ", write<How::Update>).change(MEMORY_CHANGES).example("update 0 0304 confirm"),
    Row("uverify", ADDRESS BYTES, Class::Stored, "memory", "The same, then read back", write<How::UpdateVerify>).change(MEMORY_CHANGES).example("uverify 0 0304 confirm"),
    Row("fill", ADDRESS " <value:0..255> <size:1..524288>", Class::Stored, "memory", "Write one value", fill<false>).change(MEMORY_CHANGES).example("fill 0 0xff 16 confirm"),
    Row("fillverify", ADDRESS " <value:0..255> <size:1..524288>", Class::Stored, "memory", "And read it back", fill<true>).change(MEMORY_CHANGES).example("fillverify 0 0xff 16 confirm"),
    Row("where", ADDRESS, Class::Cached, "memory", "Page of the address, bytes to its end and to the end of the bank", where).example("where 10"),

    Row("page read", "<offset:0..255> <size:1..256>", Class::Read, "page", "Bytes of the Identification Page", read<Area::Page>).example("page read 0 16"),
    Row("page write", "<offset:0..255>" BYTES, Class::Stored, "page", "Write it, nothing is read back", write<How::Plain, Area::Page>).change(PAGE_CHANGES).example("page write 0 0102 confirm"),
    Row("page wverify", "<offset:0..255>" BYTES, Class::Stored, "page", "Write it and read it back", write<How::Verify, Area::Page>).change(PAGE_CHANGES).example("page wverify 0 0102 confirm"),
    Row("page state", "", Class::Read, "page", "Lock state of the Identification Page", pageState),
    Row("uid", "", Class::Read, "page", "Unique ID from the factory", uniqueId),

    Row("job read", ADDRESS " <size:1..256>", Class::Read, "job", "Read", jobRead).example("job read 0 16"),
    Row("job current", "<size:1..256>", Class::Read, "job", "Read at the pointer of the chip", jobCurrent).example("job current 1"),
    Row("job verify", ADDRESS BYTES, Class::Read, "job", "Compare", jobVerify).example("job verify 0 0102"),
    Row("job write", "<plain|verify> " ADDRESS BYTES, Class::Stored, "job", "Write", jobWrite).change(MEMORY_CHANGES).example("job write verify 0 0102 confirm"),
    Row("job fill", "<plain|verify> " ADDRESS " <value:0..255> <size:1..524288>", Class::Stored, "job", "Fill", jobFill).change(MEMORY_CHANGES).example("job fill plain 0 0xff 16 confirm"),
    Row("job update", "<plain|verify> " ADDRESS BYTES, Class::Stored, "job", "Write what differs", jobUpdate).change(MEMORY_CHANGES).example("job update verify 0 0304 confirm"),
    Row("job pageread", "<offset:0..255> <size:1..256>", Class::Read, "job", "Read the Identification Page", jobPageRead).example("job pageread 0 16"),
    Row("job pagewrite", "<plain|verify> <offset:0..255>" BYTES, Class::Stored, "job", "Write that page", jobPageWrite).change(PAGE_CHANGES).example("job pagewrite verify 0 0102 confirm"),
    Row("job uid", "", Class::Read, "job", "Read the unique ID", jobUid),
    Row("job state", "", Class::Read, "job", "Read the lock state", jobState),
    Row("job step", "<transfers:1..1000>", Class::Setting, "job", "Move the waiting job on by at most so many transfers", jobStep).step(HAND).example("job step 1"),
    Row("job go", "", Class::Setting, "job", "Let the waiting job run to its end", jobGo).step(HAND),
    Row("job end", "<cancel|timeout>", Class::Setting, "job", "End its transfer with this answer of the driver", jobEnd).step(HAND).example("job end cancel"),
    Row("job limit", "<ms:0..2147483647>", Class::Cached, "job", "Limit of the driver for the next jobs, 0 is none", jobLimit).example("job limit 1000"),

    Row("selftest", "", Class::Read, "test", "Read everything twice and compare, writes nothing", selftest),
    Row("stress", "<1..100000>", Class::Read, "test", "Repeat reads of 32 bytes, one row for 100", stress).example("stress 10"),
    Row("test write", ADDRESS " <size:1..256> <rounds:1..100>", Class::Stored, "test", "Write noise, put old bytes back", testWrite<Area::Memory>)
        .change("bytes of the memory are written twice and more, then put back").example("test write 0 16 2 confirm"),
    Row("test page", "<offset:0..255> <size:1..256> <rounds:1..100>", Class::Stored, "test", "The same in that page", testWrite<Area::Page>)
        .change("bytes of the Identification Page are written twice and more, then put back").example("test page 0 16 2 confirm"),
    Row("restore", "", Class::Stored, "test", "Put back what a test could not", restore).change("the bytes of before the last test are written"),
};
static_assert(firstBadRow(TABLE) == -1);

// ---------------------------------------------------------------- start
constexpr std::string_view GIT_STATUS = EEPROM24CXX_GIT_STATUS;
constexpr Identity ME = {"EEPROM24Cxx", EEPROM24CXX_VERSION_STRING, EEPROM24CXX_GIT_COMMIT_FULL,
                         GIT_STATUS == "clean" ? "yes" : GIT_STATUS == "dirty" ? "no" : "unknown", "24Cxx", "none"};
std::optional<Console> console;

Result startMemory(Call& c) {
  const Board& b = app->board;
  if (b.busError) return {"BUS_NOT_STARTED", -1, b.busError, "look at the pins in BoardConfig.h"};
  const Result bus = freeBus(), memory = init(c);  // also if a line stays low, so that the settings are bound
  if (!bus.ok()) return bus;
  if (b.protect && !b.protect->isProtected()) return {"WP_PIN", -1, 0, "the write protect pin is not high"};
  return memory;
}

}  // namespace

void startConsole(const Board& given) {
  console.emplace(given.port, ME, TABLE);
  app.emplace(given);
  app->bus.report = [](Effect effect) { console->effect(effect); };
  app->bus.attach(app->next);
  app->next.nowMs = [](void*) { return now(); };
  app->next.i2cTimeoutMs = board::I2C_TIMEOUT_MS;
  app->next.maxTxBytes = ee::MAX_TRANSPORT_TX_BYTES;
  app->next.supportsCurrentAddressRead = true;
  console->effect(Effect::None);  // from now on only the bus says what was changed
  console->start(startMemory);
}
void pollConsole() {
  driver().tick(now());
  console->poll();
}
const Row* consoleTable(size_t& rows) {
  rows = std::size(TABLE);
  return TABLE;
}

}  // namespace example
