// The console of the examples on the PC: every row, every error that can leave something changed, a stop at every
// transfer, a chip that does not answer or restarts. "--write" writes the transcript and the list in examples/README.md.
#include <EEPROM24Cxx/Version.h>

#include <set>

#include "../support/ConsoleRig.h"
#include "Eeprom24CxxConsole.h"

using Fault = MemoryModel::Fault;
using testkit::Class;
using testkit::Row;
using testkit::detail::word;

namespace {

struct HostPin final : example::ProtectPin {
  explicit HostPin(MemoryModel& given) : chip(given) {}
  bool set(bool isProtected) override {
    if (!isStuck) chip.isProtected = isProtected;
    return chip.isProtected == isProtected;
  }
  bool isProtected() override { return chip.isProtected; }
  MemoryModel& chip;
  bool isStuck = false;
};

struct Rig : ConsoleRig {
  HostPin pin{chip};

  explicit Rig(const char* model = "zetta", int32_t busError = 0, bool hasPin = true) : ConsoleRig(EEPROM24Cxx::DeviceVariant::ZETTA_ZD24C02B, example::pollConsole) {
    start(busError, hasPin);
    if (std::string(model) != "zetta") use(model);
    chip.transfers = chip.writes = 0;
  }
  /// Also after a restart of the ESP32.
  void start(int32_t busError = 0, bool hasPin = true) {
    port.at = port.in.size();
    pin.set(true);  // as BoardProtectPin::begin()
    example::startConsole({port, chip, busError, hasPin ? &pin : nullptr});
    rest();
    pin.set(false);
  }
  void use(const std::string& model) {
    using V = EEPROM24Cxx::DeviceVariant;
    static const std::map<std::string, V> PARTS = {
        {"zetta", V::ZETTA_ZD24C02B}, {"24c01", V::C01}, {"24c02", V::C02}, {"24c04", V::C04}, {"24c08", V::C08}, {"24c16", V::C16}, {"24c32", V::C32},
        {"24c64", V::C64}, {"24c128", V::C128}, {"24c256", V::C256}, {"24c512", V::C512}, {"24lc1025", V::MICROCHIP_24LC1025}, {"m24m01", V::ST_M24M01},
        {"zd24c32a", V::ZETTA_ZD24C32A}, {"zd24c128a", V::ZETTA_ZD24C128A}, {"zd24c256a", V::ZETTA_ZD24C256A}, {"zd24c512a", V::ZETTA_ZD24C512A},
        {"zd24c1ma", V::ZETTA_ZD24C1MA}, {"m24m01d", V::ST_M24M01_D}};
    chip.setPart(PARTS.at(model));
    type("model " + model + "\ninit\n");
  }
};

int failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("[FAIL] %s line %d: %s\n", __func__, __LINE__, #x); ++failures; return; } } while (false)
#define CHECK_AT(x, where) do { if (!(x)) { std::printf("[FAIL] %s line %d: %s, %s\n", __func__, __LINE__, #x, std::string(where).c_str()); ++failures; return; } } while (false)

// ---------------------------------------------------------------- rows
struct Table {
  size_t size = 0;
  const Row* const rows = example::consoleTable(size);
  const Row* begin() const { return rows; }
  const Row* end() const { return rows + size; }
};
const Table table;

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
bool starts(const std::string& text, const std::string& part) { return text.compare(0, part.size(), part) == 0; }
std::vector<std::string> linesOf(const std::string& text) {
  std::vector<std::string> lines;
  for (size_t at = 0, end = 0; at < text.size(); at = end + 1) {
    end = std::min(text.find('\n', at), text.size());
    lines.push_back(text.substr(at, end - at));
  }
  return lines;
}
/// A whole line of the row that works.
std::string lineOf(const Row& row) {
  if (row.sample[0]) return row.sample;
  if (row.name == std::string("color")) return "color off";
  return std::string(row.name) + (*row.args && row.args[0] != '<' && row.args[0] != '[' ? std::string(" ") + row.args : "") + (needsConfirm(row.cls) ? " confirm" : "");
}
bool isJob(const std::string& line) { return starts(line, "job ") && !starts(line, "job step") && !starts(line, "job go") && !starts(line, "job end") && !starts(line, "job limit"); }
/// What has to come first, so that the line can work.
std::string before(const std::string& line) {
  if (starts(line, "job step") || starts(line, "job go") || starts(line, "job end")) return "job read 0 16";
  if (starts(line, "current") || starts(line, "sync current") || starts(line, "job current")) return "read once 0 16";
  return "";
}
std::string after(const std::string& line) { return isJob(line) || starts(line, "job step") ? "job go" : ""; }
const char* modelOf(const std::string& line) { return has(line, "uid") ? "zd24c32a" : "m24m01d"; }
/// Leaves bytes for "restore".
void breakRestore(Rig& rig) {
  rig.chip.transfers = 0;
  rig.chip.faultAt = 4;  // read, write, read back, then everything
  rig.chip.faults = 1000;
  rig.chip.fault = Fault::Before;
  rig.ask("test write 0 16 1 confirm");
  rig.chip.faultAt = 0;
}

/// Every row with good arguments does what its class says.
void rows() {
  for (const Row& row : table) {
    const std::string line = lineOf(row);
    Rig rig(modelOf(line));
    if (line == "restore confirm") breakRestore(rig);
    if (line == "wp on") rig.ask("wp off");
    if (!before(line).empty()) rig.send(before(line));
    const bool isStep = row.steps[0];
    if (!isStep) rig.rest();
    const std::vector<uint8_t> memory = rig.chip.memory, page = rig.chip.page;
    const unsigned transfers = rig.chip.transfers, writes = rig.chip.writes;
    const size_t start = rig.port.out.size();
    rig.send(line);
    const unsigned request = rig.number;
    if (!after(line).empty()) rig.send(after(line));
    const Answer answer = rig.after(start, request);
    CHECK_AT(answer.at("code") == "OK", line + " gives " + answer.at("code"));
    const bool isSame = memory == rig.chip.memory && page == rig.chip.page;
    if (row.cls <= Class::Read) CHECK_AT(isSame && answer.at("effect") == "none", line);
    if (row.cls <= Class::Read) CHECK_AT(rig.chip.writes == writes, line);
    if (row.cls == Class::Cached) CHECK_AT(rig.chip.transfers == transfers, line);
    if (row.cls == Class::Stored) CHECK_AT(answer.at("effect") == "changed" && rig.chip.writes > writes, line);
    if (starts(line, "test ")) CHECK_AT(isSame && answer.at("restored") == "yes", line);
    CHECK_AT(rig.chip.lockCommands == 0, line);
    CHECK_AT(rig.ask("status").at("code") == "OK", line);
  }
  std::puts("[PASS] every row with good arguments");
}
/// Without "confirm" nothing is sent, and people see what to type.
void confirm() {
  for (const Row& row : table) {
    if (!needsConfirm(row.cls)) continue;
    std::string line = lineOf(row);
    line.resize(line.size() - 8);
    Rig rig("m24m01d");
    CHECK_AT(rig.ask(line).is("CONFIRM_MISSING"), line);
    CHECK_AT(has(rig.type(line + "\n"), std::string("[W] would change: ") + row.effect + "\n[W] type: " + line + " confirm\n"), line);
    CHECK_AT(rig.chip.transfers == 0 && rig.chip.resets == 1, line);
  }
  std::puts("[PASS] confirm");
}
/// A chip that never answers: every row ends, and none says that it worked.
void gone() {
  const std::set<std::string> silent = {"bind", "end", "ready", "forget", "job limit", "wp"};
  for (const Row& row : table) {
    const std::string line = lineOf(row);
    if (row.steps[0] || line == "restore confirm" || line == "busreset confirm") continue;
    Rig rig(modelOf(line));
    if (!before(line).empty()) rig.ask(before(line));
    rig.chip.isGone = true;
    const uint64_t start = rig.chip.us;
    const size_t out = rig.port.out.size();
    rig.send(line);
    const unsigned request = rig.number;
    if (!after(line).empty()) rig.send(after(line));
    const Answer answer = rig.after(out, request);
    CHECK_AT(!answer.done.empty() && rig.chip.us - start < 30000000, line);
    const bool canWork = row.cls == Class::Cached || silent.count(row.name) || line == "scan";
    CHECK_AT((answer.at("code") == "OK") == canWork, line + " gives " + answer.at("code"));
    CHECK_AT(answer.at("effect") != "changed" || row.name == std::string("wp"), line);
  }
  Rig rig;
  rig.chip.isGone = true;
  CHECK(rig.ask("scan").at("found") == "0");
  std::puts("[PASS] a chip that does not answer");
}

// ---------------------------------------------------------------- writes
/// If the answer to a write is lost, the bytes are read back before the end says anything.
void unknownEffect() {
  struct Case { const char* line; unsigned write; uint32_t at; };
  const Case cases[] = {{"write 6 a1a2a3a4 confirm", 1, 6}, {"write 6 a1a2a3a4 confirm", 2, 8}, {"write once 0 a1a2 confirm", 1, 0}, {"wverify 0 a1a2 confirm", 1, 0},
                        {"update 0 a1a2 confirm", 1, 0}, {"fill 0 0xa1 2 confirm", 1, 0}, {"put u16be 0 0xa1a2 confirm", 1, 0}, {"raw write 0x50 0 a1a2 confirm", 1, 0}};
  for (const Case& c : cases) {
    for (const Fault fault : {Fault::Before, Fault::After}) {
      Rig rig;
      rig.chip.fault = fault;
      rig.chip.faultAtWrite = c.write;
      const Answer answer = rig.ask(c.line);
      CHECK_AT(answer.at("code") == "I2C_ERROR" && answer.at("effect") != "none", c.line);
      CHECK_AT(answer.at("stored") == (fault == Fault::After ? "yes" : "no"), rig.port.out.substr(rig.port.out.rfind("@R1")));
      if (answer.done.count("at")) CHECK_AT(answer.at("at") == std::to_string(c.at), c.line);
      CHECK_AT((rig.chip.memory[c.at] == 0xA1 || rig.chip.memory[c.at] == 0xA3) == (fault == Fault::After), c.line);
    }
  }
  // Nobody knows if the read back fails too.
  Rig rig;
  rig.chip.fault = Fault::After;
  rig.chip.faultAt = 1;
  rig.chip.faults = 1000;
  CHECK(rig.ask("write 0 a1a2 confirm").at("stored") == "unknown");
  std::puts("[PASS] writes with a lost answer are read back");
}
/// The place and the bytes of a difference are those of the memory.
void differences() {
  Rig rig;
  rig.chip.forgets = 11;
  const Answer pages = rig.ask("wverify 6 000102030405060708 confirm");
  CHECK(pages.is("VERIFY_MISMATCH", "changed") && pages.at("verified") == "no" && pages.at("at") == "11");
  CHECK(pages.at("expected") == "5" && pages.at("actual") == std::to_string(rig.chip.memory[11]) && pages.at("bytes") == "2" && pages.at("writes") == "2");
  const Answer refused = rig.ask("write once 6 a1a2a3a4 confirm");  // says nothing about the one before it
  CHECK(refused.is("INVALID_PARAM") && !refused.done.count("at") && !refused.done.count("expected"));
  const Answer one = rig.ask("verify 10 " "0405");
  CHECK(one.is("VERIFY_MISMATCH") && one.at("at") == "11" && one.at("expected") == "5");
  const Answer typed = rig.ask("put u8 11 5 confirm");
  CHECK(typed.is("DIFFERENT", "changed") && typed.at("detail") == "11" && typed.at("verified") == "no");
  const Answer raw = rig.ask("raw write 0x50 8 a0a1a2a3a4 confirm");
  CHECK(raw.is("DIFFERENT", "changed") && raw.at("detail") == "11");
  rig.chip.isProtected = true;  // the memory acknowledges, but stores nothing
  CHECK(rig.ask("write 0 a1 confirm").is("OK", "changed") && rig.chip.memory[0] == 1);
  CHECK(rig.ask("wverify 0 a1 confirm").is("VERIFY_MISMATCH", "changed"));
  CHECK(rig.ask("test write 0 8 1 confirm").at("restored") == "yes");
  std::puts("[PASS] differences");
}
void writeCounts() {
  Rig rig;
  CHECK(rig.ask("write 6 a1a2a3a4 confirm").at("writes") == "2" && rig.chip.writes == 2);
  CHECK(rig.ask("write 6 a1a2a3a4 confirm").at("verified") == "no");
  CHECK(rig.ask("uverify 6 a1a2a3a5 confirm").at("writes") == "1");
  const Answer same = rig.ask("uverify 6 a1a2a3a5 confirm");
  CHECK(same.is("OK") && same.at("writes") == "0" && same.at("bytes") == "4");
  CHECK(rig.ask("fillverify 0 255 256 confirm").at("writes") == "32" && rig.chip.memory == std::vector<uint8_t>(256, 0xFF));
  CHECK(rig.ask("write once 6 a1a2a3a4 confirm").is("INVALID_PARAM") && rig.ask("write 254 a1a2a3 confirm").is("ADDRESS_OUT_OF_RANGE"));
  CHECK(rig.ask("fill 1 0 256 confirm").is("ADDRESS_OUT_OF_RANGE") && rig.ask("page write 0 01 confirm").is("UNSUPPORTED"));
  CHECK(rig.ask("test write 250 7 1 confirm").is("ADDRESS_OUT_OF_RANGE") && rig.chip.memory == std::vector<uint8_t>(256, 0xFF));
  const Answer stats = rig.ask("stats");
  CHECK(stats.rows.at(0, "writes") == std::to_string(rig.chip.writes));
  // The counters may start again while a job counts its own writes.
  const unsigned before = rig.chip.writes, middle = rig.chip.transfers + 6;
  rig.chip.onTransfer = [&](unsigned n) { if (n == middle) rig.send("stats reset"); };
  const Answer test = rig.ask("test write 0 16 2 confirm");
  rig.chip.onTransfer = nullptr;
  CHECK(test.is("OK", "changed") && test.at("writes") == std::to_string(rig.chip.writes - before));
  CHECK(std::stoul(rig.ask("stats").rows.at(0, "writes")) < rig.chip.writes - before);
  std::puts("[PASS] numbers of writes and ranges");
}
/// Row, bytes in the memory, value that comes back.
void typedValues() {
  struct Case { const char* type; const char* value; std::vector<uint8_t> bytes; const char* shown; const char* tooBig; };
  const Case cases[] = {
      {"u8", "255", {0xFF}, "255", "256"},
      {"bool", "1", {1}, "1", "2"},
      {"u16", "0x1234", {0x34, 0x12}, "4660", "65536"},
      {"u32", "4294967295", {0xFF, 0xFF, 0xFF, 0xFF}, "4294967295", "4294967296"},
      {"u64", "9223372036854775807", {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F}, "9223372036854775807", "9223372036854775808"},
      {"i32", "-2147483648", {0, 0, 0, 0x80}, "-2147483648", "-2147483649"},
      {"i64", "-2", {0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, "-2", "9223372036854775808"},
      {"u16be", "0x1234", {0x12, 0x34}, "4660", "-1"},
      {"u32be", "1", {0, 0, 0, 1}, "1", "4294967296"},
      {"u64be", "2", {0, 0, 0, 0, 0, 0, 0, 2}, "2", "x"},
      {"f32", "-1.5", {0, 0, 0xC0, 0xBF}, "-1.5", "1e39"},
      {"f64", "2.5", {0, 0, 0, 0, 0, 0, 0x04, 0x40}, "2.5", "1e39"},
  };
  for (const Case& c : cases) {
    Rig rig;
    const std::string type = c.type;
    const Answer put = rig.ask("put " + type + " 5 " + c.value + " confirm");
    CHECK_AT(put.is("OK", "changed") && put.at("verified") == "yes", type);
    CHECK_AT(std::vector<uint8_t>(rig.chip.memory.begin() + 5, rig.chip.memory.begin() + 5 + static_cast<long>(c.bytes.size())) == c.bytes, type);
    CHECK_AT(rig.ask("get " + type + " 5").rows.at(0, "value") == c.shown, type);
    const unsigned writes = rig.chip.writes;
    CHECK_AT(rig.ask("put " + type + " 5 " + c.tooBig + " confirm").is("BAD_ARGUMENT") && rig.chip.writes == writes, type);
  }
  Rig rig;
  rig.ask("fill 0 0xff 8 confirm");
  CHECK(rig.ask("get u64 0").rows.at(0, "value") == "18446744073709551615" && rig.ask("get bool 0").rows.at(0, "value") == "1");
  std::puts("[PASS] typed values");
}

// ---------------------------------------------------------------- jobs
/// A stop before each transfer of each job. Tests put everything back, the console and the driver go on.
void stops() {
  std::vector<std::string> lines = {"test write 3 16 3 confirm", "test page 3 16 3 confirm", "fill 0 0xa5 400 confirm", "wverify 0 00112233445566778899 confirm",
                                    "crc 0 1000", "read 0 800", "text 0 600", "stress 20", "scan", "busreset confirm"};
  for (const Row& row : table) {
    if (isJob(row.name)) lines.push_back(lineOf(row));
  }
  for (const std::string& line : lines) {
    unsigned last = 0;
    for (unsigned at = 0; at <= last; ++at) {  // 0: no stop, to count the transfers
      Rig rig(modelOf(line));
      if (!before(line).empty()) rig.ask(before(line));
      const std::vector<uint8_t> memory = rig.chip.memory, page = rig.chip.page;
      const unsigned first = rig.chip.transfers;
      const size_t out = rig.port.out.size();
      unsigned writes = 1000;  // no stop, if the job was shorter this time
      rig.chip.onTransfer = [&](unsigned n) {
        if (n != first + at) return;
        rig.send("cancel");
        writes = rig.chip.writes;
      };
      rig.send(line);
      const unsigned request = rig.number;
      if (!after(line).empty()) rig.send(after(line));
      const Answer answer = rig.after(out, request);
      const unsigned used = rig.chip.transfers - first;
      if (used > last) last = used;
      const std::string where = line + " stopped at " + std::to_string(at);
      const std::string code = answer.at("code");
      CHECK_AT(code == "CANCELLED" || code == "OK" || (code == "I2C_NACK_ADDR" && line == "scan"), where + " gives " + code);
      if (starts(line, "test ")) CHECK_AT(rig.chip.memory == memory && rig.chip.page == page && (answer.at("effect") == "none" || answer.at("restored") == "yes"), where);
      if (!starts(line, "test ")) CHECK_AT(rig.chip.writes <= writes + 1, where);  // the one that runs, then no more
      if (answer.at("verified") == "yes" && line.find("fill") != 0) CHECK_AT(code == "OK" || starts(line, "job "), where);
      rig.chip.onTransfer = nullptr;
      CHECK_AT(rig.ask("status").rows.at(0, "transfer") == "IDLE" && rig.ask("wverify 0 01 confirm").is("OK", "changed"), where);
    }
    CHECK_AT(last > 1 || line == "job uid" || starts(line, "job current") || starts(line, "job read") || starts(line, "job verify") || starts(line, "job pageread") || starts(line, "busreset"), line);
  }
  std::puts("[PASS] a stop at every transfer");
}
/// An error or a restart of the chip at every transfer of a test. "restored=yes" is only said if it is true.
void testErrors() {
  for (const char* line : {"test write 3 12 2 confirm", "test page 3 12 2 confirm"}) {
    unsigned left = 0, fixed = 0;
    for (const int how : {0, 1, 2, 3}) {
      unsigned last = 0;
      for (unsigned at = 0; at <= last; ++at) {  // 0: no fault
        Rig rig(std::string(line).find("page") == std::string::npos ? "zetta" : "zd24c32a");
        const std::vector<uint8_t> memory = rig.chip.memory, page = rig.chip.page;
        rig.chip.fault = how == 1 ? Fault::After : Fault::Before;
        rig.chip.faultAt = how < 3 ? at : 0;
        rig.chip.faults = how == 2 ? 1000 : 1;
        if (how == 3) rig.chip.onTransfer = [&rig, at](unsigned n) { if (n == at) rig.chip.restart(); };
        const Answer answer = rig.ask(line);
        if (rig.chip.transfers > last) last = std::min(rig.chip.transfers, 200u);
        const std::string where = std::string(line) + " with fault " + std::to_string(how) + " at " + std::to_string(at) + " gives " + answer.at("code") + " restored=" + answer.at("restored");
        const bool isSame = rig.chip.memory == memory && rig.chip.page == page;
        CHECK_AT(answer.at("code") != "OK" || how == 3 || at == 0, where);
        if (answer.at("restored") == "yes") CHECK_AT(isSame, where);
        if (answer.at("restored") == "no") {
          ++left;
          CHECK_AT(answer.done.count("cleanup"), where);
          rig.chip.faultAt = 0;
          rig.chip.onTransfer = nullptr;
          CHECK_AT(rig.ask("status").rows.at(0, "to_restore") == "12" && rig.ask(line).is("NOT_RESTORED"), where);
          const Answer again = rig.ask("restore confirm");
          CHECK_AT(again.at("code") == "OK" && (again.at("effect") == "none" || again.at("restored") == "yes"), where);
          CHECK_AT(rig.chip.memory == memory && rig.chip.page == page, where);
          ++fixed;
        } else {
          CHECK_AT(isSame, where);
        }
      }
    }
    CHECK_AT(left > 5 && left == fixed, line);
  }
  Rig rig;
  CHECK(rig.ask("restore confirm").is("NO_SAVE"));
  breakRestore(rig);
  rig.ask("addr 0x51");
  rig.ask("bind");
  CHECK(rig.ask("restore confirm").is("OTHER_MEMORY") && rig.ask("addr 0x50").is("OK") && rig.ask("init").is("OK") && rig.ask("restore confirm").at("restored") == "yes");
  std::puts("[PASS] errors in a test");
}
/// Transfers by hand: held, moved on, ended by the driver, and with its own limit.
void byHand() {
  Rig rig;
  const auto run = [&rig](const std::vector<std::string>& lines) {
    const size_t out = rig.port.out.size();
    const unsigned first = rig.number + 1;
    for (const std::string& line : lines) rig.send(line);
    return rig.after(out, first);
  };
  CHECK(rig.ask("job step 1").is("NO_JOB") && rig.ask("job go").is("NO_JOB") && rig.ask("job end cancel").is("NO_JOB"));
  const Answer read = run({"job read 0 256", "job step 1", "read 0 1", "job step 5"});
  CHECK(read.is("OK") && read.rows.at(0, "bytes_done") == "256" && read.rows.size() == 9 && rig.chip.transfers == 2);
  const Keys step = rig.records(0).at(4);
  CHECK(step.at("cmd") == "job%20step" && step.at("bytes_done") == "128" && step.at("state") == "ACTIVE" && rig.records(0).at(3).at("limit_ms") == "86400000");
  CHECK(run({"job write plain 6 a1a2a3a4 confirm", "job step 1", "job end cancel"}).is("DRIVER_CANCELLED", "changed") && rig.chip.memory[7] == 0xA2 && rig.chip.memory[8] != 0xA3);
  CHECK(run({"job write plain 6 b1b2b3b4 confirm", "job step 1", "job end timeout"}).is("TIMEOUT", "changed"));
  const Answer verified = run({"job write verify 6 c1c2c3c4 confirm", "job go"});
  CHECK(verified.is("OK", "changed") && verified.at("verified") == "yes" && verified.rows.at(0, "commit") == "VERIFIED");
  CHECK(run({"job fill verify 0 0x11 32 confirm", "job go"}).at("verified") == "yes" && run({"job update plain 0 1111 confirm", "job go"}).rows.at(0, "bytes_skipped") == "2");
  CHECK(run({"job verify 0 1112", "job go"}).at("at") == "1" && run({"job read 0 256", "job go"}).is("OK") && run({"job read 1 256"}).is("ADDRESS_OUT_OF_RANGE"));
  rig.chip.fault = Fault::After;
  rig.chip.faultAt = rig.chip.transfers + 1;
  CHECK(run({"job write plain 0 a1 confirm", "job go"}).at("stored") == "yes");
  rig.ask("job limit 5");
  CHECK(run({"job fill plain 0 0 64 confirm", "job go"}).is("TIMEOUT", "changed"));
  rig.ask("job limit 0");
  const unsigned writes = rig.chip.writes;
  CHECK(run({"job fill plain 0 1 64 confirm", "job step 1", "cancel"}).is("CANCELLED", "changed") && rig.chip.writes == writes + 1);
  // What goes past the driver waits for the end of the write cycle first.
  for (const char* line : {"probe", "probe 0x50", "recover", "raw read 0x50 0 4", "raw current 0x50 1", "raw write 0x50 0 01 confirm", "sync read 0 4", "sync byte 0", "scan", "init", "bind"}) {
    const size_t out = rig.port.out.size();
    for (const char* part : {"job write plain 0 55 confirm", "job step 1", "job end cancel", line}) rig.send(part);
    const Answer answer = rig.after(out, rig.number);
    CHECK_AT(answer.at("code") == "OK" && (line != std::string("scan") || answer.at("found") == "1"), line);
  }
  // Nothing keeps the console busy after the end of a job (C24-004).
  CHECK(rig.ask("busreset confirm").is("OK", "changed") && rig.ask("read 0 1").is("OK"));
  std::puts("[PASS] transfers by hand");
}

// ---------------------------------------------------------------- page, bus, pins
void lockState() {
  Rig rig("m24m01d");
  CHECK(rig.ask("page state").rows.at(0, "lock") == "UNLOCKED");
  CHECK(!has(rig.type("page state\n"), "UNKNOWN"));
  rig.chip.isLocked = true;
  const Answer locked = rig.ask("page state");
  CHECK(locked.is("I2C_ERROR") && locked.rows.size() == 1 && locked.rows.at(0, "lock") == "UNKNOWN");
  const std::string shown = rig.type("page state\n");
  CHECK(has(shown, "  lock: UNKNOWN\n  A locked page stays UNKNOWN on an ESP32, because it cannot prove which byte was refused.\n[E] page state: I2C_ERROR") && !has(shown, "LOCKED"));
  CHECK(rig.ask("page wverify 0 01 confirm").at("code") == "I2C_ERROR" && rig.chip.page[0] == 0xFF && rig.ask("page read 0 1").is("OK"));
  Rig other("zd24c32a");
  CHECK(other.ask("page state").is("UNSUPPORTED") && other.ask("page state").rows.empty() && other.ask("uid").rows.at(0, "uid") == "c0c1c2c3c4c5c6c7");
  CHECK(rig.chip.lockCommands == 0 && other.chip.lockCommands == 0);
  std::puts("[PASS] lock state and unique ID");
}
/// No text of the table offers the permanent lock, and no raw write reaches it (K09, D-081).
void noLock() {
  for (const Row& row : table) CHECK_AT(row.cls != Class::Permanent && !has(row.name, "lock ") && !has(row.aliases, "lock"), row.name);
  Rig rig("m24m01d");
  for (unsigned device = 0; device < 0x80; ++device) {
    if (device < 0x50 || device > 0x57) CHECK(rig.ask("raw write " + std::to_string(device) + " 0x0400 02 confirm").is("BAD_ARGUMENT"));
  }
  rig.ask("raw write 0x50 0x0400 02 confirm");
  for (const char* line : {"raw read 0x58 0x0400 16", "page write 255 02 confirm", "page write 0 0202 confirm"}) rig.ask(line);
  CHECK(rig.chip.lockCommands == 0 && has(rig.type("lock\n"), "UNKNOWN_COMMAND"));
  std::puts("[PASS] no way to the permanent lock");
}
void busAndPins() {
  // 0x58 to 0x5F are the Identification Page, which the old adapters refused.
  Rig high("zd24c32a");
  high.chip.device = 0x57;
  high.ask("addr 0x57");
  CHECK(high.ask("init").is("OK") && high.ask("page read 0 32").is("OK") && high.ask("probe 0x5f").is("OK"));
  CHECK(high.ask("raw read 0x5f 0 4").rows.at(0, "data") == "ffffffff" && high.ask("scan").at("found") == "2");
  Rig rig;  // from here on the console belongs to this one
  const Answer scan = rig.ask("scan");
  CHECK(scan.at("found") == "1" && scan.rows.at(0, "addr") == "0x50" && scan.rows.at(0, "use") == "memory");
  // probe leaves the state of the driver alone. After an error nobody knows the pointer of the chip.
  const auto state = [&rig] {
    Keys keys = rig.ask("status").rows.row(0);
    if (rig.chip.isGone) keys["pointer"] = "0x00004";
    keys.erase("seq");
    keys.erase("req");
    return keys;
  };
  rig.ask("read once 0 4");
  const Keys before = state();
  CHECK(rig.ask("probe").rows.at(0, "identity") == "none" && state() == before);
  rig.chip.isGone = true;
  CHECK(rig.ask("probe").is("I2C_NACK_ADDR") && rig.ask("probe 0x50").is("I2C_NACK_ADDR") && rig.ask("scan").is("OK") && state() == before);
  CHECK(rig.ask("recover").is("I2C_NACK_ADDR") && state().at("state") == "DEGRADED");
  rig.chip.isGone = false;
  CHECK(rig.ask("recover").is("OK") && state().at("state") == "READY");
  rig.chip.faultAt = rig.chip.transfers + 5;  // a bus with an error is not an empty one
  rig.chip.fault = Fault::Before;
  CHECK(rig.ask("scan").is("I2C_ERROR"));
  // One byte of the memory changes between the two reads of selftest.
  const unsigned first = rig.chip.transfers;
  rig.chip.onTransfer = [&](unsigned n) { if (n == first + 4) rig.chip.memory[200] ^= 1; };
  const Answer self = rig.ask("selftest");
  rig.chip.onTransfer = nullptr;
  CHECK(self.is("DIFFERENT") && self.at("failed") == "1" && self.rows.at(1, "memory") == "DIFFERENT");
  rig.chip.isStuck = true;
  const Answer stuck = rig.ask("busreset confirm");
  CHECK(stuck.is("I2C_BUS", "unknown") && has(rig.type("busreset confirm\n"), "SDA stays low"));
  CHECK(rig.ask("raw read 0x50 0x100 1").is("BAD_ARGUMENT"));

  CHECK(rig.ask("wp on").is("OK", "changed") && rig.ask("wp").rows.at(0, "wp") == "on" && rig.chip.isProtected);
  rig.pin.isStuck = true;
  const Answer wp = rig.ask("wp off");
  CHECK(wp.is("WP_PIN", "unknown") && wp.at("verified") == "no" && rig.ask("wp").rows.at(0, "wp") == "on");
  Rig without("zetta", 0, false);
  CHECK(without.ask("wp").is("UNSUPPORTED") && without.ask("wp off").is("UNSUPPORTED") && without.ask("wp on").is("UNSUPPORTED"));
  // "wp on" ends a job first.
  Rig busy;
  busy.chip.onTransfer = [&busy](unsigned n) { if (n == 3) busy.send("wp on"); };
  CHECK(busy.ask("fill 0 0 256 confirm").is("CANCELLED", "changed") && busy.chip.isProtected);
  std::puts("[PASS] bus and pins");
}

// ---------------------------------------------------------------- settings and start
void settings() {
  for (const Row& row : table) {
    if (row.name != std::string("model")) continue;
    std::string_view args = row.args;
    std::string_view words = testkit::detail::nextArg(args).spec;
    while (!words.empty()) {
      const std::string model(testkit::detail::cut(words, '|'));
      Rig rig(model.c_str());
      const uint32_t size = rig.chip.g.capacityBytes;
      const Keys used = rig.ask("settings").rows.row(1);
      CHECK_AT(used.at("set") == "used" && used.at("size") == std::to_string(size) && used.at("page") == std::to_string(rig.chip.g.pageSizeBytes) && used.at("id_page") == std::to_string(rig.chip.page.size()), model);
      CHECK_AT(rig.ask("wverify " + std::to_string(size - 2) + " a1a2 confirm").at("verified") == "yes" && rig.chip.memory[size - 1] == 0xA2, model);
      CHECK_AT(rig.ask("read " + std::to_string(size - 1) + " 2").is("ADDRESS_OUT_OF_RANGE"), model);
    }
  }
  Rig rig;
  const Keys first = rig.ask("settings").rows.row(1);
  struct Case { const char* line; const char* key; const char* value; };
  const Case cases[] = {{"addr 0x51", "addr", "0x51"}, {"timeout 20", "timeout_ms", "20"}, {"limits 5 7", "tx", "5"}, {"limits 5 7", "rx", "7"}, {"writecycle 10", "writecycle_ms", "10"},
                        {"offline 3", "offline", "3"}, {"ackpoll off", "ackpoll", "off"}, {"clockstep 10", "clockstep_ms", "10"}, {"pointer off", "pointer", "off"},
                        {"layout 512 16 1 1 0 5", "size", "512"}};
  for (const Case& c : cases) CHECK_AT(rig.ask(c.line).is("OK"), c.line);
  Answer all = rig.ask("settings");
  CHECK(all.rows.at(1, "addr") == first.at("addr") && all.rows.at(1, "tx") == first.at("tx") && rig.chip.transfers == 0);
  for (const Case& c : cases) CHECK_AT(all.rows.at(0, c.key) == c.value, c.line);
  CHECK(rig.ask("init").is("INVALID_CONFIG") && rig.ask("status").rows.at(0, "model") == "Zetta%20ZD24C02B");  // 0x51 has a bank bit
  rig.ask("addr 0x52");
  CHECK(rig.ask("bind").is("OK") && rig.chip.transfers == 0 && rig.ask("addr").rows.at(0, "addr") == "0x52");
  all = rig.ask("settings");
  CHECK(all.rows.at(1, "addr") == "0x52" && all.rows.at(1, "write_bytes") == "4" && all.rows.at(1, "read_bytes") == "7");
  CHECK(rig.ask("end").is("OK") && rig.ask("read 0 1").is("NOT_INITIALIZED") && rig.ask("status").rows.at(0, "state") == "UNINIT" && rig.ask("settings").rows.size() == 2);
  // A clock step and a write cycle that are longer than one turn, and a bus that takes one byte at a time.
  Rig slow;
  for (const char* line : {"writecycle 1000", "clockstep 1000", "ackpoll off", "limits 2 1", "init"}) slow.ask(line);
  CHECK(slow.ask("wverify 0 a1a2 confirm").at("verified") == "yes" && slow.ask("test write 0 4 1 confirm").at("restored") == "yes" && slow.chip.memory[1] == 0xA2);
  std::puts("[PASS] models and settings");
}
void startOfBoard() {
  Rig rig;
  CHECK(rig.chip.writes == 0 && rig.chip.resets == 1);
  // The ESP32 starts again while the memory writes.
  const uint8_t data[] = {0, 0xA1};
  rig.chip.transfer(0x50, data, 2, nullptr, 0, 50);
  rig.start();
  const std::string out = rig.port.out;
  CHECK(has(out.substr(out.rfind("start_writes=none")), "init: OK (0), detail=0, effect=none") && rig.chip.memory[0] == 0xA1);
  // A memory that is not there keeps the settings, so that recover can find it later.
  rig.chip.isGone = true;
  rig.start();
  CHECK(has(rig.port.out.substr(out.size()), "init: I2C_NACK_ADDR (12)"));
  rig.chip.isGone = false;
  CHECK(has(rig.type("recover\n"), "recover: OK") && has(rig.type("result\n"), "name: recover"));
  const auto start = [](int32_t busError, bool isStuck, bool isProtected) {
    MemoryModel chip(EEPROM24Cxx::DeviceVariant::ZETTA_ZD24C02B);
    HostPort port(chip);
    HostPin pin(chip);
    chip.isStuck = isStuck;
    pin.set(isProtected);
    example::startConsole({port, chip, busError, &pin});
    for (int i = 0; i < 100; ++i) example::pollConsole();
    static std::string text;
    text = port.out;
    Rig keep;  // the console must not keep the objects of this function
    return text;
  };
  CHECK(has(start(259, false, true), "init: BUS_NOT_STARTED (-), detail=259") && has(start(0, true, true), "SDA stays low"));
  CHECK(has(start(0, false, false), "init: WP_PIN") && has(start(0, false, true), "init: OK"));
  std::puts("[PASS] start");
}

// ---------------------------------------------------------------- findings of the old console
void findings() {
  Rig rig;
  // C24-001: a half typed write must not wait for the next Enter.
  rig.port.in += "fill 0 0 8 confirm";
  rig.rest();
  rig.port.isClosed = true;
  rig.rest();
  rig.type("\n");
  rig.port.in += "fill 0 0 8 confirm";
  rig.rest();
  rig.chip.us += 31000000;
  rig.type("\n");
  CHECK(rig.chip.writes == 0);
  // C24-003: nothing ran yet.
  Rig fresh;
  CHECK(fresh.ask("result").is("NO_RESULT") && fresh.ask("restore confirm").is("NO_SAVE"));
  // C24-005 and C24-006: text of the memory stays in short rows of its own.
  Rig words("24c256");
  for (uint8_t& byte : words.chip.memory) byte = 'A';
  const size_t before = words.port.out.size();
  words.port.in += "text 0 32768\nstatus\n";
  words.rest();
  size_t count = 0;
  for (const std::string& line : linesOf(words.port.out.substr(before))) {
    CHECK(line.size() <= 80);
    if (has(line, "AAAA")) ++count;
  }
  CHECK(count == 1024);
  std::puts("[PASS] findings of the old console");
}

// ---------------------------------------------------------------- transcript and documents
std::string folder() {
  std::string path = __FILE__;
  for (char& c : path) c = c == '\\' ? '/' : c;
  return path.substr(0, path.rfind("test/test_console/"));
}
std::string fileText(const std::string& name) {
  std::string plain;
  std::FILE* const file = std::fopen((folder() + name).c_str(), "rb");
  for (int c = file ? std::fgetc(file) : EOF; c != EOF; c = std::fgetc(file)) {
    if (c != '\r') plain += static_cast<char>(c);
  }
  if (file) std::fclose(file);
  return plain;
}
void writeFile(const std::string& name, const std::string& text) {
  std::FILE* const file = std::fopen((folder() + name).c_str(), "wb");
  if (!file || std::fwrite(text.data(), 1, text.size(), file) != text.size()) std::printf("[FAIL] %s\n", name.c_str()), ++failures;
  if (file) std::fclose(file);
}
void replaceAll(std::string& text, const std::string& from, const std::string& to) {
  for (size_t at = 0; !from.empty() && (at = text.find(from, at)) != std::string::npos; at += to.size()) text.replace(at, from.size(), to);
}
/// Each row in both forms. Version, commit, number of the record and checksum are left out.
std::string transcript() {
  std::string all;
  for (const Row& row : table) {
    const std::string line = lineOf(row);
    for (const bool program : {false, true}) {
      Rig rig(modelOf(line));
      if (line == "restore confirm") breakRestore(rig);
      if (!before(line).empty() && !row.steps[0]) rig.ask(before(line));
      std::string text;
      const size_t start = rig.port.out.size();
      std::vector<std::string> lines;
      if (row.steps[0]) lines.push_back(before(line));
      lines.push_back(line);
      if (!after(line).empty()) lines.push_back(after(line));
      if (program) {
        for (const std::string& each : lines) rig.send(each);
        rig.rest();
        for (const std::string& record : linesOf(rig.port.out.substr(start))) {
          const size_t at = record.find("req="), end = record.rfind(" *");
          if (starts(record, "@R1") && at < end) text += "  " + record.substr(record.find(' ', at) + 1, end - record.find(' ', at) - 1) + "\n";
        }
      } else {
        std::string typed;
        for (const std::string& each : lines) typed += each + "\n", text += "> " + each + "\n";
        text += rig.type(typed);
        replaceAll(text, "\n> ", "\n");
        text = "> " + text.substr(starts(text, "> ") ? 2 : 0);
      }
      all += text;
    }
  }
  replaceAll(all, EEPROM24CXX_VERSION_STRING, "<version>");
  const Answer build = Rig().ask("version");  // PlatformIO gives commit and state, CMake does not
  for (const char* key : {"commit", "clean"}) {
    for (const char* between : {": ", "="}) {
      const std::string start = std::string(key) + between;
      replaceAll(all, start + build.at(key), start + "<" + key + ">");
    }
  }
  return all;
}
/// The list of examples/README.md.
std::string commandList() {
  std::string text, group;
  for (const Row& row : table) {
    if (group != row.group) {
      group = row.group;
      text += "\n**" + group + "**\n\n| Command | Class | Does |\n| --- | --- | --- |\n";
    }
    std::string args = row.args;
    replaceAll(args, "|", "\\|");
    text += "| `" + std::string(row.name) + (args.empty() ? "" : " " + args) + (needsConfirm(row.cls) ? " confirm" : "") + "`" + (row.aliases[0] ? " (also `" + std::string(row.aliases) + "`)" : "") + " | " +
            std::string(testkit::detail::CLASS_NAMES[static_cast<size_t>(row.cls)]) + " | " + row.text + " |\n";
  }
  return text + "\n";
}
constexpr const char* LIST_BEGIN = "<!-- commands: written by the test, do not edit -->\n";
constexpr const char* LIST_END = "<!-- end of commands -->\n";
void stored(bool write) {
  const std::string now = transcript();
  std::string readme = fileText("examples/README.md");
  const size_t from = readme.find(LIST_BEGIN), to = readme.find(LIST_END);
  CHECK(from != std::string::npos && to != std::string::npos);
  const size_t list = from + std::string(LIST_BEGIN).size();
  if (write) {
    writeFile("test/test_console/transcript.txt", now);
    writeFile("examples/README.md", readme.replace(list, to - list, commandList()));
    return;
  }
  CHECK(readme.substr(list, to - list) == commandList());
  const std::string then = fileText("test/test_console/transcript.txt");
  if (now != then) {
    size_t at = 0;
    while (at < now.size() && at < then.size() && now[at] == then[at]) ++at;
    at = at < 200 ? 0 : at - 200;
    std::printf("stored:\n%s\nnow:\n%s\n", then.substr(at, 500).c_str(), now.substr(at, 500).c_str());
  }
  CHECK(now == then);
  std::puts("[PASS] transcript of every command and list in examples/README.md");
}
/// Every line in a block "```console" of the documents is a command that the console takes (K17).
void documentedLines() {
  size_t count = 0;
  for (const char* name : {"README.md", "examples/README.md", "docs/field-helpers.md", "docs/integration.md", "docs/hardware-validation.md"}) {
    bool inside = false;
    for (const std::string& line : linesOf(fileText(name))) {
      if (starts(line, "```")) {
        inside = line == "```console";
        continue;
      }
      if (!inside || line.empty()) continue;
      Rig rig("m24m01d");
      const std::string code = rig.ask(line).at("code");
      CHECK_AT(!code.empty() && code != "UNKNOWN_COMMAND" && code != "BAD_ARGUMENT" && code != "CONFIRM_MISSING", std::string(name) + ": " + line);
      ++count;
    }
  }
  CHECK(count >= 10);
  std::puts("[PASS] commands in the documents");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::string(argv[1]) == "--write") return stored(true), failures;
  rows();
  confirm();
  gone();
  unknownEffect();
  differences();
  writeCounts();
  typedValues();
  stops();
  testErrors();
  byHand();
  lockState();
  noLock();
  busAndPins();
  settings();
  startOfBoard();
  findings();
  stored(false);
  documentedLines();
  return failures ? 1 : 0;
}
