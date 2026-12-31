// Copyright (c) 2026 THYMOS Solution s.r.o., Jan Havelka. SPDX-License-Identifier: MIT
#include "EEPROM24Cxx/EEPROM24Cxx.h"
#include <algorithm>
#include <cstring>

namespace EEPROM24Cxx {
namespace {
constexpr uint32_t HALF_RANGE = 0x80000000UL;
// 32 bits cannot tell a long gap from a time before the start. A time up to
// this much older than the start counts as the start, so a gap up to 49.7 days works.
constexpr uint32_t OLDER_TIME_MS = 60000;
uint32_t elapsedMs(uint32_t nowMs, uint32_t startMs) {
  const uint32_t elapsed = nowMs - startMs;
  return elapsed > UINT32_MAX - OLDER_TIME_MS ? 0 : elapsed;
}
bool powerOfTwo(uint32_t n) { return n != 0 && (n & (n - 1)) == 0; }
void increment(uint32_t& value) { if (value != UINT32_MAX) ++value; }
bool validClockStep(uint32_t stepMs) { return stepMs != 0 && stepMs <= MAX_CLOCK_STEP_MS; }
Status busy(BusyDetail d) { return Status::Error(Err::BUSY, "Operation or write cycle pending", static_cast<int32_t>(d)); }
Status progress() { return Status::Error(Err::IN_PROGRESS, "Transfer in progress"); }
bool writing(TransferKind k) {
  return k == TransferKind::WRITE || k == TransferKind::FILL ||
         k == TransferKind::VERIFIED_WRITE || k == TransferKind::VERIFIED_FILL ||
         k == TransferKind::UPDATE || k == TransferKind::VERIFIED_UPDATE ||
         k == TransferKind::IDENTIFICATION_WRITE || k == TransferKind::VERIFIED_IDENTIFICATION_WRITE ||
         k == TransferKind::IDENTIFICATION_LOCK;
}
bool filling(TransferKind k) {
  return k == TransferKind::FILL || k == TransferKind::VERIFIED_FILL || k == TransferKind::IDENTIFICATION_LOCK;
}
bool identification(TransferKind k) { return k >= TransferKind::IDENTIFICATION_READ; }
bool updating(TransferKind k) { return k == TransferKind::UPDATE || k == TransferKind::VERIFIED_UPDATE; }
bool verifiedWrite(TransferKind k) {
  return k == TransferKind::VERIFIED_WRITE || k == TransferKind::VERIFIED_FILL ||
         k == TransferKind::VERIFIED_UPDATE || k == TransferKind::VERIFIED_IDENTIFICATION_WRITE;
}
// The adapter refused before any traffic: no effect on the chip and no sign of its health.
bool notStarted(const TransportResult& r) {
  return r.code == TransportCode::NOT_STARTED && r.completedTxBytes == 0 && r.completedRxBytes == 0;
}
bool knownFailure(TransportCode code) {
  switch (code) {
    case TransportCode::NACK_ADDRESS: case TransportCode::NACK_DATA:
    case TransportCode::NACK_UNSPECIFIED: case TransportCode::TIMEOUT:
    case TransportCode::BUS_ERROR: case TransportCode::IO_ERROR: return true;
    default: return false;
  }
}
WriteCommit writeEvidence(const TransportResult& r, size_t prefix, size_t length) {
  const size_t expectedTx = prefix + length;
  if (notStarted(r)) return WriteCommit::NOT_COMMITTED;
  const bool validCounts = r.completedTxBytes <= expectedTx && r.completedRxBytes == 0;
  if (!validCounts) return WriteCommit::INDETERMINATE;
  if (r.code == TransportCode::OK && r.completedTxBytes == expectedTx)
    return WriteCommit::ACCEPTED;
  // Without an address ACK no byte can follow, so such a count contradicts the claim.
  const size_t provenLimit = r.code == TransportCode::NACK_ADDRESS ? 0 : prefix;
  if (knownFailure(r.code) && r.writeCommit == WriteCommit::NOT_COMMITTED && r.completedTxBytes <= provenLimit)
    return WriteCommit::NOT_COMMITTED;
  if (r.completedTxBytes == expectedTx && r.writeCommit == WriteCommit::ACCEPTED &&
      (r.code == TransportCode::TIMEOUT || r.code == TransportCode::BUS_ERROR || r.code == TransportCode::IO_ERROR))
    return WriteCommit::ACCEPTED;
  return WriteCommit::INDETERMINATE;
}
bool ownerRequestId(uint32_t id) { return id != 0 && id < AUTOMATIC_REQUEST_ID_FIRST; }
Status invalidRequestId() { return Status::Error(Err::INVALID_PARAM, "Owner request ID must be in 1..0x7FFFFFFF"); }
Status mismatchedRequest() {
  return Status::Error(Err::BUSY, "Request ID does not match retained transfer",
                       static_cast<int32_t>(BusyDetail::REQUEST_ID_MISMATCH));
}
}

Geometry geometryFor(DeviceVariant v) {
  switch (v) {
    case DeviceVariant::ZETTA_ZD24C02B: return {256, 8, 1, 0, 0, cmd::DEFAULT_WRITE_CYCLE_MS};
    case DeviceVariant::C02: return {256, 8, 1, 0, 0, 5};
    case DeviceVariant::C01: return {128, 8, 1, 0, 0, 5};
    case DeviceVariant::C04: return {512, 16, 1, 1, 0, 5};
    case DeviceVariant::C08: return {1024, 16, 1, 2, 0, 5};
    case DeviceVariant::C16: return {2048, 16, 1, 3, 0, 5};
    case DeviceVariant::C32: return {4096, 32, 2, 0, 0, 5};
    case DeviceVariant::C64: return {8192, 32, 2, 0, 0, 5};
    case DeviceVariant::C128: return {16384, 64, 2, 0, 0, 5};
    case DeviceVariant::C256: return {32768, 64, 2, 0, 0, 5};
    case DeviceVariant::C512: return {65536, 128, 2, 0, 0, 5};
    case DeviceVariant::MICROCHIP_24LC1025: return {131072, 128, 2, 1, 2, 5};
    case DeviceVariant::ST_M24M01: case DeviceVariant::ST_M24M01_D: return {131072, 256, 2, 1, 0, 5};
    case DeviceVariant::ZETTA_ZD24C32A: return {4096, 32, 2, 0, 0, 3};
    case DeviceVariant::ZETTA_ZD24C128A: return {16384, 64, 2, 0, 0, 5};
    case DeviceVariant::ZETTA_ZD24C256A: return {32768, 64, 2, 0, 0, 5}; // tWR table; page 1 says 3 ms.
    case DeviceVariant::ZETTA_ZD24C512A: return {65536, 128, 2, 0, 0, 5};
    case DeviceVariant::ZETTA_ZD24C1MA: return {131072, 256, 2, 1, 0, 5};
    default: return {0, 0, 0, 0, 0, 0};
  }
}
IdentificationPage identificationPageFor(DeviceVariant v) {
  switch (v) {
    case DeviceVariant::ZETTA_ZD24C32A: return {32, cmd::UNIQUE_ID_BYTES, false};
    case DeviceVariant::ZETTA_ZD24C128A: case DeviceVariant::ZETTA_ZD24C256A: return {64, 0, false};
    case DeviceVariant::ZETTA_ZD24C512A: return {128, 0, false};
    case DeviceVariant::ZETTA_ZD24C1MA: return {256, 0, false};
    case DeviceVariant::ST_M24M01_D: return {256, 0, true};
    default: return {0, 0, false};
  }
}
const char* variantName(DeviceVariant v) {
  switch (v) {
    case DeviceVariant::ZETTA_ZD24C02B: return "Zetta ZD24C02B";
    case DeviceVariant::C01: return "24C01";
    case DeviceVariant::C02: return "24C02";
    case DeviceVariant::C04: return "24C04";
    case DeviceVariant::C08: return "24C08";
    case DeviceVariant::C16: return "24C16";
    case DeviceVariant::C32: return "24C32";
    case DeviceVariant::C64: return "24C64";
    case DeviceVariant::C128: return "24C128";
    case DeviceVariant::C256: return "24C256";
    case DeviceVariant::C512: return "24C512";
    case DeviceVariant::MICROCHIP_24LC1025: return "Microchip 24LC1025";
    case DeviceVariant::ST_M24M01: return "ST M24M01";
    case DeviceVariant::CUSTOM: return "custom";
    case DeviceVariant::ZETTA_ZD24C32A: return "Zetta ZD24C32A";
    case DeviceVariant::ZETTA_ZD24C128A: return "Zetta ZD24C128A";
    case DeviceVariant::ZETTA_ZD24C256A: return "Zetta ZD24C256A";
    case DeviceVariant::ZETTA_ZD24C512A: return "Zetta ZD24C512A";
    case DeviceVariant::ZETTA_ZD24C1MA: return "Zetta ZD24C1MA";
    case DeviceVariant::ST_M24M01_D: return "ST M24M01-D";
    default: return "invalid";
  }
}

bool EEPROM24Cxx::active() const {
  return _result.state == TransferState::ACTIVE || _result.state == TransferState::WAITING_WRITE_CYCLE;
}
bool EEPROM24Cxx::terminal() const {
  return _result.state != TransferState::IDLE && !active();
}
Status EEPROM24Cxx::idle(const Config& clock, bool canWait) {
  if (active()) return busy(BusyDetail::TRANSFER_ACTIVE);
  if (terminal()) return busy(BusyDetail::RESULT_PENDING);
  if (_writePending && clock.nowMs) {
    // Without a binding nobody has checked this Config yet, and its step sets the wait.
    if (!validClockStep(clock.clockStepMs)) return Status::Error(Err::INVALID_CONFIG, "Invalid clock step");
    advance(clock.nowMs(clock.timeUser), clock.clockStepMs);
  }
  // Without a clock this call cannot see the end of the write cycle, so BUSY
  // could last for ever. Work that waits in poll() is taken instead.
  if (_writePending && (clock.nowMs || !canWait)) return busy(BusyDetail::WRITE_CYCLE);
  return Status::Ok();
}
Status EEPROM24Cxx::gate(bool canWait) {
  return _bound ? idle(_config, canWait) : Status::Error(Err::NOT_INITIALIZED, "No binding");
}
Status EEPROM24Cxx::bind(const Config& c) {
  const Status ready = idle(_bound ? _config : c, true);
  if (!ready.ok()) return ready;
  const Geometry g = c.variant == DeviceVariant::CUSTOM ? c.customGeometry : geometryFor(c.variant);
  if (!c.i2cWrite || !c.i2cWriteRead || c.i2cTimeoutMs < MIN_I2C_TIMEOUT_MS ||
      c.i2cTimeoutMs > MAX_I2C_TIMEOUT_MS || c.i2cAddress < cmd::MIN_ADDRESS ||
      c.i2cAddress > cmd::MAX_ADDRESS || (g.wordAddressBytes != 1 && g.wordAddressBytes != 2) ||
      !powerOfTwo(g.capacityBytes) || !powerOfTwo(g.pageSizeBytes) ||
      g.pageSizeBytes > g.capacityBytes || g.bankAddressBits > 3 ||
      g.bankAddressShift > 2 || g.bankAddressBits + g.bankAddressShift > 3 ||
      g.writeCycleMs == 0 || g.writeCycleMs > 1000 || c.writeCycleMs > 1000 ||
      (c.writeCycleMs != 0 && c.writeCycleMs < g.writeCycleMs) ||
      c.maxTxBytes <= g.wordAddressBytes || c.maxRxBytes == 0 || !validClockStep(c.clockStepMs))
    return Status::Error(Err::INVALID_CONFIG, "Invalid transport or memory geometry");
  const uint32_t bankSize = 1UL << (8U * g.wordAddressBytes);
  const uint32_t banks = (g.capacityBytes + bankSize - 1U) / bankSize;
  const uint8_t bankMask = static_cast<uint8_t>(((1U << g.bankAddressBits) - 1U) << g.bankAddressShift);
  if (banks != (1UL << g.bankAddressBits) || g.pageSizeBytes > bankSize ||
      (c.i2cAddress & bankMask) != 0)
    return Status::Error(Err::INVALID_CONFIG, "Capacity or strap address conflicts with bank bits");
  _config = c;
  _geometry = g;
  _bound = true;
  _lockSent = false; // Perhaps another chip.
  _health = {};
  _health.state = DriverState::READY;
  invalidateCurrentAddress();
  return Status::Ok();
}
Status EEPROM24Cxx::begin(const Config& c) {
  Status s = idle(_bound ? _config : c, false); // The presence check cannot wait.
  if (s.ok()) s = bind(c);
  return s.ok() ? presence(true) : s;
}
Status EEPROM24Cxx::invalidateDeviceState() {
  if (active()) return busy(BusyDetail::TRANSFER_ACTIVE);
  invalidateCurrentAddress();
  return Status::Ok();
}
void EEPROM24Cxx::end() {
  if (active()) finish(Status::Error(Err::CANCELLED, "Driver ended"), TransferState::CANCELLED);
  _bound = false;
  _config = {};
  _geometry = {};
  _health = {};
  invalidateCurrentAddress();
  // The write-cycle barrier survives end() and failed rebind attempts.
}
void EEPROM24Cxx::settleWrite() {
  _writePending = false;
  if (_pendingPointerKnown) {
    _currentAddress = _pendingPointer;
    _currentAddressKnown = true;
    _pendingPointerKnown = false;
  }
  if (active()) {
    _result.bytesCompleted += _pendingLength;
    _result.state = TransferState::ACTIVE;
  }
  _pendingLength = 0;
}
void EEPROM24Cxx::tick(uint32_t nowMs) { advance(nowMs, _config.clockStepMs); }
void EEPROM24Cxx::advance(uint32_t nowMs, uint32_t stepMs) {
  _nowMs = nowMs;
  // Both limits are kept once reached: a 32-bit time can come back into them.
  if (active() && _started && _timeoutMs && elapsedMs(nowMs, _startedAt) >= _timeoutMs) _deadlineExpired = true;
  if (!_writePending) return;
  // Without a clock the end of the write is unknown: the wait starts with the
  // next later time from the owner, not with the time taken before the write.
  if (!_writeTimed && elapsedMs(nowMs, _writeStartedAt) != 0) {
    _writeTimed = true;
    startWriteWait(nowMs, stepMs);
  }
  if (elapsedMs(nowMs, _writeStartedAt) >= _writeWaitMs) _writeElapsed = true;
  // ACK-polling jobs require a successful readiness transaction even after
  // the maximum tWR. Terminal/cancelled jobs release their barrier by time.
  if (_writeElapsed && (!active() || !_ackPolling)) settleWrite();
}
uint32_t EEPROM24Cxx::afterCallback(uint32_t fallback) const {
  return _config.nowMs ? _config.nowMs(_config.timeUser) : fallback;
}
void EEPROM24Cxx::track(const TransportResult& r, Status s, uint32_t nowMs) {
  if (notStarted(r)) return;
  if (s.ok()) {
    increment(_health.totalSuccess);
    _health.consecutiveFailures = 0;
    _health.lastOkMs = nowMs;
    _health.state = DriverState::READY;
  } else {
    invalidateCurrentAddress();
    increment(_health.totalFailures);
    if (_health.consecutiveFailures < 255) ++_health.consecutiveFailures;
    _health.lastError = s;
    _health.lastErrorMs = nowMs;
    _health.state = _config.offlineThreshold && _health.consecutiveFailures >= _config.offlineThreshold
        ? DriverState::OFFLINE : DriverState::DEGRADED;
  }
}
Status EEPROM24Cxx::transportStatus(const TransportResult& r, size_t tx, size_t rx) {
  if (r.code == TransportCode::OK) {
    return r.completedTxBytes == tx && r.completedRxBytes == rx ? Status::Ok()
        : Status::Error(Err::I2C_ERROR, "Transport completion count mismatch", r.detail);
  }
  Err e = Err::I2C_ERROR;
  switch (r.code) {
    case TransportCode::NACK_ADDRESS: e = Err::I2C_NACK_ADDR; break;
    case TransportCode::NACK_DATA: e = Err::I2C_NACK_DATA; break;
    case TransportCode::NACK_UNSPECIFIED: e = Err::I2C_NACK; break;
    case TransportCode::TIMEOUT: e = Err::I2C_TIMEOUT; break;
    case TransportCode::BUS_ERROR: e = Err::I2C_BUS; break;
    default: break;
  }
  return Status::Error(e, "I2C transaction failed", r.detail);
}
size_t EEPROM24Cxx::encode(uint32_t address, uint8_t& busAddress) {
  if (identification(_result.kind)) {
    // The lock command leaves this function only for its own transfer kind.
    const bool selected = _result.kind == TransferKind::UNIQUE_ID_READ ||
        (_result.kind == TransferKind::IDENTIFICATION_LOCK && !_verifyPhase);
    busAddress = static_cast<uint8_t>(cmd::IDENTIFICATION_ADDRESS | (_config.i2cAddress & 7U));
    _tx[0] = selected ? cmd::IDENTIFICATION_SELECT : uint8_t{0};
    _tx[1] = static_cast<uint8_t>(address);
    return 2;
  }
  const unsigned bits = 8U * _geometry.wordAddressBytes;
  busAddress = static_cast<uint8_t>(_config.i2cAddress | ((address >> bits) << _geometry.bankAddressShift));
  if (_geometry.wordAddressBytes == 2) _tx[0] = static_cast<uint8_t>(address >> 8U);
  _tx[_geometry.wordAddressBytes - 1U] = static_cast<uint8_t>(address);
  return _geometry.wordAddressBytes;
}
size_t EEPROM24Cxx::chunkLength(uint32_t address, size_t remaining, bool isWrite) const {
  const uint32_t bankSize = 1UL << (8U * _geometry.wordAddressBytes);
  size_t n = std::min(remaining, static_cast<size_t>(bankSize - (address % bankSize)));
  if (isWrite) {
    n = std::min(n, static_cast<size_t>(_geometry.pageSizeBytes - address % _geometry.pageSizeBytes));
    n = std::min(n, _config.maxTxBytes - _geometry.wordAddressBytes);
    n = std::min(n, cmd::MAX_WRITE_DATA_BYTES);
  } else {
    n = std::min(n, _config.maxRxBytes);
    n = std::min(n, cmd::MAX_READ_CHUNK);
  }
  return n;
}
Status EEPROM24Cxx::presence(bool tracked) {
  const Status g = gate(false);
  if (!g.ok()) return g;
  TransportResult r;
  size_t tx = 0, rx = 0;
  if (_config.i2cProbe) {
    r = _config.i2cProbe(_config.i2cAddress, _config.i2cTimeoutMs, _config.i2cUser);
  } else {
    uint8_t address = 0;
    tx = encode(0, address);
    rx = 1;
    r = _config.i2cWriteRead(address, _tx, tx, _rx, rx, _config.i2cTimeoutMs, _config.i2cUser);
    invalidateCurrentAddress(); // Diagnostic fallback deliberately does not seed pointer ownership.
  }
  const Status s = transportStatus(r, tx, rx);
  if (!s.ok() && !notStarted(r)) invalidateCurrentAddress();
  if (tracked) track(r, s, afterCallback(_nowMs));
  return s;
}
Status EEPROM24Cxx::probe() { return presence(false); }
Status EEPROM24Cxx::recover() { return presence(true); }
SettingsSnapshot EEPROM24Cxx::settingsSnapshot() const {
  SettingsSnapshot s;
  s.state = _health.state;
  s.consecutiveFailures = _health.consecutiveFailures;
  s.totalSuccess = _health.totalSuccess;
  s.totalFailures = _health.totalFailures;
  s.writeBusyPolls = _health.writeBusyPolls;
  s.lastOkMs = _health.lastOkMs;
  s.lastErrorMs = _health.lastErrorMs;
  s.lastError = _health.lastError;
  s.initialized = s.online = s.bound = _bound;
  s.variant = _config.variant;
  s.variantName = ::EEPROM24Cxx::variantName(_config.variant);
  s.geometry = _geometry;
  s.capacityBytes = _geometry.capacityBytes;
  s.maxAddress = _geometry.capacityBytes ? _geometry.capacityBytes - 1U : 0;
  s.pageSizeBytes = _geometry.pageSizeBytes;
  s.wordAddressBytes = _geometry.wordAddressBytes;
  s.i2cAddress = _config.i2cAddress;
  s.i2cTimeoutMs = _config.i2cTimeoutMs;
  s.writeCycleMs = _config.writeCycleMs ? _config.writeCycleMs : _geometry.writeCycleMs;
  s.maxTxBytes = _config.maxTxBytes;
  s.maxRxBytes = _config.maxRxBytes;
  s.maxWriteDataBytes = chunkLength(0, cmd::MAX_WRITE_DATA_BYTES, true);
  s.maxReadDataBytes = chunkLength(0, cmd::MAX_READ_CHUNK, false);
  s.offlineThreshold = _config.offlineThreshold;
  s.hasNowMsHook = _config.nowMs != nullptr;
  s.hasAckPolling = _config.i2cProbe != nullptr;
  s.supportsCurrentAddressRead = _config.supportsCurrentAddressRead;
  s.currentAddressKnown = _currentAddressKnown;
  s.currentAddress = _currentAddress;
  s.writeCyclePending = _writePending;
  s.writeReadyAtMs = _writeStartedAt + _writeWaitMs;
  s.transferActive = active();
  s.resultPending = terminal();
  return s;
}
void EEPROM24Cxx::invalidateCurrentAddress() {
  _currentAddressKnown = false;
  _currentAddress = 0;
  _pendingPointerKnown = false;
}
void EEPROM24Cxx::observeRead(uint32_t address, size_t length) {
  const uint32_t next = address + static_cast<uint32_t>(length);
  const uint32_t bankSize = 1UL << (8U * _geometry.wordAddressBytes);
  if (_config.variant == DeviceVariant::ZETTA_ZD24C02B) {
    _currentAddress = next % _geometry.capacityBytes;
    _currentAddressKnown = true;
  } else if (next < _geometry.capacityBytes && address / bankSize == next / bankSize) {
    _currentAddress = next;
    _currentAddressKnown = true;
  } else {
    invalidateCurrentAddress();
  }
}
Status EEPROM24Cxx::validateRead(uint32_t address, uint8_t* data, size_t length) {
  const Status ready = gate(false);
  if (!ready.ok()) return ready;
  if (length && !data) return Status::Error(Err::INVALID_PARAM, "Null read buffer");
  if (address > _geometry.capacityBytes || length > static_cast<size_t>(_geometry.capacityBytes - address))
    return Status::Error(Err::ADDRESS_OUT_OF_RANGE, "Read range exceeds selected capacity");
  return Status::Ok();
}
Status EEPROM24Cxx::validateCurrentRead(uint8_t* data, size_t length) {
  const Status ready = validateRead(_currentAddress, data, length);
  if (!ready.ok()) return ready;
  if (!_config.supportsCurrentAddressRead)
    return Status::Error(Err::UNSUPPORTED, "Transport does not support pure reads");
  if (!_currentAddressKnown)
    return Status::Error(Err::INVALID_PARAM, "Current address unknown; perform an addressed read first");
  const uint32_t bankSize = 1UL << (8U * _geometry.wordAddressBytes);
  if (length > bankSize - _currentAddress % bankSize)
    return Status::Error(Err::ADDRESS_OUT_OF_RANGE, "Current read cannot cross an address bank");
  return Status::Ok();
}
Status EEPROM24Cxx::readTransaction(uint32_t address, size_t length, bool current, uint32_t& nowMs) {
  uint8_t busAddress = 0;
  const size_t prefix = encode(address, busAddress);
  const TransportResult result = _config.i2cWriteRead(busAddress, current ? nullptr : _tx,
      current ? 0 : prefix, _rx, length, _config.i2cTimeoutMs, _config.i2cUser);
  const Status s = transportStatus(result, current ? 0 : prefix, length);
  nowMs = afterCallback(nowMs);
  track(result, s, nowMs);
  if (identification(_result.kind)) invalidateCurrentAddress(); // The page and the memory share the chip's pointer.
  else if (s.ok()) observeRead(address, length);
  return s;
}
Status EEPROM24Cxx::readChunk(uint32_t address, uint8_t* data, size_t length, bool current) {
  const Status s = readTransaction(address, length, current, _nowMs);
  if (s.ok()) std::memcpy(data, _rx, length);
  return s;
}
Status EEPROM24Cxx::readByte(uint32_t address, uint8_t& value) { return readOnce(address, &value, 1); }
Status EEPROM24Cxx::readOnce(uint32_t address, uint8_t* data, size_t length) {
  const Status ready = validateRead(address, data, length);
  if (!ready.ok()) return ready;
  if (!length || chunkLength(address, length, false) != length)
    return Status::Error(Err::INVALID_PARAM, "Read exceeds one bank/transport transaction");
  return readChunk(address, data, length, false);
}
Status EEPROM24Cxx::read(uint32_t address, uint8_t* data, size_t length) {
  const Status ready = validateRead(address, data, length);
  if (!ready.ok()) return ready;
  for (size_t offset = 0; offset < length;) {
    const uint32_t at = address + static_cast<uint32_t>(offset);
    const size_t chunk = chunkLength(at, length - offset, false);
    const Status s = readChunk(at, data + offset, chunk, false);
    if (!s.ok()) return s;
    offset += chunk;
  }
  return Status::Ok();
}
Status EEPROM24Cxx::readCurrentAddress(uint8_t* data, size_t length) {
  const Status ready = validateCurrentRead(data, length);
  if (!ready.ok()) return ready;
  for (size_t offset = 0; offset < length;) {
    const size_t chunk = chunkLength(_currentAddress, length - offset, false);
    const Status s = readChunk(_currentAddress, data + offset, chunk, true);
    if (!s.ok()) return s;
    offset += chunk;
  }
  return Status::Ok();
}
Status EEPROM24Cxx::admit(TransferKind kind, uint32_t address, size_t length, uint32_t timeoutMs) {
  Status s = gate(true);
  if (!s.ok()) return s;
  if (timeoutMs >= HALF_RANGE) return Status::Error(Err::INVALID_PARAM, "Deadline must be below 2^31 ms");
  if (timeoutMs && !_config.nowMs)
    return Status::Error(Err::INVALID_CONFIG, "Timed transfers require a post-callback nowMs hook");
  const uint32_t capacity = identification(kind) ? identificationPage().pageBytes : _geometry.capacityBytes;
  if (address > capacity || length > static_cast<size_t>(capacity - address))
    return Status::Error(Err::ADDRESS_OUT_OF_RANGE, "Range exceeds selected memory capacity");
  _result = {};
  _result.kind = kind;
  _result.state = TransferState::ACTIVE;
  _result.status = progress();
  _result.address = address;
  _result.bytesRequested = length;
  if (length && writing(kind)) _result.writeStatus = Status::Error(Err::IN_PROGRESS, "Write not attempted");
  _verifyPhase = kind == TransferKind::VERIFY;
  _updateCompared = false;
  _lockStep = 0;
  _started = false;
  _deadlineExpired = false;
  _timeoutMs = timeoutMs;
  // A write cycle that is still pending belongs to earlier work, perhaps to
  // another chip. It ends by time and adds nothing to this transfer.
  _ackPolling = false;
  _pendingLength = 0;
  if (length == 0) {
    _result.match = _verifyPhase || verifiedWrite(kind);
    finish(Status::Ok(), TransferState::SUCCEEDED);
  }
  return Status::Ok();
}
Status EEPROM24Cxx::startRead(uint32_t a, uint8_t* p, size_t n, uint32_t timeout) {
  return request(0, TransferKind::READ, a, p, nullptr, 0, n, timeout);
}
Status EEPROM24Cxx::startWrite(uint32_t a, const uint8_t* p, size_t n, bool verify, uint32_t timeout) {
  return request(0, verify ? TransferKind::VERIFIED_WRITE : TransferKind::WRITE, a, nullptr, p, 0, n, timeout);
}
Status EEPROM24Cxx::startFill(uint32_t a, uint8_t value, size_t n, bool verify, uint32_t timeout) {
  return request(0, verify ? TransferKind::VERIFIED_FILL : TransferKind::FILL, a, nullptr, nullptr, value, n, timeout);
}
Status EEPROM24Cxx::startVerify(uint32_t a, const uint8_t* p, size_t n, uint32_t timeout) {
  return request(0, TransferKind::VERIFY, a, nullptr, p, 0, n, timeout);
}
Status EEPROM24Cxx::startCurrentRead(uint8_t* p, size_t n, uint32_t timeout) {
  const Status ready = validateCurrentRead(p, n);
  return ready.ok() ? request(0, TransferKind::CURRENT_READ, _currentAddress, p, nullptr, 0, n, timeout) : ready;
}
Status EEPROM24Cxx::startUpdate(uint32_t a, const uint8_t* p, size_t n, bool verify, uint32_t timeout) {
  return request(0, verify ? TransferKind::VERIFIED_UPDATE : TransferKind::UPDATE, a, nullptr, p, 0, n, timeout);
}
uint32_t EEPROM24Cxx::allocateRequestId() {
  const uint32_t id = _nextRequestId;
  _nextRequestId = id == UINT32_MAX ? AUTOMATIC_REQUEST_ID_FIRST : id + 1U;
  return id;
}
Status EEPROM24Cxx::request(uint32_t id, TransferKind kind, uint32_t address,
                           uint8_t* data, const uint8_t* source, uint8_t value,
                           size_t length, uint32_t timeout) {
  if (length && (((kind == TransferKind::READ || kind == TransferKind::CURRENT_READ ||
        kind == TransferKind::IDENTIFICATION_READ || kind == TransferKind::UNIQUE_ID_READ) && !data) ||
      ((kind == TransferKind::VERIFY || (writing(kind) && !filling(kind))) && !source)))
    return Status::Error(Err::INVALID_PARAM, "Null transfer buffer");
  const Status s = admit(kind, address, length, timeout);
  if (s.ok()) {
    _result.requestId = id ? id : allocateRequestId();
    if (active()) {
      _readBuffer = data;
      _sourceBuffer = source;
      _fillValue = value;
    }
  }
  return s;
}
Status EEPROM24Cxx::requestRead(uint32_t id, uint32_t a, uint8_t* p, size_t n, uint32_t timeout) {
  return ownerRequestId(id) ? request(id, TransferKind::READ, a, p, nullptr, 0, n, timeout) : invalidRequestId();
}
Status EEPROM24Cxx::requestWrite(uint32_t id, uint32_t a, const uint8_t* p, size_t n, uint32_t timeout) {
  return ownerRequestId(id) ? request(id, TransferKind::WRITE, a, nullptr, p, 0, n, timeout) : invalidRequestId();
}
Status EEPROM24Cxx::requestFill(uint32_t id, uint32_t a, uint8_t value, size_t n, uint32_t timeout) {
  return ownerRequestId(id) ? request(id, TransferKind::FILL, a, nullptr, nullptr, value, n, timeout) : invalidRequestId();
}
Status EEPROM24Cxx::requestVerify(uint32_t id, uint32_t a, const uint8_t* p, size_t n, uint32_t timeout) {
  return ownerRequestId(id) ? request(id, TransferKind::VERIFY, a, nullptr, p, 0, n, timeout) : invalidRequestId();
}
Status EEPROM24Cxx::requestVerifiedWrite(uint32_t id, uint32_t a, const uint8_t* p, size_t n, uint32_t timeout) {
  return ownerRequestId(id) ? request(id, TransferKind::VERIFIED_WRITE, a, nullptr, p, 0, n, timeout) : invalidRequestId();
}
Status EEPROM24Cxx::requestVerifiedFill(uint32_t id, uint32_t a, uint8_t value, size_t n, uint32_t timeout) {
  return ownerRequestId(id) ? request(id, TransferKind::VERIFIED_FILL, a, nullptr, nullptr, value, n, timeout) : invalidRequestId();
}
Status EEPROM24Cxx::requestCurrentRead(uint32_t id, uint8_t* p, size_t n, uint32_t timeout) {
  if (!ownerRequestId(id)) return invalidRequestId();
  const Status ready = validateCurrentRead(p, n);
  return ready.ok() ? request(id, TransferKind::CURRENT_READ, _currentAddress, p, nullptr, 0, n, timeout) : ready;
}
Status EEPROM24Cxx::requestUpdate(uint32_t id, uint32_t a, const uint8_t* p, size_t n, bool verify, uint32_t timeout) {
  return ownerRequestId(id) ? request(id, verify ? TransferKind::VERIFIED_UPDATE : TransferKind::UPDATE,
      a, nullptr, p, 0, n, timeout) : invalidRequestId();
}
Status EEPROM24Cxx::requestIdentification(uint32_t id, TransferKind kind, uint32_t offset, uint8_t* data,
                                          const uint8_t* source, uint8_t value, size_t length, uint32_t timeout) {
  if (!_bound) return Status::Error(Err::NOT_INITIALIZED, "No binding");
  if (!identificationPage().pageBytes)
    return Status::Error(Err::UNSUPPORTED, "The selected part has no Identification Page");
  return request(id, kind, offset, data, source, value, length, timeout);
}
Status EEPROM24Cxx::startReadIdentificationPage(uint32_t offset, uint8_t* p, size_t n, uint32_t timeout) {
  return requestIdentification(0, TransferKind::IDENTIFICATION_READ, offset, p, nullptr, 0, n, timeout);
}
Status EEPROM24Cxx::requestReadIdentificationPage(uint32_t id, uint32_t offset, uint8_t* p, size_t n, uint32_t timeout) {
  return ownerRequestId(id) ? requestIdentification(id, TransferKind::IDENTIFICATION_READ, offset, p, nullptr, 0, n, timeout)
                            : invalidRequestId();
}
Status EEPROM24Cxx::startWriteIdentificationPage(uint32_t offset, const uint8_t* p, size_t n, bool verify, uint32_t timeout) {
  return requestIdentification(0, verify ? TransferKind::VERIFIED_IDENTIFICATION_WRITE : TransferKind::IDENTIFICATION_WRITE,
      offset, nullptr, p, 0, n, timeout);
}
Status EEPROM24Cxx::requestWriteIdentificationPage(uint32_t id, uint32_t offset, const uint8_t* p, size_t n,
                                                   bool verify, uint32_t timeout) {
  return ownerRequestId(id) ? requestIdentification(id, verify ? TransferKind::VERIFIED_IDENTIFICATION_WRITE :
      TransferKind::IDENTIFICATION_WRITE, offset, nullptr, p, 0, n, timeout) : invalidRequestId();
}
Status EEPROM24Cxx::uniqueId(uint32_t id, uint8_t* p, size_t n, uint32_t timeout) {
  if (_bound && !identificationPage().uniqueIdBytes)
    return Status::Error(Err::UNSUPPORTED, "The selected part has no unique ID");
  if (_bound && _config.maxRxBytes < cmd::UNIQUE_ID_READ_BYTES)
    return Status::Error(Err::INVALID_CONFIG, "The unique ID needs maxRxBytes of 32 or more");
  if (n != cmd::UNIQUE_ID_BYTES) return Status::Error(Err::INVALID_PARAM, "The unique ID has 8 bytes");
  return requestIdentification(id, TransferKind::UNIQUE_ID_READ, 0, p, nullptr, 0, n, timeout);
}
Status EEPROM24Cxx::startReadUniqueId(uint8_t* p, size_t n, uint32_t timeout) { return uniqueId(0, p, n, timeout); }
Status EEPROM24Cxx::requestReadUniqueId(uint32_t id, uint8_t* p, size_t n, uint32_t timeout) {
  return ownerRequestId(id) ? uniqueId(id, p, n, timeout) : invalidRequestId();
}
Status EEPROM24Cxx::lockState(uint32_t id, uint32_t timeout) {
  if (_bound && !identificationPage().lockStatusReadable)
    return Status::Error(Err::UNSUPPORTED, "No documented way to read the lock state of this part");
  return requestIdentification(id, TransferKind::IDENTIFICATION_LOCK_READ, 0, nullptr, nullptr, 0, 1, timeout);
}
Status EEPROM24Cxx::startReadIdentificationLock(uint32_t timeout) { return lockState(0, timeout); }
Status EEPROM24Cxx::requestReadIdentificationLock(uint32_t id, uint32_t timeout) {
  return ownerRequestId(id) ? lockState(id, timeout) : invalidRequestId();
}
Status EEPROM24Cxx::lockForEver(uint32_t id, PermanentLock consent, uint32_t timeout) {
  if (consent != PermanentLock::LOCK_IDENTIFICATION_PAGE_FOREVER)
    return Status::Error(Err::INVALID_PARAM, "The permanent lock needs its named consent");
  if (_bound && _lockSent)
    return Status::Error(Err::ALREADY_SENT, "The lock command already went out; read its effect");
  return requestIdentification(id, TransferKind::IDENTIFICATION_LOCK, 0, nullptr, nullptr,
      cmd::IDENTIFICATION_LOCK_DATA, 1, timeout);
}
Status EEPROM24Cxx::startLockIdentificationPagePermanently(PermanentLock consent, uint32_t timeout) {
  return lockForEver(0, consent, timeout);
}
Status EEPROM24Cxx::requestLockIdentificationPagePermanently(uint32_t id, PermanentLock consent, uint32_t timeout) {
  return ownerRequestId(id) ? lockForEver(id, consent, timeout) : invalidRequestId();
}
void EEPROM24Cxx::finish(Status s, TransferState stateValue) {
  _result.status = s;
  _result.state = stateValue;
  if (s.ok()) {
    _result.failedChunkOffset = _result.bytesRequested;
    _result.failedChunkLength = 0;
  } else if (_result.failedChunkLength == 0) {
    _result.failedChunkOffset = _verifyPhase ? _result.bytesVerified : _result.bytesCompleted;
    if (_writePending) _result.failedChunkLength = _pendingLength;
  }
  _readBuffer = nullptr;
  _sourceBuffer = nullptr;
}
Status EEPROM24Cxx::cancel() {
  if (!active()) return terminal() ? busy(BusyDetail::RESULT_PENDING) : Status::Error(Err::NO_RESULT, "No active transfer");
  finish(Status::Error(Err::CANCELLED, "Cancelled by owner"), TransferState::CANCELLED);
  return Status::Ok();
}
Status EEPROM24Cxx::cancelTransfer(uint32_t id) {
  if (_result.state != TransferState::IDLE && _result.requestId != id) return mismatchedRequest();
  return cancel();
}
Status EEPROM24Cxx::timeoutTransfer(uint32_t id) {
  if (_result.state != TransferState::IDLE && _result.requestId != id) return mismatchedRequest();
  if (!active()) return terminal() ? busy(BusyDetail::RESULT_PENDING) : Status::Error(Err::NO_RESULT, "No active transfer");
  finish(Status::Error(Err::TIMEOUT, "Timed out by owner"), TransferState::TIMED_OUT);
  return Status::Ok();
}
Status EEPROM24Cxx::takeResult(TransferResult& r) {
  if (!terminal()) return Status::Error(Err::NO_RESULT, "No terminal result");
  r = _result;
  _result = {};
  return Status::Ok();
}
Status EEPROM24Cxx::takeTransferResult(uint32_t id, TransferResult& result) {
  if (_result.state != TransferState::IDLE && _result.requestId != id) return mismatchedRequest();
  return takeResult(result);
}
Status EEPROM24Cxx::pollTransfer(uint32_t id, uint32_t nowMs, size_t maxTransactions) {
  if (_result.state == TransferState::IDLE) return Status::Error(Err::NO_RESULT, "No transfer");
  if (_result.requestId != id) return mismatchedRequest();
  return poll(nowMs, maxTransactions);
}

// Rounded up to steps of the clock that gave nowMs, plus one: the first step can
// be almost over. A later start with a finer clock keeps the longer wait.
void EEPROM24Cxx::startWriteWait(uint32_t nowMs, uint32_t stepMs) {
  _writeStartedAt = nowMs;
  _writeWaitMs = std::max(_writeWaitMs, ((_writeCycleMs + stepMs - 1U) / stepMs + 1U) * stepMs);
}
void EEPROM24Cxx::awaitWriteCycle(uint8_t busAddress, uint32_t nowMs) {
  _writePending = true;
  // The page answers at its own address only on some parts, the memory on all.
  _writeAddress = identification(_result.kind) ? _config.i2cAddress : busAddress;
  _ackPolling = _config.i2cProbe != nullptr;
  _writeCycleMs = _config.writeCycleMs ? _config.writeCycleMs : _geometry.writeCycleMs;
  _writeWaitMs = 0;
  startWriteWait(nowMs, _config.clockStepMs);
  _writeTimed = _config.nowMs != nullptr; // Without a clock nowMs is older than the write.
  _writeElapsed = false;
}
// The chip answers the data byte of a page write with ACK if the page is open and
// with NoAck if it is locked. The repeated START then drops the write. The byte is
// the one that the page already holds: nothing changes even if a STOP slips in.
// Only records what the chip showed. poll() ends the job, so its deadline counts.
void EEPROM24Cxx::checkLock(uint32_t& nowMs) {
  IdentificationLock found = IdentificationLock::LOCKED;
  Status s;
  if (_lockStep == 1) {
    uint8_t busAddress = 0;
    const size_t prefix = encode(0, busAddress);
    _tx[prefix] = _lockByte;
    const TransportResult r = _config.i2cWriteRead(busAddress, _tx, prefix + 1U, _rx, 1, _config.i2cTimeoutMs, _config.i2cUser);
    nowMs = afterCallback(nowMs);
    // An answer only if exactly this byte was refused. A NACK before it says nothing about the page.
    if (r.code == TransportCode::NACK_DATA && r.completedTxBytes == prefix && r.completedRxBytes == 0) {
      _lockStep = 2; // The next read shows that the chip is still there.
      return;
    }
    s = transportStatus(r, prefix + 1U, 1);
    track(r, s, nowMs);
    if (!s.ok() && !notStarted(r)) awaitWriteCycle(busAddress, nowMs);
    found = IdentificationLock::UNLOCKED;
  } else s = readTransaction(0, 1, false, nowMs);
  if (s.ok() && _lockStep == 0) {
    _lockByte = _rx[0];
    _lockStep = 1;
  } else if (s.ok()) {
    _result.identificationLock = found;
    if (found == IdentificationLock::UNLOCKED) _lockSent = false;
    if (!_verifyPhase) _result.bytesCompleted = 1;
    else if (found == IdentificationLock::LOCKED) _result.bytesVerified = 1;
    else s = Status::Error(Err::VERIFY_MISMATCH, "The chip took the lock command, but the page is still open");
  }
  if (_verifyPhase) {
    _result.verificationAttempted = true;
    _result.verifyStatus = s;
  }
  if (!s.ok()) {
    _result.failedChunkLength = 1;
    finish(s, TransferState::FAILED);
  }
}

Status EEPROM24Cxx::poll(uint32_t nowMs, size_t maxTransactions) {
  tick(nowMs);
  if (terminal()) return _result.status;
  if (!active()) return Status::Error(Err::NO_RESULT, "No active transfer");
  if (!_started) { _started = true; _startedAt = nowMs; }
  size_t calls = 0;
  while (active()) {
    tick(nowMs);
    if (_deadlineExpired) {
      finish(Status::Error(Err::TIMEOUT, "Owner transfer deadline expired"), TransferState::TIMED_OUT);
      break;
    }
    if (_writePending) {
      if (!_ackPolling || calls == maxTransactions) break;
      const TransportResult r = _config.i2cProbe(_writeAddress, _config.i2cTimeoutMs, _config.i2cUser);
      ++calls;
      nowMs = afterCallback(nowMs);
      const Status s = transportStatus(r, 0, 0);
      // The chip answers during the callback, which can return after tWR. Only
      // a probe that starts after tWR can show that the chip is missing, so
      // _writeElapsed must still hold the state from before the probe.
      if (r.code == TransportCode::NACK_ADDRESS && r.completedTxBytes == 0 &&
          r.completedRxBytes == 0 && !_writeElapsed) {
        increment(_health.writeBusyPolls);
        tick(nowMs);
        if (_deadlineExpired)
          finish(Status::Error(Err::TIMEOUT, "Owner transfer deadline expired"), TransferState::TIMED_OUT);
        break; // Never spin on a busy EEPROM inside one poll call.
      }
      track(r, s, nowMs);
      if (!s.ok()) {
        finish(s, TransferState::FAILED);
        break;
      }
      settleWrite();
      continue;
    }
    const bool locking = _result.kind == TransferKind::IDENTIFICATION_LOCK;
    size_t offset = _verifyPhase ? _result.bytesVerified : _result.bytesCompleted;
    if (offset == _result.bytesRequested) {
      if (!_verifyPhase && (verifiedWrite(_result.kind) || (locking && identificationPage().lockStatusReadable))) {
        _verifyPhase = true;
        continue;
      }
      if (_verifyPhase) {
        _result.match = true;
        if (writing(_result.kind)) _result.writeCommit = WriteCommit::VERIFIED;
      }
      finish(Status::Ok(), TransferState::SUCCEEDED);
      break;
    }
    if (calls == maxTransactions) break;
    if (_result.kind == TransferKind::IDENTIFICATION_LOCK_READ || (locking && _verifyPhase)) {
      checkLock(nowMs);
      ++calls;
      continue;
    }
    const uint32_t address = _result.address + static_cast<uint32_t>(offset);
    const bool isWrite = writing(_result.kind) && !_verifyPhase;
    size_t n = chunkLength(address, _result.bytesRequested - offset, isWrite);
    if (isWrite && updating(_result.kind)) n = chunkLength(address, n, false);
    if (isWrite && updating(_result.kind) && !_updateCompared) {
      const Status s = readTransaction(address, n, false, nowMs);
      ++calls;
      _result.comparisonAttempted = true;
      _result.compareStatus = s;
      if (!s.ok()) {
        _result.failedChunkOffset = offset;
        _result.failedChunkLength = n;
        finish(s, TransferState::FAILED);
        break;
      }
      _result.bytesCompared += n;
      if (std::memcmp(_rx, _sourceBuffer + offset, n) == 0) {
        _result.bytesSkipped += n;
        _result.bytesCompleted += n;
        if (_result.bytesSkipped == _result.bytesRequested)
          _result.writeStatus = Status::Ok(); // Every chunk matched, also if the deadline ends the job now.
      } else _updateCompared = true;
      continue;
    }
    if (isWrite) {
      uint8_t busAddress = 0;
      const size_t prefix = encode(address, busAddress);
      if (filling(_result.kind)) std::memset(_tx + prefix, _fillValue, n);
      else std::memcpy(_tx + prefix, _sourceBuffer + offset, n);
      invalidateCurrentAddress();
      if (locking) _lockSent = true; // Before the bus: a lost answer must not lead to a second lock command.
      const TransportResult r = _config.i2cWrite(busAddress, _tx, prefix + n, _config.i2cTimeoutMs, _config.i2cUser);
      ++calls;
      nowMs = afterCallback(nowMs);
      const Status s = transportStatus(r, prefix + n, 0);
      track(r, s, nowMs);
      _updateCompared = false;
      const WriteCommit commit = writeEvidence(r, prefix, n);
      _result.lastChunkCommit = commit;
      _result.writeCommit = commit == WriteCommit::NOT_COMMITTED && _result.bytesAccepted > 0
          ? WriteCommit::ACCEPTED : commit;
      _result.writeStatus = s;
      if (commit == WriteCommit::ACCEPTED) _result.bytesAccepted += n;
      // The lock did not go out, or a data byte that a locked page would refuse was taken.
      if (locking ? commit == WriteCommit::NOT_COMMITTED : identification(_result.kind) && commit == WriteCommit::ACCEPTED)
        _lockSent = false;
      if (commit != WriteCommit::NOT_COMMITTED) {
        awaitWriteCycle(busAddress, nowMs);
        if (commit == WriteCommit::ACCEPTED) _pendingLength = n;
        _result.state = TransferState::WAITING_WRITE_CYCLE;
        if (s.ok() && _config.variant == DeviceVariant::ZETTA_ZD24C02B) {
          _pendingPointer = address - address % _geometry.pageSizeBytes +
              (address + static_cast<uint32_t>(n)) % _geometry.pageSizeBytes;
          _pendingPointerKnown = true;
        }
      }
      if (!s.ok()) {
        _result.failedChunkOffset = offset;
        _result.failedChunkLength = n;
        finish(s, TransferState::FAILED);
        break;
      }
    } else {
      const bool current = _result.kind == TransferKind::CURRENT_READ;
      if (current && (!_currentAddressKnown || _currentAddress != address)) {
        _result.failedChunkOffset = offset;
        _result.failedChunkLength = n;
        finish(Status::Error(Err::INVALID_PARAM, "Current pointer invalidated during transfer"), TransferState::FAILED);
        break;
      }
      const size_t wire = _result.kind == TransferKind::UNIQUE_ID_READ ? cmd::UNIQUE_ID_READ_BYTES : n;
      const Status s = readTransaction(address, wire, current, nowMs);
      ++calls;
      if (_verifyPhase) {
        _result.verificationAttempted = true;
        _result.verifyStatus = s;
      }
      if (!s.ok()) {
        _result.failedChunkOffset = offset;
        _result.failedChunkLength = n;
        finish(s, TransferState::FAILED);
        break;
      }
      if (_verifyPhase) {
        for (size_t i = 0; i < n; ++i) {
          const uint8_t expected = filling(_result.kind) ? _fillValue : _sourceBuffer[offset + i];
          if (_rx[i] != expected) {
            _result.mismatchOffset = offset + i;
            _result.expected = expected;
            _result.actual = _rx[i];
            _result.failedChunkOffset = offset + i;
            _result.failedChunkLength = 1;
            _result.verifyStatus = Status::Error(Err::VERIFY_MISMATCH,
                "Readback differs; check WP, geometry and ownership", static_cast<int32_t>(offset + i));
            finish(_result.verifyStatus, TransferState::FAILED);
            break;
          }
          ++_result.bytesVerified;
          if (_result.kind == TransferKind::VERIFY) ++_result.bytesCompleted;
        }
      } else {
        std::memcpy(_readBuffer + offset, _rx, n);
        _result.bytesCompleted += n;
      }
    }
  }
  return active() ? progress() : _result.status;
}
} // namespace EEPROM24Cxx
