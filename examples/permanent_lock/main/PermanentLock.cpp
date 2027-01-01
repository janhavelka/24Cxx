#include "PermanentLock.h"

#include <EEPROM24Cxx/BlockingMemory.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <optional>

#include "MemoryBus.h"

using namespace testkit;
namespace ee = ::EEPROM24Cxx;  // the driver class has the name of its namespace
using ee::Err;
using ee::Status;
using ee::WriteCommit;
using example::answer;

namespace permanent {
namespace {

// Both together are the smallest page. The rest of a larger one is not used.
constexpr size_t SERIAL_BYTES = 8;    // a serial number, if the part has no unique ID
constexpr size_t PATTERN_BYTES = 24;  // the test pattern behind it
constexpr size_t PAGE_BYTES = SERIAL_BYTES + PATTERN_BYTES;
constexpr int ROUNDS = 3;
constexpr uint32_t LIMIT_MS = 5000;  // of one call of the driver, which has a few transfers and one write cycle

void waitMs(uint32_t ms, void*);

struct App {
  explicit App(const Board& given) : board(given), bus(given.bus) {}
  const Board board;
  example::MemoryBus bus;
  ee::EEPROM24Cxx driver;
  ee::BlockingMemory memory{driver, waitMs};
  ee::Config config;
  bool isWritten = false;  // the pattern, since the start, and read back
};
std::optional<App> app;
extern std::optional<Console> console;

void waitMs(uint32_t ms, void*) { console->wait(ms, 2 * LIMIT_MS); }
uint32_t now() { return app->board.port.now(); }
void waitCycle() {
  for (const uint32_t start = now(); now() - start <= ee::geometryFor(app->board.model).writeCycleMs;) waitMs(1, nullptr);
}
Status readPage(size_t offset, uint8_t* data, size_t size) { return app->memory.readIdentificationPage(static_cast<uint32_t>(offset), data, size, LIMIT_MS); }
template <size_t N>
bool isSame(const uint8_t (&a)[N], const uint8_t (&b)[N]) { return std::equal(a, a + N, b); }

// ---------------------------------------------------------------- serial number
bool isSerial(const uint8_t (&bytes)[SERIAL_BYTES]) {
  const auto isAll = [&bytes](uint8_t value) { return std::count(bytes, bytes + SERIAL_BYTES, value) == static_cast<long>(SERIAL_BYTES); };
  return !isAll(0xFF) && !isAll(0);
}
Result readSerial(uint8_t (&bytes)[SERIAL_BYTES]) {
  return answer(app->driver.identificationPage().uniqueIdBytes ? app->memory.readUniqueId(bytes, LIMIT_MS) : readPage(0, bytes, SERIAL_BYTES));
}
Result probe(Call& c) {
  uint8_t serial[SERIAL_BYTES];
  const Result r = readSerial(serial);
  c.hexValue("addr", app->config.i2cAddress, 2);
  c.value("model", app->driver.variantName());
  if (!r.ok()) c.notRead("serial", r);
  else if (isSerial(serial)) c.bytes("serial", serial, SERIAL_BYTES);
  else c.value("serial", "none");
  return r;
}
/// A part without a unique ID gets a random number, so that nobody can lock the wrong chip.
Result mark(Call& c) {
  c.effect(Effect::None);
  if (app->driver.identificationPage().uniqueIdBytes) return answer(Status::Error(Err::UNSUPPORTED, "This part has a unique ID, see probe"));
  uint8_t serial[SERIAL_BYTES];
  const Result r = readSerial(serial);
  if (!r.ok()) return r;
  if (std::count(serial, serial + SERIAL_BYTES, 0xFF) != static_cast<long>(SERIAL_BYTES)) {
    return {"PAGE_IN_USE", -1, 0, "bytes 0 to 7 are not FF, \"page write\" of the normal console can clear them"};
  }
  do {
    for (uint8_t& byte : serial) byte = static_cast<uint8_t>(app->board.port.random());
  } while (!isSerial(serial));
  const Status s = app->memory.writeVerifyIdentificationPage(0, serial, SERIAL_BYTES, LIMIT_MS);
  c.effect(s.ok() ? Effect::Changed : Effect::Unknown);
  c.verified(s.ok());
  if (s.ok()) c.bytes("serial", serial, SERIAL_BYTES);
  return answer(s);
}

// ---------------------------------------------------------------- lock state
enum class Took : uint8_t { No, Yes, Unclear };

/// A write of the byte that is there already, but a repeated Start and a read follow it instead of a Stop. The write cycle
/// starts at the Stop behind the data, so there is none, and a chip that began one would write the same byte.
Took offer(uint8_t device, uint8_t present) {
  const uint8_t tx[] = {0, 0, present};
  uint8_t next = 0;
  const I2cResult r = app->bus.transfer(device, tx, sizeof(tx), &next, 1, app->config.i2cTimeoutMs);
  return r.ok() ? Took::Yes : r.maybeNack ? Took::No : Took::Unclear;
}
/// The driver has this way for a part whose data sheet describes it.
Took offerToPage(uint8_t present) {
  if (!app->driver.identificationPage().lockStatusReadable) return offer(static_cast<uint8_t>(ee::cmd::IDENTIFICATION_ADDRESS | (app->config.i2cAddress & 7)), present);
  ee::IdentificationLock lock = ee::IdentificationLock::UNKNOWN;
  const Status s = app->memory.readIdentificationLock(lock, LIMIT_MS);
  return s.ok() ? lock == ee::IdentificationLock::UNLOCKED ? Took::Yes : Took::No : s.is(Err::I2C_ERROR) ? Took::No : Took::Unclear;
}

struct View {
  Result error;
  int open = 0, refused = 0, control = 0;  // of ROUNDS
  /// The ESP32 cannot tell which byte was refused. The memory takes a byte directly before the page refuses one, so the bus,
  /// the pointer and the write protect pin are not the reason.
  bool isLocked() const { return refused == ROUNDS && control == ROUNDS; }
  bool isOpen() const { return open == ROUNDS; }
  const char* name() const { return isLocked() ? "yes" : isOpen() ? "no" : "unknown"; }
};
/// Writes nothing.
View look() {
  View view;
  uint8_t first[PAGE_BYTES + 1], found[PAGE_BYTES + 1];  // the last one is byte 0 of the memory
  for (int round = 0;; ++round) {
    view.error = answer(readPage(0, found, PAGE_BYTES));
    if (view.error.ok()) view.error = answer(app->memory.read(0, found + PAGE_BYTES, 1, LIMIT_MS));
    if (round == 0) std::copy(std::begin(found), std::end(found), first);
    if (view.error.ok() && !isSame(first, found)) view.error = {"DIFFERENT", -1, 0, "two reads gave other bytes"};
    if (!view.error.ok()) view.open = view.refused = view.control = 0;
    if (!view.error.ok() || round == ROUNDS) return view;
    const Took control = offer(app->config.i2cAddress, found[PAGE_BYTES]);
    const Took page = offerToPage(found[0]);
    if (page != Took::Yes) waitCycle();  // if the chip writes now in spite of its data sheet, the next read has to wait
    view.control += control == Took::Yes;
    view.open += page == Took::Yes;
    view.refused += page == Took::No;
  }
}
Result state(Call& c) {
  const View view = look();
  c.value("locked", view.name());
  c.value("page_open", view.open);
  c.value("page_refused", view.refused);
  c.value("memory_open", view.control);
  return view.error;
}

// ---------------------------------------------------------------- content and lock
Result content(Call& c) {
  uint8_t data[PATTERN_BYTES];
  const Result r = answer(readPage(SERIAL_BYTES, data, PATTERN_BYTES));
  r.ok() ? c.bytes("data", data, PATTERN_BYTES) : c.notRead("data", r);
  return r;
}
Result write(Call& c) {
  c.effect(Effect::None);
  uint8_t data[PATTERN_BYTES], before[PATTERN_BYTES], after[PATTERN_BYTES];
  c.hex(0, data, PATTERN_BYTES);
  const Result r = answer(readPage(SERIAL_BYTES, before, PATTERN_BYTES));
  if (!r.ok()) return r;
  const Status s = app->memory.writeVerifyIdentificationPage(SERIAL_BYTES, data, PATTERN_BYTES, LIMIT_MS);
  app->isWritten = s.ok();
  c.verified(s.ok());
  // An error alone does not say what the page has now. Only the old bytes do, if the new ones would be others.
  const bool isRefused = !s.ok() && readPage(SERIAL_BYTES, after, PATTERN_BYTES).ok() && isSame(before, after) && !isSame(before, data);
  c.effect(s.ok() ? Effect::Changed : isRefused ? Effect::None : Effect::Unknown);
  return answer(s);
}
/// Sent once. Whatever comes back, afterwards there are only reads.
Result lock(Call& c) {
  c.effect(Effect::None);
  uint8_t wanted[SERIAL_BYTES], serial[SERIAL_BYTES];
  c.hex(0, wanted, SERIAL_BYTES);
  const Result r = readSerial(serial);
  if (!r.ok()) return r;
  if (!isSerial(serial) || !isSame(wanted, serial)) return {"OTHER_CHIP", -1, 0, "this is not the serial number that probe shows"};
  if (!app->isWritten) return {"NOT_WRITTEN", -1, 0, "write the page first, its bytes stay for ever"};
  const View before = look();
  if (!before.error.ok()) return before.error;
  if (!before.isOpen() || before.control != ROUNDS) return {"NOT_OPEN", -1, 0, "state must show locked=no, page_open=3 and memory_open=3"};

  app->isWritten = false;
  const Status s = app->memory.lockIdentificationPagePermanently(ee::PermanentLock::LOCK_IDENTIFICATION_PAGE_FOREVER, LIMIT_MS);
  const ee::TransferResult t = app->memory.lastResult();
  const WriteCommit sent = t.writeCommit;  // NOT_APPLICABLE: still the read before, so the driver refused the call
  if (sent == WriteCommit::NOT_APPLICABLE || sent == WriteCommit::NOT_COMMITTED) return answer(s);
  c.effect(sent == WriteCommit::INDETERMINATE ? Effect::Unknown : Effect::Changed);
  const View after = look();
  c.verified(after.isLocked());
  c.atEnd("locked", after.name());
  if (sent == WriteCommit::INDETERMINATE) return answer(t.writeStatus);
  if (after.isLocked()) return {};
  return after.isOpen() ? Result{"NOT_LOCKED", -1, 0, "the chip took the command, but the page is still open"} : Result{"NOT_PROVEN", -1, 0, "the chip took the command, but nobody knows its state"};
}
Result status(Call& c) {
  const ee::SettingsSnapshot s = app->driver.settingsSnapshot();
  c.value("state", ee::driverStateName(s.state));
  c.value("last_error", ee::errorName(s.lastError.code));
  c.value("page_written", app->isWritten ? "yes" : "no");
  return {};
}

constexpr Row TABLE[] = {
    HELP.example("help page"), VERSION, STATUS(status), RESULT, CANCEL,
    Row("probe", "", Class::Read, "page", "Model and serial number of the memory", probe),
    Row("state", "", Class::Read, "page", "Is the page locked? Writes nothing", state),
    Row("content", "", Class::Read, "page", "Bytes 8 to 31 of the page", content),
    Row("mark", "", Class::Stored, "page", "Random serial number into bytes 0 to 7", mark).change("bytes 0 to 7 of the Identification Page are written"),
    Row("write", "<data:hex 24..24>", Class::Stored, "page", "Write bytes 8 to 31 and read them back", write)
        .change("bytes 8 to 31 of the Identification Page are written").example("write 000102030405060708090a0b0c0d0e0f1011121314151617 confirm"),
    Row("lock", "<serial:hex 8..8>", Class::Permanent, "page", "Lock the page FOR EVER", lock)
        .change("the Identification Page can NEVER be written again").example("lock 0011223344556677 confirm"),
};
static_assert(firstBadRow(TABLE) == -1);

// ---------------------------------------------------------------- start
constexpr std::string_view GIT_STATUS = EEPROM24CXX_GIT_STATUS;
constexpr Identity ME = {"EEPROM24Cxx", EEPROM24CXX_VERSION_STRING, EEPROM24CXX_GIT_COMMIT,
                         GIT_STATUS == "clean" ? "yes" : GIT_STATUS == "dirty" ? "no" : "unknown", "24Cxx", "none"};
std::optional<Console> console;

Result startMemory(Call& c) {
  c.line("THIS PROGRAM CAN CHANGE A CHIP FOR EVER: \"lock\" makes the Identification Page read-only.");
  if (app->board.busError) return {"BUS_NOT_STARTED", -1, app->board.busError, "look at the pins in BoardConfig.h"};
  const I2cReset r = app->board.bus.reset();
  const Status bound = app->memory.bind(app->config);
  waitCycle();  // the Stop of the reset can start a write that was cut off
  if (!r.ok()) return answer(Status::Error(Err::I2C_BUS, "SDA or SCL stays low, or the I2C driver did not start", r.driver));
  return bound.ok() ? probe(c) : answer(bound);
}

}  // namespace

void startConsole(const Board& given) {
  console.emplace(given.port, ME, TABLE);
  app.emplace(given);
  app->bus.attach(app->config);
  app->config.nowMs = [](void*) { return now(); };
  app->config.variant = given.model;
  app->config.i2cAddress = given.address;
  console->start(startMemory);
}
void pollConsole() {
  app->driver.tick(now());
  console->poll();
}

}  // namespace permanent
