// The console that locks the Identification Page for ever, on the PC. Each transfer of each row fails once, before and after
// the memory took it, or the power goes, or the user stops. The answer may be "unknown" then, but never wrong.
#include "../support/ConsoleRig.h"
#include "PermanentLock.h"

using Fault = MemoryModel::Fault;
using Part = EEPROM24Cxx::DeviceVariant;

namespace {

int failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("[FAIL] %s line %d: %s\n", __func__, __LINE__, #x); ++failures; return; } } while (false)
#define CHECK_AT(x, where) do { if (!(x)) { std::printf("[FAIL] %s line %d: %s, %s\n", __func__, __LINE__, #x, std::string(where).c_str()); ++failures; return; } } while (false)

constexpr Part PARTS[] = {Part::ZETTA_ZD24C32A, Part::ZETTA_ZD24C128A, Part::ZETTA_ZD24C256A, Part::ZETTA_ZD24C512A, Part::ZETTA_ZD24C1MA, Part::ST_M24M01_D};
const std::string SERIAL = "0102030405060708", PATTERN = "000102030405060708090a0b0c0d0e0f1011121314151617";

struct Rig : ConsoleRig {
  explicit Rig(Part part = Part::ZETTA_ZD24C128A) : ConsoleRig(part, permanent::pollConsole) {
    if (part != Part::ZETTA_ZD24C32A) {
      for (uint8_t i = 0; i < 8 && i < chip.page.size(); ++i) chip.page[i] = static_cast<uint8_t>(i + 1);
    }
    start(part);
  }
  void start(Part part) {
    permanent::startConsole({port, chip, 0, part, chip.device});
    rest();
    chip.transfers = 0;
  }
  /// Rows have at most one record here, so its keys go to the ones of the end.
  Answer ask(const std::string& command) {
    Answer answer = ConsoleRig::ask(command);
    const Keys row = answer.rows.row(0);
    answer.done.insert(row.begin(), row.end());
    return answer;
  }
  Answer write() { return ask("write " + PATTERN + " confirm"); }
  Answer lock() { return ask("lock " + ask("probe").at("serial") + " confirm"); }
  bool hasPattern() const {
    for (uint8_t i = 0; i < 24; ++i) {
      if (chip.page[8u + i] != i) return false;
    }
    return true;
  }
};

/// Each part that has such a page
void good_lock() {
  for (const Part part : PARTS) {
    const std::string name = EEPROM24Cxx::variantName(part);
    Rig rig(part);
    const std::vector<uint8_t> memory = rig.chip.memory;
    CHECK_AT(rig.ask("probe").at("serial") == (part == Part::ZETTA_ZD24C32A ? "c0c1c2c3c4c5c6c7" : SERIAL), name);
    CHECK_AT(rig.ask("state").at("locked") == "no" && rig.write().is("OK", "changed") && rig.ask("content").at("data") == PATTERN, name);
    const unsigned writes = rig.chip.writes;
    const Answer lock = rig.lock();
    CHECK_AT(lock.is("OK", "changed") && lock.at("verified") == "yes" && lock.at("locked") == "yes", name);
    CHECK_AT(rig.chip.isLocked && rig.chip.lockCommands == 1 && rig.chip.writes == writes + 1, name);
    CHECK_AT(rig.lock().is("NOT_WRITTEN") && rig.chip.lockCommands == 1, name);

    rig.chip.restart();
    rig.start(part);
    const Answer state = rig.ask("state"), other = rig.ask("write " + std::string(48, 'a') + " confirm");
    CHECK_AT(state.is("OK") && state.at("locked") == "yes" && state.at("page_refused") == "3" && state.at("memory_open") == "3", name);
    CHECK_AT(other.is("I2C_ERROR") && rig.ask("content").at("data") == PATTERN && rig.ask("probe").is("OK") && rig.chip.memory == memory, name);
  }
}

void state_writes_nothing() {
  for (const Part part : PARTS) {
    for (const bool isLocked : {false, true}) {
      Rig rig(part);
      rig.chip.isLocked = isLocked;
      const auto page = rig.chip.page, memory = rig.chip.memory;
      CHECK(rig.ask("state").is("OK") && rig.ask("content").is("OK") && rig.ask("probe").is("OK"));
      CHECK(rig.chip.writes == 0 && rig.chip.page == page && rig.chip.memory == memory);
    }
  }
}

/// A lock that cannot be undone needs the right chip, its last content and a page that is open for sure.
void lock_is_refused() {
  const auto refuses = [](Rig& rig, const std::string& serial, const char* code) { return rig.ask("lock " + serial + " confirm").is(code) && rig.chip.lockCommands == 0; };
  Rig rig;
  CHECK(refuses(rig, SERIAL, "NOT_WRITTEN"));
  CHECK(rig.write().is("OK", "changed") && refuses(rig, "0102030405060709", "OTHER_CHIP"));
  CHECK(rig.ask("lock " + SERIAL).at("code") == "CONFIRM_MISSING" && rig.chip.lockCommands == 0);
  rig.start(Part::ZETTA_ZD24C128A);
  CHECK(refuses(rig, SERIAL, "NOT_WRITTEN"));
  CHECK(rig.write().is("OK", "changed"));
  rig.chip.isProtected = true;
  CHECK(refuses(rig, SERIAL, "NOT_OPEN"));
  CHECK(rig.ask("write " + std::string(48, 'a') + " confirm").is("VERIFY_MISMATCH") && refuses(rig, SERIAL, "NOT_WRITTEN"));

  for (const char* serial : {"0000000000000000", "ffffffffffffffff"}) {
    Rig blank;
    std::fill_n(blank.chip.page.begin(), 8, static_cast<uint8_t>(serial[0] == 'f' ? 0xFF : 0));
    CHECK(blank.ask("probe").at("serial") == "none" && blank.write().is("OK", "changed") && refuses(blank, serial, "OTHER_CHIP"));
  }
}

/// One good answer is no proof, and one bad answer neither.
void three_rounds() {
  for (const Part part : PARTS) {
    for (const unsigned refusals : {1u, 2u}) {
      Rig rig(part);
      rig.chip.refusals = refusals;
      const Answer state = rig.ask("state");
      CHECK(state.is("OK") && state.at("locked") == "unknown" && state.at("page_refused") == std::to_string(refusals));
    }
    Rig rig(part);
    unsigned reads = 0;
    rig.chip.onRead = [&reads](uint8_t* data, size_t size) { data[0] ^= size > 1 && ++reads == 2; };
    const Answer state = rig.ask("state");
    CHECK(state.is("DIFFERENT") && state.at("locked") == "unknown");
  }
}

/// The error of the bus alone says nothing. What the page shows afterwards does.
void lost_answers() {
  for (const auto& [part, fault] : {std::pair{Part::ZETTA_ZD24C128A, Fault::Before}, {Part::ZETTA_ZD24C128A, Fault::After}, {Part::ST_M24M01_D, Fault::Before}, {Part::ST_M24M01_D, Fault::After}}) {
    Rig rig(part);
    CHECK(rig.write().is("OK", "changed"));
    rig.chip.faultAtWrite = 2;
    rig.chip.fault = fault;
    CHECK(rig.write().is("I2C_ERROR", "unknown"));  // the same bytes again, so the page cannot tell
    CHECK(rig.lock().is("NOT_WRITTEN") && rig.write().is("OK", "changed"));
    rig.chip.faultAtWrite = 4;
    const Answer lock = rig.lock();
    CHECK(lock.is("I2C_ERROR", "unknown") && lock.at("locked") == (fault == Fault::After ? "yes" : "no") && rig.chip.lockCommands <= 1);
  }
}

/// What could make the proof wrong: a chip that ignores the lock, one that writes without a Stop, and the write protect pin
void other_chips() {
  for (const Part part : PARTS) {
    Rig dead(part);
    dead.chip.hasDeadLock = true;
    CHECK(dead.write().is("OK", "changed"));
    const Answer lock = dead.lock();
    CHECK(lock.is("NOT_LOCKED", "changed") && lock.at("verified") == "no" && lock.at("locked") == "no" && dead.chip.lockCommands == 1);

    for (const bool isLocked : {false, true}) {
      Rig wired(part);
      wired.chip.isProtected = true;
      wired.chip.isLocked = isLocked;
      CHECK(wired.ask("state").at("locked") == "unknown");

      Rig early(part);
      early.chip.writesAtRestart = true;
      early.chip.isLocked = isLocked;
      const auto page = early.chip.page, memory = early.chip.memory;
      const Answer state = early.ask("state");
      CHECK(state.is("OK") && state.at("locked") == "unknown" && state.at("memory_open") == "0");
      CHECK(early.chip.page == page && early.chip.memory == memory);  // the same bytes again
      if (isLocked) continue;
      CHECK(early.write().is("OK", "changed") && early.lock().is("NOT_OPEN") && early.chip.lockCommands == 0);
    }
  }
}

void serial_number() {
  Rig own(Part::ZETTA_ZD24C32A);
  CHECK(own.ask("mark confirm").is("UNSUPPORTED") && own.chip.writes == 0);
  Rig rig;
  CHECK(rig.ask("mark confirm").is("PAGE_IN_USE") && rig.chip.writes == 0);
  std::fill_n(rig.chip.page.begin(), 8, uint8_t{0xFF});
  const Answer mark = rig.ask("mark confirm");
  CHECK(mark.is("OK", "changed") && mark.at("serial") == "aeaeaeaeaeaeaeae" && rig.ask("probe").at("serial") == mark.at("serial"));
  CHECK(rig.ask("mark confirm").is("PAGE_IN_USE") && rig.chip.writes == 1);
}

void start_text() {
  Rig rig;
  CHECK(rig.port.out.find("CHANGE A CHIP FOR EVER") != std::string::npos && rig.port.out.find("serial: " + SERIAL) != std::string::npos);
  CHECK(rig.type("lock " + SERIAL + "\n").find("NEVER") != std::string::npos);
  Rig other(Part::ZETTA_ZD24C02B);
  CHECK(other.port.out.find("no Identification Page") != std::string::npos);
  CHECK(!other.ask("state").is("OK") && !other.write().is("OK") && !other.ask("lock " + SERIAL + " confirm").is("OK") && other.chip.lockCommands == 0);
}

// ---------------------------------------------------------------- each transfer
enum class Trouble : uint8_t { Before, After, TwoBefore, Gone, Power, Cancel };
/// What the answer says must be true, however little it says.
bool isTrue(const Answer& a, const Rig& rig, const std::vector<uint8_t>& page, bool wasLocked) {
  const MemoryModel& chip = rig.chip;
  const std::string locked = a.at("locked"), command = a.at("cmd");
  if ((locked == "yes" && !chip.isLocked) || (locked == "no" && chip.isLocked)) return false;
  if (a.at("effect") == "none" && (chip.page != page || chip.isLocked != wasLocked)) return false;
  if (a.at("code") != "OK") return true;
  return command == "lock" ? chip.isLocked : command != "write" || rig.hasPattern();
}
void each_transfer() {
  unsigned tried = 0, unknown = 0;
  for (const Part part : {Part::ZETTA_ZD24C32A, Part::ZETTA_ZD24C128A, Part::ST_M24M01_D}) {
    for (const std::string command : {"state", "probe", "content", "write", "mark", "lock"}) {
      for (const bool isLocked : {false, true}) {
        if (isLocked && command == "lock") continue;
        for (const Trouble trouble : {Trouble::Before, Trouble::After, Trouble::TwoBefore, Trouble::Gone, Trouble::Power, Trouble::Cancel}) {
          for (unsigned at = 1;; ++at) {
            Rig rig(part);
            if (command == "mark") std::fill_n(rig.chip.page.begin(), 8, uint8_t{0xFF});
            const std::string serial = rig.ask("probe").at("serial");
            if (command == "lock") CHECK(rig.write().is("OK", "changed"));
            rig.chip.isLocked = isLocked;
            const std::vector<uint8_t> page = rig.chip.page;
            rig.chip.transfers = 0;
            rig.chip.fault = trouble == Trouble::After ? Fault::After : Fault::Before;
            rig.chip.faults = trouble == Trouble::TwoBefore ? 2 : 1;
            if (trouble <= Trouble::TwoBefore) rig.chip.faultAt = at;
            unsigned sentAt = 0;  // the transfer with the lock command
            rig.chip.onTransfer = [&](unsigned number) {
              if (rig.chip.lockCommands && !sentAt) sentAt = number - 1;
              if (number != at) return;
              if (trouble == Trouble::Gone) rig.chip.isGone = true;
              if (trouble == Trouble::Power) rig.chip.restart();
              if (trouble == Trouble::Cancel) rig.port.in += "cancel\n";
            };
            const Answer a = rig.ask(command + (command == "write" ? " " + PATTERN + " confirm" : command == "mark" ? " confirm" : command == "lock" ? " " + serial + " confirm" : ""));
            if (rig.chip.transfers < at) break;  // all of them had their trouble
            ++tried;
            unknown += a.at("locked") == "unknown" || a.at("effect") == "unknown";
            const std::string where = command + " trouble " + std::to_string(static_cast<int>(trouble)) + " at " + std::to_string(at) + (isLocked ? " locked" : "") + ": " + a.at("code") + " " + a.at("effect") + " " + a.at("locked");
            CHECK_AT(!a.at("code").empty() && isTrue(a, rig, page, isLocked) && rig.chip.lockCommands <= 1, where);
            CHECK_AT(!sentAt || at >= sentAt || trouble == Trouble::Power || trouble == Trouble::Cancel, where + ", sent after a fault");
            rig.chip.faultAt = 0;
            rig.chip.onTransfer = nullptr;
            rig.chip.isGone = false;
            rig.chip.us += 100000;
            CHECK_AT(rig.ask("state").at("locked") == (rig.chip.isLocked ? "yes" : "no"), where + ", state afterwards");
          }
        }
      }
    }
  }
  std::printf("%u runs, %u without a clear answer\n", tried, unknown);
  CHECK(tried > 1500 && unknown > 600);
}

}  // namespace

int main() {
  const std::pair<const char*, void (*)()> tests[] = {{"good lock", good_lock}, {"state writes nothing", state_writes_nothing}, {"lock is refused", lock_is_refused}, {"three rounds", three_rounds}, {"lost answers", lost_answers}, {"other chips", other_chips},
                                                      {"serial number", serial_number}, {"start text", start_text}, {"each transfer", each_transfer}};
  for (const auto& test : tests) {
    const int before = failures;
    test.second();
    if (failures == before) std::printf("[PASS] %s\n", test.first);
  }
  return failures ? 1 : 0;
}
