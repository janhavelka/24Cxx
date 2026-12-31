// Cases of the shared driver rules, version 1 (draft): time limits, waits, commands
// after a write, writes with unknown effect, health and two devices. The ids are
// those of the shared vectors. Cases that this driver cannot reach are named below.
#include "EEPROM24Cxx/EEPROM24Cxx.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace e = EEPROM24Cxx;
static int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::printf("[FAIL] %s %s:%d %s\n", id, __func__, __LINE__, #expr); ++failures; return; } } while (false)

// One 256-byte chip on its own bus. Bytes that a failed write brought to the chip are stored too.
struct Chip {
  std::vector<uint8_t> memory = std::vector<uint8_t>(256, 0xFF);
  uint32_t ms = 0, transferMs = 0, readyAt = 0;
  bool busy = false;
  unsigned calls = 0, writes = 0;
  e::TransportCode fault = e::TransportCode::OK;
  size_t taken = 0; // Data bytes that a failing write still brings to the chip.
  bool answers() { if (busy && (ms - readyAt) < 0x80000000UL) busy = false; return !busy; }
  static uint32_t clock(void* p) { return static_cast<Chip*>(p)->ms; }
  static e::TransportResult write(uint8_t, const uint8_t* tx, size_t n, uint32_t, void* p) {
    auto& c = *static_cast<Chip*>(p); ++c.calls; ++c.writes; c.ms += c.transferMs;
    if (!c.answers()) return e::TransportResult::Error(e::TransportCode::NACK_ADDRESS, 0, e::WriteCommit::NOT_COMMITTED);
    const size_t stored = c.fault == e::TransportCode::OK ? n - 1U : c.taken;
    for (size_t i = 0; i < stored; ++i) c.memory[(tx[0] & 0xF8U) + ((tx[0] + i) & 7U)] = tx[1 + i];
    if (stored) { c.busy = true; c.readyAt = c.ms + 5U; }
    return c.fault == e::TransportCode::OK ? e::TransportResult::Ok(n, 0) : e::TransportResult::Error(c.fault);
  }
  static e::TransportResult read(uint8_t, const uint8_t* tx, size_t n, uint8_t* rx, size_t rxLen, uint32_t, void* p) {
    auto& c = *static_cast<Chip*>(p); ++c.calls; c.ms += c.transferMs;
    if (c.fault != e::TransportCode::OK) return e::TransportResult::Error(c.fault);
    if (!c.answers()) return e::TransportResult::Error(e::TransportCode::NACK_ADDRESS);
    for (size_t i = 0; i < rxLen; ++i) rx[i] = c.memory[(tx[0] + i) & 0xFFU];
    return e::TransportResult::Ok(n, rxLen);
  }
  e::Config config(uint32_t clockStepMs = 1, uint32_t writeCycleMs = 5) {
    e::Config c; c.i2cWrite = write; c.i2cWriteRead = read; c.i2cUser = this; c.nowMs = clock; c.timeUser = this;
    c.variant = e::DeviceVariant::CUSTOM; c.customGeometry = {256, 8, 1, 0, 0, writeCycleMs}; c.clockStepMs = clockStepMs;
    return c;
  }
};

struct Poll { uint32_t now; bool expired; };
struct Deadline { const char* id; uint32_t start, limit; std::vector<Poll> polls; };
// deadline-11 comes later than 49.7 days, which 32-bit time cannot decide.
static const std::vector<Deadline> deadlines = {
    {"deadline-01", 1000U, 500U, {{1000U, false}, {1499U, false}, {1500U, true}, {1501U, true}}},
    {"deadline-02", 4294967096U, 500U, {{4294967096U, false}, {4294967295U, false}, {0U, false}, {299U, false}, {300U, true}, {5000U, true}}},
    {"deadline-03", 4294966796U, 500U, {{4294967295U, false}, {0U, true}, {1U, true}}},
    {"deadline-04", 0U, 1U, {{0U, false}, {1U, true}}},
    {"deadline-05", 7U, 100U, {{106U, false}, {107U, true}}},
    {"deadline-06", 1000U, 500U, {{2142721000U, true}}},
    {"deadline-07", 1000U, 500U, {{2151361000U, true}}},
    {"deadline-08", 1000U, 500U, {{2147485148U, true}}},
    {"deadline-09", 1000U, 500U, {{4294081000U, true}}},
    {"deadline-10", 1000U, 500U, {{4294908295U, true}}},
    {"deadline-12", 1000U, 500U, {{1500U, true}, {2151361500U, true}, {4294081500U, true}, {1000U, true}, {1499U, true}}},
    {"deadline-13", 4294962296U, 60000U, {{4294963296U, false}, {2151356000U, true}}},
    {"deadline-14", 1000U, 500U, {{991U, false}, {1000U, false}, {1499U, false}, {1500U, true}}},
    {"deadline-15", 5U, 20U, {{4294967292U, false}, {5U, false}, {24U, false}, {25U, true}}},
    {"deadline-16", 100000U, 500U, {{40000U, false}, {100499U, false}, {100500U, true}}}};
static void deadline(const Deadline& v, bool onlyTicks) {
  const char* id = v.id; Chip chip; e::EEPROM24Cxx d; uint8_t byte = 0;
  CHECK(d.bind(chip.config()).ok()); chip.ms = v.start; CHECK(d.startRead(0, &byte, 1, v.limit).ok());
  CHECK(d.poll(v.start, 0).inProgress()); bool expired = false;
  for (const Poll& p : v.polls) { // The time can also come from tick(). Then the next poll ends the job.
    expired = expired || p.expired;
    if (onlyTicks) d.tick(p.now); else CHECK(d.poll(p.now, 0).is(p.expired ? e::Err::TIMEOUT : e::Err::IN_PROGRESS));
  }
  chip.ms = v.start; if (expired) CHECK(d.poll(v.start).is(e::Err::TIMEOUT) && chip.calls == 0);
}
static void jobEnd() {
  const char* id = "job_end-06"; Chip chip; e::EEPROM24Cxx d; uint8_t byte = 0; e::TransferResult r;
  CHECK(d.bind(chip.config()).ok()); CHECK(d.startRead(0, &byte, 1, 10).ok()); CHECK(d.poll(0).ok());
  chip.ms = 50; d.tick(50); CHECK(d.poll(50).ok()); CHECK(d.takeResult(r).ok() && r.state == e::TransferState::SUCCEEDED);
}

struct Wait { const char* id; uint32_t us, step, start, notDone, done; };
static const Wait waits[] = {
    {"wait-01", 400U, 1U, 1000U, 1001U, 1002U}, {"wait-02", 1000U, 1U, 1000U, 1001U, 1002U},
    {"wait-03", 5000U, 1U, 1000U, 1005U, 1006U}, {"wait-04", 5001U, 1U, 1000U, 1006U, 1007U},
    {"wait-05", 12500U, 1U, 1000U, 1013U, 1014U}, {"wait-06", 400U, 10U, 1000U, 1010U, 1020U},
    {"wait-07", 5000U, 10U, 1000U, 1010U, 1020U}, {"wait-08", 10000U, 10U, 1000U, 1010U, 1020U},
    {"wait-09", 10001U, 10U, 1000U, 1020U, 1030U}, {"wait-10", 400U, 16U, 1600U, 1616U, 1632U},
    {"wait-11", 5000U, 16U, 1600U, 1616U, 1632U}, {"wait-12", 16000U, 16U, 1600U, 1616U, 1632U},
    {"wait-13", 16001U, 16U, 1600U, 1632U, 1648U}, {"wait-14", 5000U, 1U, 4294967293U, 2U, 3U},
    {"wait-15", 5000U, 10U, 4294967290U, 4U, 14U}, {"wait-16", 5000U, 16U, 4294967280U, 0U, 16U},
    {"wait-17", 500000U, 10U, 4294967290U, 494U, 504U}};
static void waitAfterWrite(const Wait& v) {
  const char* id = v.id; Chip chip; e::EEPROM24Cxx d; const uint8_t byte = 0;
  chip.ms = v.start; CHECK(d.bind(chip.config(v.step, (v.us + 999U) / 1000U)).ok()); // The unit of writeCycleMs is 1 ms.
  CHECK(d.startWrite(0, &byte, 1).ok()); CHECK(d.poll(v.start).inProgress());
  CHECK(d.poll(v.notDone).inProgress()); CHECK(d.poll(v.done).ok());
}
struct Anchor { const char* id; uint32_t poll, after, step, older, notDone, done; };
static const Anchor anchors[] = {{"wait_anchor-01", 1000U, 1012U, 1U, 1000U, 1017U, 1018U},
    {"wait_anchor-02", 1000U, 1020U, 10U, 1000U, 1030U, 1040U}, {"wait_anchor-03", 1600U, 1632U, 16U, 1600U, 1648U, 1664U}};
static void waitAnchor(const Anchor& v) {
  const char* id = v.id; Chip chip; e::EEPROM24Cxx d; const uint8_t byte = 0;
  chip.ms = v.poll; chip.transferMs = v.after - v.poll; CHECK(d.bind(chip.config(v.step)).ok());
  CHECK(d.startWrite(0, &byte, 1).ok()); CHECK(d.poll(v.poll).inProgress());
  for (const uint32_t now : {v.older, v.notDone}) CHECK(d.poll(now).inProgress());
  CHECK(d.poll(v.done).ok());
}

enum class Do { CANCEL, DEADLINE, END, BIND, RESTART, TAKE, START, POLL };
struct Step { uint32_t at; Do action; bool maySend; };
struct NotBefore { const char* id; uint32_t step, commandDone; bool clock, commandFails; std::vector<Step> steps; };
static const std::vector<NotBefore> notBefore = {
    {"not_before-01", 1, 100, true, false, {{101, Do::CANCEL, false}, {102, Do::START, false}, {105, Do::START, false}, {106, Do::START, true}}},
    {"not_before-02", 1, 100, true, false, {{103, Do::DEADLINE, false}, {104, Do::START, false}, {106, Do::START, true}}},
    {"not_before-03", 1, 100, true, false, {{101, Do::END, false}, {101, Do::BIND, false}, {102, Do::START, false}, {106, Do::START, true}}},
    {"not_before-04", 1, 100, true, false, {{101, Do::CANCEL, false}, {101, Do::RESTART, false}, {102, Do::START, false}, {106, Do::START, true}}},
    {"not_before-05", 1, 100, true, true, {{100, Do::TAKE, false}, {101, Do::START, false}, {106, Do::START, true}}},
    {"not_before-06", 10, 100, true, false, {{100, Do::CANCEL, false}, {110, Do::START, false}, {120, Do::START, true}}},
    {"not_before-07", 16, 1600, true, false, {{1600, Do::CANCEL, false}, {1616, Do::START, false}, {1632, Do::START, true}}},
    {"not_before-08", 1, 100, true, false, {{101, Do::CANCEL, false}, {105, Do::START, false}, {105, Do::START, false}, {106, Do::START, true}}},
    {"not_before-09", 1, 100, false, false, {{100, Do::CANCEL, false}, {100, Do::START, false}, {103, Do::POLL, false}, {105, Do::POLL, false}, {109, Do::POLL, true}}}};
static void commandAfterWrite(const NotBefore& v) {
  const char* id = v.id; Chip chip; e::EEPROM24Cxx d; uint8_t byte = 0; e::TransferResult r;
  auto c = chip.config(v.step); if (!v.clock) c.nowMs = nullptr;
  chip.ms = v.commandDone; CHECK(d.bind(c).ok()); CHECK(d.startWrite(0, &byte, 1, false, v.clock ? 3 : 0).ok());
  if (v.commandFails) { chip.fault = e::TransportCode::TIMEOUT; chip.taken = 1; }
  CHECK(d.poll(chip.ms).is(v.commandFails ? e::Err::I2C_TIMEOUT : e::Err::IN_PROGRESS)); chip.fault = e::TransportCode::OK;
  for (const Step& step : v.steps) {
    chip.ms = step.at; const auto calls = chip.calls;
    switch (step.action) {
      case Do::CANCEL: CHECK(d.cancel().ok()); CHECK(d.takeResult(r).ok()); break;
      case Do::DEADLINE: CHECK(d.poll(step.at).is(e::Err::TIMEOUT)); CHECK(d.takeResult(r).ok()); break;
      case Do::END: d.end(); CHECK(d.takeResult(r).ok()); break;
      case Do::BIND: { const auto s = d.bind(c); CHECK(s.ok() || s.is(e::Err::BUSY)); break; }
      case Do::RESTART: CHECK(d.invalidateDeviceState().ok()); break;
      case Do::TAKE: CHECK(d.takeResult(r).ok()); break;
      case Do::START: {
        if (!d.isBound() && step.maySend) CHECK(d.bind(c).ok()); // The new binding also waits for the chip.
        const auto s = d.startRead(0, &byte, 1);
        CHECK(v.clock ? s.ok() == step.maySend : s.ok()); if (v.clock && s.ok()) CHECK(d.poll(step.at).ok());
        break;
      }
      case Do::POLL: CHECK(d.poll(step.at).is(step.maySend ? e::Err::OK : e::Err::IN_PROGRESS)); break;
    }
    CHECK(chip.calls - calls == (step.maySend ? 1U : 0U));
  }
  CHECK(chip.writes == 1);
}

static void unknownEffect(const char* id, size_t taken) {
  Chip chip; e::EEPROM24Cxx d; e::TransferResult r; const uint8_t data[4] = {1, 2, 3, 4}; uint8_t back[4] = {};
  CHECK(d.bind(chip.config()).ok()); CHECK(d.startWrite(16, data, 4).ok()); chip.fault = e::TransportCode::TIMEOUT; chip.taken = taken;
  CHECK(d.poll(0).is(e::Err::I2C_TIMEOUT)); chip.fault = e::TransportCode::OK; CHECK(d.poll(1, 9).is(e::Err::I2C_TIMEOUT));
  CHECK(d.takeResult(r).ok() && r.writeCommit == e::WriteCommit::INDETERMINATE && r.address + r.failedChunkOffset == 16 && r.failedChunkLength == 4);
  CHECK(chip.writes == 1); chip.ms = 6;
  CHECK(d.startRead(100, back, 4).ok()); CHECK(d.poll(chip.ms).ok()); CHECK(d.takeResult(r).ok());
  CHECK(d.startWrite(32, data, 1).ok()); CHECK(d.poll(chip.ms).inProgress()); chip.ms = 12; CHECK(d.poll(chip.ms).ok()); CHECK(d.takeResult(r).ok());
  CHECK(d.read(16, back, 4).ok()); for (size_t i = 0; i < 4; ++i) CHECK(back[i] == (i < taken ? data[i] : 0xFF));
  CHECK(d.startVerify(16, data, 4).ok()); CHECK(d.poll(chip.ms).is(taken == 4 ? e::Err::OK : e::Err::VERIFY_MISMATCH));
  CHECK(d.takeResult(r).ok() && r.match == (taken == 4) && (r.match || r.mismatchOffset == taken)); CHECK(chip.writes == 2);
}

// health-04 (busy answer after two failures) cannot happen here: the driver polls
// for a busy chip only after an accepted write, which clears the row. The core tests
// show that a busy answer does not count.
enum class Event { FAILED, TIMEOUT, GOOD, REFUSED, NOT_STARTED, PROBE_FAILED };
struct Health { const char* id; uint8_t limit; std::vector<Event> events; std::vector<uint8_t> row; };
static const std::vector<Health> healthCases = {
    {"health-01", 5, {Event::FAILED, Event::FAILED, Event::FAILED, Event::FAILED, Event::GOOD, Event::FAILED, Event::FAILED, Event::FAILED, Event::FAILED, Event::TIMEOUT, Event::GOOD},
        {1, 2, 3, 4, 0, 1, 2, 3, 4, 5, 0}},
    {"health-02", 5, {Event::FAILED, Event::FAILED, Event::FAILED, Event::FAILED, Event::REFUSED, Event::NOT_STARTED, Event::PROBE_FAILED, Event::FAILED},
        {1, 2, 3, 4, 4, 4, 4, 5}},
    {"health-03", 0, {Event::FAILED, Event::FAILED, Event::FAILED}, {1, 2, 3}}};
static void health(const Health& v) {
  const char* id = v.id; Chip chip; e::EEPROM24Cxx d; uint8_t byte = 0; auto c = chip.config(); c.offlineThreshold = v.limit;
  CHECK(d.bind(c).ok());
  for (size_t i = 0; i < v.events.size(); ++i) {
    const auto calls = chip.calls; const Event event = v.events[i];
    chip.fault = event == Event::GOOD ? e::TransportCode::OK : event == Event::TIMEOUT ? e::TransportCode::TIMEOUT :
        event == Event::NOT_STARTED ? e::TransportCode::NOT_STARTED : e::TransportCode::BUS_ERROR;
    const e::Status s = event == Event::REFUSED ? d.readByte(256, byte) : event == Event::PROBE_FAILED ? d.probe() : d.readByte(0, byte);
    CHECK(s.ok() == (event == Event::GOOD)); CHECK(chip.calls - calls == (event == Event::REFUSED ? 0U : 1U));
    CHECK(d.consecutiveFailures() == v.row[i]); CHECK((d.state() == e::DriverState::OFFLINE) == (v.limit != 0 && v.row[i] >= v.limit));
  }
}

// Everything that the owner of one driver can see.
static std::string visible(const e::EEPROM24Cxx& d) {
  const auto s = d.settingsSnapshot(); const auto r = d.transferSnapshot(); char text[512];
  std::snprintf(text, sizeof(text), "%d %u %s %d %u %u %u %u %u %d %d %u %d %u | %u %d %d %d %u %zu %zu %zu %zu %zu %zu %d %d %d %d\n",
      s.bound, s.capacityBytes, driverStateName(s.state), s.consecutiveFailures, s.totalSuccess, s.totalFailures, s.writeBusyPolls, s.lastOkMs,
      s.lastErrorMs, static_cast<int>(s.lastError.code), s.currentAddressKnown, s.currentAddress, s.writeCyclePending, s.writeReadyAtMs,
      r.requestId, static_cast<int>(r.kind), static_cast<int>(r.state), static_cast<int>(r.status.code), r.address, r.bytesRequested, r.bytesAccepted,
      r.bytesCompleted, r.bytesSkipped, r.bytesCompared, r.bytesVerified, static_cast<int>(r.writeCommit), static_cast<int>(r.writeStatus.code),
      static_cast<int>(r.verifyStatus.code), r.match);
  return text;
}
// One driver writes with readback, updates and reads. The other one, with other
// settings, fails, waits, expires, ends and restarts in between.
static void run(bool withGood, bool withBad, std::string& goodLog, std::string& badLog, bool& ok) {
  Chip good, bad; e::EEPROM24Cxx d, faulty; e::TransferResult r; uint8_t back[40] = {}, data[20]; const uint8_t other[8] = {};
  for (size_t i = 0; i < sizeof(data); ++i) data[i] = static_cast<uint8_t>(i * 7U + 3U);
  auto c = bad.config(10, 20); c.offlineThreshold = 1; c.i2cAddress = 0x57; c.customGeometry.capacityBytes = 128;
  ok = !withGood || (d.bind(good.config()).ok() && d.startWrite(5, data, sizeof(data), true, 500).ok());
  for (uint32_t now = 0; now < 200; ++now) {
    if (withGood) {
      good.ms = now; (void)d.poll(now); goodLog += visible(d);
      if (now == 60) ok = ok && d.takeResult(r).ok() && r.status.ok() && d.startUpdate(0, data, 16, false, 500).ok();
      if (now == 120) ok = ok && d.takeResult(r).ok() && r.status.ok() && d.startRead(0, back, sizeof(back)).ok();
    }
    if (withBad) {
      bad.ms = 1000 + now * 3U; bad.fault = now % 3U ? e::TransportCode::BUS_ERROR : e::TransportCode::OK; bad.taken = 1;
      if (now % 17U == 0) { faulty.end(); (void)faulty.takeResult(r); }
      if (!faulty.isBound()) (void)faulty.bind(c);
      (void)faulty.startWrite(now % 100U, other, 8, true, 10); (void)faulty.poll(bad.ms, 3); badLog += visible(faulty);
      if (now % 5U == 0) { (void)faulty.takeResult(r); (void)faulty.recover(); badLog += visible(faulty); }
    }
  }
  if (withGood) ok = ok && d.takeResult(r).ok() && r.status.ok() && std::memcmp(back, data, 16) == 0;
  if (withBad) ok = ok && bad.writes > 5;
}
static void twoDevices() {
  const char* id = "two devices"; bool goodOk = false, badOk = false, bothOk = false; std::string good, bad, good2, bad2;
  run(true, false, good, bad2, goodOk); CHECK(goodOk && bad2.empty()); run(false, true, good2, bad, badOk); CHECK(badOk && good2.empty());
  run(true, true, good2, bad2, bothOk); CHECK(bothOk); CHECK(good2 == good); CHECK(bad2 == bad);
}
int main() {
  for (const auto& v : deadlines) { deadline(v, false); deadline(v, true); }
  jobEnd();
  for (const auto& v : waits) waitAfterWrite(v);
  for (const auto& v : anchors) waitAnchor(v);
  for (const auto& v : notBefore) commandAfterWrite(v);
  unknownEffect("unknown_effect_memory-01", 0); unknownEffect("unknown_effect_memory-02", 2); unknownEffect("unknown_effect_memory-03", 4);
  for (const auto& v : healthCases) health(v);
  twoDevices();
  if (failures == 0) std::printf("[PASS] driver rules\n");
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
