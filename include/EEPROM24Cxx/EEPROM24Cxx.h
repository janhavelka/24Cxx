// Copyright (c) 2026 THYMOS Solution s.r.o., Jan Havelka. SPDX-License-Identifier: MIT
/// @file EEPROM24Cxx.h
/// @brief Cooperative 24Cxx I2C EEPROM driver.
#pragma once
#include "EEPROM24Cxx/Config.h"
#include "EEPROM24Cxx/Version.h"

/// @brief Framework-neutral 24Cxx I2C EEPROM driver, types and helpers.
namespace EEPROM24Cxx {
/// @brief Bus-silent copy of binding, layout, health and transfer state.
///
/// Layout and transport fields describe the selected configuration only while
/// bound; they never establish the identity of the physical chip.
struct SettingsSnapshot {
  bool bound = false; ///< A valid configuration is bound.
  bool initialized = false; ///< Alias of bound.
  bool online = false; ///< Bound; diagnostic health never prevents owner-directed I/O.
  DriverState state = DriverState::UNINIT; ///< Passive transport health.
  DeviceVariant variant = DeviceVariant::ZETTA_ZD24C02B; ///< Configured layout preset.
  const char* variantName = "Zetta ZD24C02B"; ///< Static name of the configured preset.
  Geometry geometry = {}; ///< Active memory layout.
  uint32_t capacityBytes = 256; ///< Active capacity in bytes.
  uint32_t maxAddress = 255; ///< Highest valid memory address.
  uint16_t pageSizeBytes = 8; ///< Write page size.
  uint8_t wordAddressBytes = 1; ///< Pointer bytes per access.
  uint8_t i2cAddress = cmd::DEFAULT_ADDRESS; ///< Configured strap/base address.
  uint32_t i2cTimeoutMs = 0; ///< Per-callback timeout.
  uint32_t writeCycleMs = 5; ///< Effective tWR: the Config override or the layout value.
  size_t maxTxBytes = 0; ///< Configured transaction TX limit, including the pointer.
  size_t maxRxBytes = 0; ///< Configured transaction RX limit.
  size_t maxWriteDataBytes = 0; ///< Effective data bytes per write transaction.
  size_t maxReadDataBytes = 0; ///< Effective data bytes per read transaction.
  uint8_t offlineThreshold = 0; ///< Consecutive failures that report OFFLINE; 0 disables.
  uint8_t consecutiveFailures = 0; ///< Current tracked failure streak, saturating at 255.
  uint32_t totalSuccess = 0; ///< Tracked successful transactions, saturating.
  uint32_t totalFailures = 0; ///< Tracked failed transactions, saturating.
  uint32_t writeBusyPolls = 0; ///< Expected address NACKs excluded from failures.
  uint32_t lastOkMs = 0; ///< Time of the latest tracked success.
  uint32_t lastErrorMs = 0; ///< Time of the latest tracked failure.
  Status lastError = Status::Ok(); ///< Latest tracked failure; survives later successes.
  bool hasNowMsHook = false; ///< Config::nowMs is set.
  bool hasAckPolling = false; ///< Config::i2cProbe is set.
  bool supportsCurrentAddressRead = false; ///< Pure current-address reads are enabled.
  bool currentAddressKnown = false; ///< The chip's internal read pointer is tracked.
  uint32_t currentAddress = 0; ///< Next read address; meaningful only while known.
  bool writeCyclePending = false; ///< A physical write-cycle barrier blocks new work.

  /// Wrapping millisecond deadline for the timed write wait, meaningful only
  /// while writeCyclePending. An active ACK-polling write can finish earlier
  /// on ACK and still requires an ACK if this deadline has passed. Without a
  /// clock hook it is only the earliest possible value until the driver gets
  /// its first time after the write.
  uint32_t writeReadyAtMs = 0;
  bool transferActive = false; ///< A transfer is ACTIVE or WAITING_WRITE_CYCLE.
  bool resultPending = false; ///< A terminal result awaits takeResult().
};

/// @brief Cooperative 24Cxx EEPROM driver.
///
/// Non-owning, allocation-free driver. One owner/task must serialize every
/// method and all access to the same physical memory. The application owns bus
/// initialization, clock, pins, locking, WP and recovery. The driver accesses
/// the main array, and the Identification Page only through the calls that name
/// it. It never auto-detects the part.
///
/// Bind, admission, cancellation, result consumption and teardown are bus
/// silent. poll() performs at most a bounded number of transport callbacks.
/// begin(), probe(), recover() and the synchronous read helpers perform their
/// transactions before returning. One transfer is retained at a time: new work
/// is rejected with BUSY while a transfer is active, its terminal result is
/// unconsumed, or a write cycle is pending.
///
/// STOP after a write starts the chip's write cycle. The driver keeps that
/// barrier through failure, cancellation, owner timeout and end(), and never
/// replays a write automatically. Accepted bytes are acknowledged by the
/// transport, completed bytes have finished their write cycle, and verified
/// bytes were observed equal by readback.
///
/// A new object, also after a restart of the host, does not know a write cycle
/// that another object started. Wait the chip's maximum tWR first.
///
/// Calls that write to the chip. No other call does. The driver asks no
/// question, the application decides.
///
/// | Call | Writes | Effect | Undo |
/// | --- | --- | --- | --- |
/// | startWrite, requestWrite, requestVerifiedWrite | Main memory | Stays without power | Write the old bytes again |
/// | startFill, requestFill, requestVerifiedFill | Main memory | Stays without power | Write the old bytes again |
/// | startUpdate, requestUpdate | Main memory, only chunks that differ | Stays without power | Write the old bytes again |
/// | startWriteIdentificationPage, requestWriteIdentificationPage | Identification Page | Stays without power | Write the old bytes again, only before the lock |
/// | startLockIdentificationPagePermanently, requestLockIdentificationPagePermanently | Lock of the Identification Page | PERMANENT | Never |
///
/// In BlockingMemory the methods whose names begin with write, fill or update,
/// and lockIdentificationPagePermanently, do the same. A read of the lock state
/// offers one byte to the page, but breaks off before the chip stores it.
///
/// Limits: the WP pin can stop every write in the table without an error. The
/// address, page and length are checked against the selected Geometry only.
/// Wear: one write cycle per chunk, also if the bytes are equal (update skips
/// equal chunks). The data sheets name 1,000,000 cycles at 25 degrees Celsius,
/// less when hot. Microchip counts per page, not per byte: a single byte wears
/// its whole page.
class EEPROM24Cxx {
public:
  /// @brief Construct an unbound driver.
  EEPROM24Cxx() = default;
  EEPROM24Cxx(const EEPROM24Cxx&) = delete;
  EEPROM24Cxx& operator=(const EEPROM24Cxx&) = delete;
  EEPROM24Cxx(EEPROM24Cxx&&) = delete;
  EEPROM24Cxx& operator=(EEPROM24Cxx&&) = delete;
  /// @brief Validate and store a configuration without bus traffic.
  ///
  /// Bus silent; invalid config preserves binding. Pending work and results
  /// reject rebinding. So does a write cycle, if a clock can tell its end: the
  /// clock of the current binding, after end() the one in @p config. Without a
  /// clock the new binding is taken and its first transfer waits in poll().
  /// While a write cycle is pending, the clock in @p config must count from the
  /// same zero point as the times given before.
  /// Success resets passive health and logical state.
  /// Binding selects a layout; it does not identify the chip.
  /// @param config Configuration to copy.
  /// @return Ok; BUSY with a BusyDetail while work, a result or a write cycle
  ///         is pending; INVALID_CONFIG for rejected callbacks, timeout,
  ///         address, layout, clock step or limits.
  Status bind(const Config& config);
  /// @brief Bind, then run one tracked presence check.
  ///
  /// Bind, then one tracked nondestructive presence transaction. An I2C failure
  /// preserves the valid binding so the owner can diagnose/recover later.
  /// The check uses Config::i2cProbe when set, otherwise a one-byte read at
  /// address 0 that does not seed current-address tracking. It writes nothing.
  /// An answer proves only that a chip is there: 24Cxx chips have no identity
  /// to read, so a wrong type or size stays unseen.
  /// Without a clock hook a pending write cycle gives BUSY and changes nothing
  /// until tick() or poll() brings the time.
  /// @param config Configuration to copy.
  /// @return bind() failure, or the presence transaction status.
  Status begin(const Config& config);
  /// @brief Alias of begin().
  /// @param config Configuration to copy.
  /// @return Same as begin().
  Status init(const Config& config) { return begin(config); }
  /// @brief Release the binding without bus traffic.
  ///
  /// Cancels an active transfer and retains its terminal result for
  /// takeResult(). Releases callbacks, configuration, health and pointer
  /// knowledge. A pending write-cycle barrier survives until it elapses.
  void end();
  /// @brief Alias of end().
  void unbind() { end(); }
  /// @brief Record the current time without bus traffic.
  ///
  /// Time bookkeeping only; no bus or health changes. It releases an elapsed
  /// write-cycle barrier, but an active ACK-polling write still needs poll()
  /// for its final readiness check.
  /// @param nowMs Current time in the Config::nowMs domain.
  void tick(uint32_t nowMs);
  /// @brief Run one untracked presence check.
  ///
  /// Untracked presence check; does not establish identity/capacity. Uses the
  /// same transaction as begin() and leaves health unchanged.
  /// @return Transport status; NOT_INITIALIZED or BUSY when gated.
  Status probe();
  /// @brief Run one tracked presence check.
  ///
  /// One tracked presence check; no reset, retries or configuration writes.
  /// It ends with the same binding and unchanged memory, and proves only that
  /// a chip answers. Bus repair stays with the application.
  /// @return Transport status; NOT_INITIALIZED or BUSY when gated.
  Status recover();
  /// @brief Alias of isBound().
  /// @return True while a configuration is bound.
  bool isInitialized() const { return _bound; }
  /// @brief Report whether a configuration is bound.
  /// @return True while a configuration is bound.
  bool isBound() const { return _bound; }
  /// @brief MB85RC-compatible binding shorthand, including DEGRADED/OFFLINE.
  ///
  /// Inspect state() for passive transport health; neither gates owner work.
  /// @return True while a configuration is bound.
  bool isOnline() const { return _bound; }
  /// @brief Return passive transport health.
  /// @return Current DriverState.
  DriverState state() const { return _health.state; }
  /// @brief Alias of state().
  /// @return Current DriverState.
  DriverState driverState() const { return state(); }
  /// @brief Return the cached configuration.
  ///
  /// Callback contexts remain owned by the application. A default Config is
  /// returned while unbound.
  /// @return Reference to the stored copy.
  const Config& getConfig() const { return _config; }
  /// @brief Capture binding, layout, health and transfer state.
  ///
  /// Bus-silent diagnostics; geometry fields describe a selected layout only
  /// while bound, and never establish the identity of the physical chip.
  /// @return Snapshot by value.
  SettingsSnapshot settingsSnapshot() const;
  /// @brief Alias of settingsSnapshot().
  /// @return Snapshot by value.
  SettingsSnapshot getSettings() const { return settingsSnapshot(); }
  /// @brief Alias of settingsSnapshot().
  /// @return Snapshot by value.
  SettingsSnapshot getSettingsSnapshot() const { return settingsSnapshot(); }
  /// @brief Copy settingsSnapshot() into an output.
  /// @param out Receives the snapshot.
  /// @return Always Ok.
  Status getSettings(SettingsSnapshot& out) const {
    out = settingsSnapshot();
    return Status::Ok();
  }
  /// @brief Return the active capacity.
  /// @return Capacity in bytes; zero when unbound (inspect isBound()).
  uint32_t capacityBytes() const { return _bound ? _geometry.capacityBytes : 0; }
  /// @brief Return the highest valid memory address.
  /// @return capacityBytes() - 1; zero when unbound.
  uint32_t maxAddress() const { return _bound ? _geometry.capacityBytes - 1U : 0; }
  /// @brief Return the configured layout name.
  /// @return Static name, or "unbound".
  const char* variantName() const {
    return _bound ? ::EEPROM24Cxx::variantName(_config.variant) : "unbound";
  }
  /// @brief Return the largest data length of one write transaction.
  ///
  /// The minimum of page size, bank size, Config::maxTxBytes minus the
  /// pointer and cmd::MAX_WRITE_DATA_BYTES.
  /// @return Bytes; zero when unbound.
  size_t maxWriteDataBytes() const { return _bound ? chunkLength(0, cmd::MAX_WRITE_DATA_BYTES, true) : 0; }
  /// @brief Return the largest data length of one read transaction.
  ///
  /// The minimum of bank size, Config::maxRxBytes and cmd::MAX_READ_CHUNK.
  /// @return Bytes; zero when unbound.
  size_t maxReadDataBytes() const { return _bound ? chunkLength(0, cmd::MAX_READ_CHUNK, false) : 0; }
  /// @brief Return the Identification Page of the selected part.
  /// @return Page data; all zero when unbound or when the part has no such page.
  IdentificationPage identificationPage() const {
    return _bound ? identificationPageFor(_config.variant) : IdentificationPage{};
  }
  /// @brief Return the active write page size.
  /// @return Bytes; zero when unbound.
  uint16_t pageSizeBytes() const { return _bound ? _geometry.pageSizeBytes : 0; }
  /// @brief Return the bytes from an address to the end of its write page.
  /// @param address Memory address.
  /// @return Bytes; zero when unbound or the address is out of range.
  size_t pageRemaining(uint32_t address) const {
    return _bound && address < _geometry.capacityBytes ? _geometry.pageSizeBytes - address % _geometry.pageSizeBytes : 0;
  }
  /// @brief Report whether the chip's internal read pointer is tracked.
  /// @return True when currentAddress() is known. Current-address reads also
  ///         require Config::supportsCurrentAddressRead and an idle driver.
  bool currentAddressKnown() const { return _currentAddressKnown; }
  /// @brief Return the tracked internal read pointer.
  /// @return Next read address; meaningful only while currentAddressKnown().
  uint32_t currentAddress() const { return _currentAddress; }
  /// @brief Forget the tracked internal read pointer.
  ///
  /// Bus silent. Call after external chip access, bus recovery or power loss.
  /// Also discards a pending write's candidate pointer, without clearing tWR.
  void invalidateCurrentAddress();
  /// @brief Tell the driver that the chip may have restarted.
  ///
  /// Bus silent. Call after a power loss of the chip, a bus recovery or access
  /// by another bus owner. The driver then trusts nothing that it knew about
  /// the chip's volatile state, which is the internal read pointer. Memory
  /// contents stay. A pending write cycle is not shortened.
  /// @return Ok; BUSY (TRANSFER_ACTIVE) while a transfer runs, which changes nothing.
  Status invalidateDeviceState();
  /// @brief Return the time of the latest tracked success.
  ///
  /// Passive per-binding telemetry, reset by successful bind()/end(). Counts
  /// saturate. lastError survives tracked successes. Expected busy ACK polls,
  /// validation and logical/content failures do not increment totalFailures.
  /// @return Milliseconds in the Config::nowMs or poll() domain.
  uint32_t lastOkMs() const { return _health.lastOkMs; }
  /// @brief Return the time of the latest tracked failure.
  /// @return Milliseconds in the Config::nowMs or poll() domain.
  uint32_t lastErrorMs() const { return _health.lastErrorMs; }
  /// @brief Return the latest tracked transport failure.
  /// @return Failure status; Ok if none occurred since bind().
  Status lastError() const { return _health.lastError; }
  /// @brief Return the current tracked failure streak.
  /// @return Consecutive failures, saturating at 255.
  uint8_t consecutiveFailures() const { return _health.consecutiveFailures; }
  /// @brief Return the tracked transport failure count.
  /// @return Failures since bind(), saturating.
  uint32_t totalFailures() const { return _health.totalFailures; }
  /// @brief Return the tracked transport success count.
  /// @return Successes since bind(), saturating.
  uint32_t totalSuccess() const { return _health.totalSuccess; }
  /// @brief Return the expected busy NACKs seen while ACK polling.
  /// @return Busy polls since bind(), saturating; never counted as failures.
  uint32_t writeBusyPolls() const { return _health.writeBusyPolls; }

  /// @brief Synchronously read one byte with one transaction.
  ///
  /// Synchronous compatibility reads, tracked by health. readByte/readOnce
  /// perform at most one callback; read loops over bounded bank/RX chunks.
  /// All obey active/result/write-cycle gates. No wait, retries or allocation.
  /// Without a clock hook they answer BUSY after a write until tick() or poll()
  /// brings the time.
  /// Failed chunks leave output untouched; read may expose an earlier prefix.
  /// Zero length is allowed for read; readOnce requires 1..maxReadDataBytes()
  /// and cannot cross a bank boundary. Use startRead for owner-paced work.
  /// @param address Memory address.
  /// @param value Receives the byte; unchanged on failure.
  /// @return Ok, a validation or gate status, or the transport status.
  Status readByte(uint32_t address, uint8_t& value);
  /// @brief Synchronously read a range with exactly one transaction.
  /// @param address First memory address.
  /// @param data Destination buffer.
  /// @param length Bytes, 1..maxReadDataBytes(), within one bank.
  /// @return Ok; INVALID_PARAM when the range needs more than one transaction;
  ///         otherwise a validation, gate or transport status.
  Status readOnce(uint32_t address, uint8_t* data, size_t length);
  /// @brief Synchronously read a range in bounded chunks.
  ///
  /// Blocks for one transaction per chunk of at most maxReadDataBytes(), split
  /// again at bank limits. Longest time: number of chunks times the longest
  /// time of one i2cWriteRead callback. Use startRead() for owner-paced work.
  /// @param address First memory address.
  /// @param data Destination buffer; on failure it may hold an earlier prefix.
  /// @param length Bytes; zero performs no transaction.
  /// @return Ok, a validation or gate status, or the first transport failure.
  Status read(uint32_t address, uint8_t* data, size_t length);
  /// @brief Synchronously read from the tracked internal pointer.
  ///
  /// Pure current-address reads require transport opt-in and a known pointer.
  /// These synchronous helpers split at RX limits, never wrap or cross banks.
  /// The exact Zetta preset tracks read array wrap and write page wrap; other
  /// presets track only read positions that remain within the same bank.
  /// Longest time as read(): one callback per chunk of maxReadDataBytes().
  /// @param data Destination buffer.
  /// @param length Bytes, not crossing the current bank.
  /// @return Ok; UNSUPPORTED without opt-in; INVALID_PARAM without a known
  ///         pointer; ADDRESS_OUT_OF_RANGE when crossing a bank; otherwise a
  ///         gate or transport status.
  Status readCurrentAddress(uint8_t* data, size_t length);
  /// @brief Synchronously read one byte from the tracked internal pointer.
  /// @param value Receives the byte; unchanged on failure.
  /// @return Same as readCurrentAddress(uint8_t*, size_t).
  Status readCurrentAddress(uint8_t& value) { return readCurrentAddress(&value, 1); }

  /// @brief Admit an addressed read.
  ///
  /// Admission is bus silent; Ok means queued, not completed. Buffers remain
  /// borrowed through terminal completion/cancel/end and must not be mutated.
  /// Zero length is valid at an address <= capacity and immediately succeeds;
  /// its terminal result must still be taken.
  /// timeoutMs=0 disables the logical deadline; otherwise < 2^31 milliseconds
  /// and Config::nowMs is required. Deadlines start on first poll and are checked
  /// after callbacks; one callback may exceed the logical deadline by its own
  /// bounded transport timeout. An expired deadline stays expired. The driver
  /// sees it if the next poll() or tick() comes at most 49.7 days (4294907295 ms)
  /// after the start. A time up to 60 s older than the start counts as zero.
  /// A write cycle of earlier work gives BUSY while the clock hook shows that it
  /// is still running. Without a clock hook the transfer is taken and waits in
  /// poll(); only current-address reads answer BUSY, because the chip's pointer
  /// is not known before the write cycle ends.
  /// The same admission rules apply to every start* and request* method.
  /// @param address First memory address.
  /// @param data Destination buffer, borrowed until the transfer is terminal.
  /// @param length Bytes to read.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted, not completed; INVALID_PARAM, INVALID_CONFIG,
  ///         NOT_INITIALIZED, BUSY or ADDRESS_OUT_OF_RANGE otherwise.
  Status startRead(uint32_t address, uint8_t* data, size_t length, uint32_t timeoutMs = 0);
  /// @brief Admit a write, optionally followed by a full readback.
  ///
  /// Writes split at page, bank and transport limits. Each accepted chunk waits
  /// out its write cycle before the next chunk.
  /// @param address First memory address.
  /// @param data Source bytes, borrowed and unchanged until terminal.
  /// @param length Bytes to write.
  /// @param verify True to read back the whole range after programming.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted, not completed; INVALID_PARAM, INVALID_CONFIG,
  ///         NOT_INITIALIZED, BUSY or ADDRESS_OUT_OF_RANGE otherwise.
  Status startWrite(uint32_t address, const uint8_t* data, size_t length,
                    bool verify = false, uint32_t timeoutMs = 0);
  /// @brief Admit a fill with one byte value, optionally verified.
  /// @param address First memory address.
  /// @param value Byte written to every address in the range.
  /// @param length Bytes to fill.
  /// @param verify True to read back the whole range after programming.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted, not completed; INVALID_PARAM, INVALID_CONFIG,
  ///         NOT_INITIALIZED, BUSY or ADDRESS_OUT_OF_RANGE otherwise.
  Status startFill(uint32_t address, uint8_t value, size_t length,
                   bool verify = false, uint32_t timeoutMs = 0);
  /// @brief Admit a readback comparison against expected bytes; no write.
  /// @param address First memory address.
  /// @param data Expected bytes, borrowed and unchanged until terminal.
  /// @param length Bytes to compare.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted, not completed; INVALID_PARAM, INVALID_CONFIG,
  ///         NOT_INITIALIZED, BUSY or ADDRESS_OUT_OF_RANGE otherwise.
  Status startVerify(uint32_t address, const uint8_t* data, size_t length, uint32_t timeoutMs = 0);
  /// @brief Admit a pure read from the tracked internal pointer.
  ///
  /// Requires Config::supportsCurrentAddressRead and a known pointer, even for
  /// zero length, and cannot cross a bank. The transfer fails if the pointer
  /// is invalidated before its read.
  /// @param data Destination buffer, borrowed until the transfer is terminal.
  /// @param length Bytes to read.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; UNSUPPORTED without transport opt-in;
  ///         INVALID_PARAM without a known pointer; otherwise as startRead().
  Status startCurrentRead(uint8_t* data, size_t length, uint32_t timeoutMs = 0);
  /// @brief Admit a compare-before-write update.
  ///
  /// Read each bounded page chunk, skip if already equal, otherwise issue one
  /// write and preserve its tWR/effect evidence. verify adds final full readback.
  /// No retries or ambiguity reconciliation. bytesAccepted excludes skips;
  /// bytesCompleted includes skipped chunks. Input remains borrowed throughout.
  /// @param address First memory address.
  /// @param data Desired bytes, borrowed and unchanged until terminal.
  /// @param length Bytes to update.
  /// @param verify True to read back the whole range, including skipped chunks.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted, not completed; INVALID_PARAM, INVALID_CONFIG,
  ///         NOT_INITIALIZED, BUSY or ADDRESS_OUT_OF_RANGE otherwise.
  Status startUpdate(uint32_t address, const uint8_t* data, size_t length,
                     bool verify = false, uint32_t timeoutMs = 0);
  /// @brief Sibling-compatible alias of startRead() without a deadline.
  ///
  /// Sibling-compatible cooperative names. start* and unqualified request*
  /// allocate upper-half IDs, retained in progress/result through end().
  /// @param address First memory address.
  /// @param data Destination buffer, borrowed until the transfer is terminal.
  /// @param length Bytes to read.
  /// @return Same as startRead().
  Status requestRead(uint32_t address, uint8_t* data, size_t length) {
    return startRead(address, data, length);
  }
  /// @brief Sibling-compatible alias of an unverified startWrite() without a deadline.
  /// @param address First memory address.
  /// @param data Source bytes, borrowed and unchanged until terminal.
  /// @param length Bytes to write.
  /// @return Same as startWrite().
  Status requestWrite(uint32_t address, const uint8_t* data, size_t length) {
    return startWrite(address, data, length);
  }
  /// @brief Sibling-compatible alias of an unverified startFill() without a deadline.
  /// @param address First memory address.
  /// @param value Byte written to every address in the range.
  /// @param length Bytes to fill.
  /// @return Same as startFill().
  Status requestFill(uint32_t address, uint8_t value, size_t length) {
    return startFill(address, value, length);
  }
  /// @brief Sibling-compatible alias of startVerify() without a deadline.
  /// @param address First memory address.
  /// @param data Expected bytes, borrowed and unchanged until terminal.
  /// @param length Bytes to compare.
  /// @return Same as startVerify().
  Status requestVerify(uint32_t address, const uint8_t* data, size_t length) {
    return startVerify(address, data, length);
  }
  /// @brief Sibling-compatible alias of startCurrentRead() without a deadline.
  /// @param data Destination buffer, borrowed until the transfer is terminal.
  /// @param length Bytes to read.
  /// @return Same as startCurrentRead().
  Status requestCurrentRead(uint8_t* data, size_t length) { return startCurrentRead(data, length); }
  /// @brief Sibling-compatible alias of startUpdate() without a deadline.
  /// @param address First memory address.
  /// @param data Desired bytes, borrowed and unchanged until terminal.
  /// @param length Bytes to update.
  /// @param verify True to read back the whole range, including skipped chunks.
  /// @return Same as startUpdate().
  Status requestUpdate(uint32_t address, const uint8_t* data, size_t length, bool verify = false) {
    return startUpdate(address, data, length, verify);
  }
  /// @brief Admit an addressed read with an owner request ID.
  ///
  /// Caller IDs in 1..0x7FFFFFFF correlate delayed owner actions. These have
  /// the same bus-silent admission/buffer/deadline rules as start* above.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param address First memory address.
  /// @param data Destination buffer, borrowed until the transfer is terminal.
  /// @param length Bytes to read.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; INVALID_PARAM for an ID outside
  ///         1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestRead(uint32_t requestId, uint32_t address, uint8_t* data,
                     size_t length, uint32_t timeoutMs = 0);
  /// @brief Admit an unverified write with an owner request ID.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param address First memory address.
  /// @param data Source bytes, borrowed and unchanged until terminal.
  /// @param length Bytes to write.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; INVALID_PARAM for an ID outside
  ///         1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestWrite(uint32_t requestId, uint32_t address, const uint8_t* data,
                      size_t length, uint32_t timeoutMs = 0);
  /// @brief Admit an unverified fill with an owner request ID.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param address First memory address.
  /// @param value Byte written to every address in the range.
  /// @param length Bytes to fill.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; INVALID_PARAM for an ID outside
  ///         1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestFill(uint32_t requestId, uint32_t address, uint8_t value,
                     size_t length, uint32_t timeoutMs = 0);
  /// @brief Admit a readback comparison with an owner request ID.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param address First memory address.
  /// @param data Expected bytes, borrowed and unchanged until terminal.
  /// @param length Bytes to compare.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; INVALID_PARAM for an ID outside
  ///         1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestVerify(uint32_t requestId, uint32_t address, const uint8_t* data,
                       size_t length, uint32_t timeoutMs = 0);
  /// @brief Admit a write plus full readback with an owner request ID.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param address First memory address.
  /// @param data Source bytes, borrowed and unchanged until terminal.
  /// @param length Bytes to write; may span multiple pages.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; INVALID_PARAM for an ID outside
  ///         1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestVerifiedWrite(uint32_t requestId, uint32_t address, const uint8_t* data,
                              size_t length, uint32_t timeoutMs = 0);
  /// @brief Admit a fill plus full readback with an owner request ID.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param address First memory address.
  /// @param value Byte written to every address in the range.
  /// @param length Bytes to fill; may span multiple pages.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; INVALID_PARAM for an ID outside
  ///         1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestVerifiedFill(uint32_t requestId, uint32_t address, uint8_t value,
                             size_t length, uint32_t timeoutMs = 0);
  /// @brief Admit a current-address read with an owner request ID.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param data Destination buffer, borrowed until the transfer is terminal.
  /// @param length Bytes to read.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; INVALID_PARAM for an ID outside
  ///         1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestCurrentRead(uint32_t requestId, uint8_t* data, size_t length, uint32_t timeoutMs = 0);
  /// @brief Admit a compare-before-write update with an owner request ID.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param address First memory address.
  /// @param data Desired bytes, borrowed and unchanged until terminal.
  /// @param length Bytes to update.
  /// @param verify True to read back the whole range, including skipped chunks.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; INVALID_PARAM for an ID outside
  ///         1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestUpdate(uint32_t requestId, uint32_t address, const uint8_t* data,
                       size_t length, bool verify = false, uint32_t timeoutMs = 0);
  /// @brief Admit a read of the Identification Page.
  ///
  /// This page exists beside the main memory on the parts for which
  /// identificationPage() gives a size. It uses the device type 1011b, so the
  /// callbacks see the I2C addresses 0x58 to 0x5F with the same straps.
  /// Admission, buffers and deadlines follow startRead(). TransferResult::address
  /// is the offset in the page. The chip has one pointer for page and memory,
  /// so the tracked current address is lost.
  /// @param offset First byte in the page.
  /// @param data Destination buffer, borrowed until the transfer is terminal.
  /// @param length Bytes to read; the range must stay in the page.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; UNSUPPORTED for a part without this page;
  ///         otherwise as startRead().
  Status startReadIdentificationPage(uint32_t offset, uint8_t* data, size_t length, uint32_t timeoutMs = 0);
  /// @brief Admit a write of the Identification Page, optionally with full readback.
  ///
  /// Works as startWrite() with the same splitting, waits and evidence. A range
  /// past the end of the page is refused, the driver never lets it wrap. A locked
  /// page acknowledges its address but no data byte: the transfer then fails with
  /// the NACK that the transport reports and no byte counts as accepted.
  /// This call cannot lock the page.
  /// @param offset First byte in the page.
  /// @param data Source bytes, borrowed and unchanged until terminal.
  /// @param length Bytes to write; the range must stay in the page.
  /// @param verify True to read back the whole range after programming.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; UNSUPPORTED for a part without this page;
  ///         otherwise as startWrite().
  Status startWriteIdentificationPage(uint32_t offset, const uint8_t* data, size_t length,
                                      bool verify = false, uint32_t timeoutMs = 0);
  /// @brief Admit a read of the read-only unique ID that the factory wrote.
  ///
  /// One transaction of 32 bytes, as the data sheet asks. The first 8 are the ID.
  /// @param data Destination buffer, borrowed until the transfer is terminal.
  /// @param length Must be 8 (cmd::UNIQUE_ID_BYTES).
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; UNSUPPORTED for a part without this ID;
  ///         INVALID_CONFIG when Config::maxRxBytes is below 32; INVALID_PARAM
  ///         for another length; otherwise as startRead().
  Status startReadUniqueId(uint8_t* data, size_t length, uint32_t timeoutMs = 0);
  /// @brief Admit a read of the lock state of the Identification Page.
  ///
  /// The answer comes in TransferResult::identificationLock. The driver reads one
  /// byte of the page, offers the same byte as a page write and breaks it off
  /// with a repeated START. The chip acknowledges it only while the page is open.
  /// After a refusal one more read shows that the chip still answers.
  /// Keep the write protect pin low: when it is high, an open page refuses the
  /// byte too and looks LOCKED.
  ///
  /// LOCKED needs a transport that proves the refusal of exactly this byte:
  /// NACK_DATA with two completed TX bytes and no RX byte. After any other failure
  /// the transfer FAILED with the error of the transport, the state is UNKNOWN and
  /// the driver waits a write cycle. The I2C drivers of the ESP32 (ESP-IDF 5.5 to
  /// 6.1 and Arduino) cannot name the refused byte. There a read can prove
  /// UNLOCKED, but a locked page stays UNKNOWN. The application can find out with
  /// a real write: write other data to the page, wait for the write cycle and read
  /// the page. Unchanged content means that it is locked or write protect is high.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; UNSUPPORTED if the data sheet of the part gives no
  ///         way to read the state; otherwise as startRead().
  Status startReadIdentificationLock(uint32_t timeoutMs = 0);
  /// @brief Admit the PERMANENT lock of the Identification Page.
  ///
  /// The page becomes read-only for ever. Nothing can undo it. Write and verify
  /// the page first. The main memory stays writable.
  ///
  /// The driver sends the lock command once. If the part can show the lock state,
  /// the driver reads it afterwards: the transfer succeeds with VERIFIED evidence
  /// and LOCKED, or fails with VERIFY_MISMATCH and UNLOCKED. If the transport
  /// cannot prove the state (see startReadIdentificationLock()), it fails with the
  /// error of the transport, ACCEPTED evidence and UNKNOWN. On other parts it
  /// ends with ACCEPTED evidence and state UNKNOWN; there a later write to the
  /// page that the chip refuses is the only sign.
  ///
  /// If the answer got lost, the transfer fails with INDETERMINATE evidence and
  /// the page may be locked. The driver then refuses this call with ALREADY_SENT
  /// until the chip has shown that the page is open, or bind() was called.
  /// @param consent Must be PermanentLock::LOCK_IDENTIFICATION_PAGE_FOREVER.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return Ok when admitted; INVALID_PARAM without the consent; ALREADY_SENT;
  ///         UNSUPPORTED for a part without this page; otherwise as startWrite().
  Status startLockIdentificationPagePermanently(PermanentLock consent, uint32_t timeoutMs = 0);
  /// @brief startReadIdentificationPage() with an owner request ID.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param offset First byte in the page.
  /// @param data Destination buffer, borrowed until the transfer is terminal.
  /// @param length Bytes to read; the range must stay in the page.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return INVALID_PARAM for an ID outside 1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestReadIdentificationPage(uint32_t requestId, uint32_t offset, uint8_t* data,
                                       size_t length, uint32_t timeoutMs = 0);
  /// @brief startWriteIdentificationPage() with an owner request ID.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param offset First byte in the page.
  /// @param data Source bytes, borrowed and unchanged until terminal.
  /// @param length Bytes to write; the range must stay in the page.
  /// @param verify True to read back the whole range after programming.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return INVALID_PARAM for an ID outside 1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestWriteIdentificationPage(uint32_t requestId, uint32_t offset, const uint8_t* data,
                                        size_t length, bool verify = false, uint32_t timeoutMs = 0);
  /// @brief startReadUniqueId() with an owner request ID.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param data Destination buffer, borrowed until the transfer is terminal.
  /// @param length Must be 8 (cmd::UNIQUE_ID_BYTES).
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return INVALID_PARAM for an ID outside 1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestReadUniqueId(uint32_t requestId, uint8_t* data, size_t length, uint32_t timeoutMs = 0);
  /// @brief startReadIdentificationLock() with an owner request ID.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return INVALID_PARAM for an ID outside 1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestReadIdentificationLock(uint32_t requestId, uint32_t timeoutMs = 0);
  /// @brief startLockIdentificationPagePermanently() with an owner request ID. PERMANENT.
  /// @param requestId Owner correlation ID, 1..0x7FFFFFFF.
  /// @param consent Must be PermanentLock::LOCK_IDENTIFICATION_PAGE_FOREVER.
  /// @param timeoutMs Logical deadline in ms from the first poll; 0 disables it.
  /// @return INVALID_PARAM for an ID outside 1..0x7FFFFFFF; otherwise as the start* equivalent.
  Status requestLockIdentificationPagePermanently(uint32_t requestId, PermanentLock consent, uint32_t timeoutMs = 0);
  /// @brief Advance the admitted transfer by a bounded number of transactions.
  ///
  /// At most maxTransactions physical callbacks; no waiting/delays/retries.
  /// The timed tWR wait is rounded up to steps of Config::clockStepMs, plus one
  /// step, and counts from the clock reading after the write. Without a clock
  /// hook it counts from the next time given to poll() or tick() that is later
  /// than the time of this poll.
  /// Optional address-only ACK polling may end that conservative wait sooner;
  /// it requires a final readiness ACK and fails on NACK from a probe that
  /// starts at/after the deadline, however late an earlier probe returned.
  /// A busy NACK ends the call. Without ACK polling, a pending write cycle
  /// ends the call until time releases it.
  /// A write is never replayed on error. ACK does not prove WP allowed storage;
  /// verified writes/readback detect mismatch without claiming WP is its cause.
  /// @param nowMs Current time in the Config::nowMs domain; also applied as tick().
  /// @param maxTransactions Callback budget; 0 only advances time and state.
  /// @return IN_PROGRESS while active; the retained terminal status once
  ///         terminal (repeatable until taken); NO_RESULT when idle.
  Status poll(uint32_t nowMs, size_t maxTransactions = 1);
  /// @brief Alias of poll().
  /// @param nowMs Current time in the Config::nowMs domain.
  /// @param maxTransactions Callback budget.
  /// @return Same as poll().
  Status pollTransfer(uint32_t nowMs, size_t maxTransactions = 1) {
    return poll(nowMs, maxTransactions);
  }
  /// @brief poll() only when the request ID matches the retained transfer.
  ///
  /// A mismatched ID returns BUSY without advancing time or doing I2C.
  /// @param requestId Expected request ID.
  /// @param nowMs Current time in the Config::nowMs domain.
  /// @param maxTransactions Callback budget.
  /// @return NO_RESULT when idle; BUSY (REQUEST_ID_MISMATCH) for another ID;
  ///         otherwise as poll().
  Status pollTransfer(uint32_t requestId, uint32_t nowMs, size_t maxTransactions);
  /// @brief Cancel the active transfer without bus traffic.
  ///
  /// Preserve accepted prefix/uncertainty and physical busy barrier. The
  /// CANCELLED result is retained for takeResult().
  /// @return Ok when cancelled; BUSY (RESULT_PENDING) if already terminal;
  ///         NO_RESULT when idle.
  Status cancel();
  /// @brief Alias of cancel().
  /// @return Same as cancel().
  Status cancelTransfer() { return cancel(); }
  /// @brief cancel() only when the request ID matches the retained transfer.
  /// @param requestId Expected request ID.
  /// @return BUSY (REQUEST_ID_MISMATCH) for another ID; otherwise as cancel().
  Status cancelTransfer(uint32_t requestId);
  /// @brief End the active transfer as TIMED_OUT without bus traffic.
  ///
  /// Owner-declared timeout, including clockless owners. Bus silent; retains
  /// all write evidence and the physical programming barrier, just like cancel.
  /// @param requestId Expected request ID.
  /// @return Ok when timed out; BUSY (REQUEST_ID_MISMATCH or RESULT_PENDING);
  ///         NO_RESULT when idle.
  Status timeoutTransfer(uint32_t requestId);
  /// @brief Consume the terminal result.
  ///
  /// Exactly once; failed take leaves output unchanged. Results retain no
  /// caller pointers. A retained terminal result blocks further admission.
  /// Taking it does not release a pending write-cycle barrier.
  /// @param result Receives the terminal result.
  /// @return Ok; NO_RESULT while idle or active.
  Status takeResult(TransferResult& result);
  /// @brief Copy the retained transfer state without consuming it.
  /// @return Active progress, terminal result, or an IDLE default.
  TransferResult transferSnapshot() const { return _result; }
  /// @brief Report whether a transfer is ACTIVE or WAITING_WRITE_CYCLE.
  /// @return True while poll() still has work.
  bool isTransferBusy() const { return active(); }
  /// @brief Return the retained transfer status.
  /// @return IN_PROGRESS while active, the terminal status, or Ok when idle.
  Status getTransferStatus() const { return _result.status; }
  /// @brief Copy progress without consuming it.
  ///
  /// Copy active progress/terminal result, or leave out unchanged on NO_RESULT.
  /// @param out Receives the retained transfer state.
  /// @return Ok, or NO_RESULT when idle.
  Status getTransferProgress(TransferResult& out) const {
    if (_result.state == TransferState::IDLE)
      return Status::Error(Err::NO_RESULT, "No transfer progress");
    out = _result;
    return Status::Ok();
  }
  /// @brief Alias of takeResult().
  /// @param out Receives the terminal result.
  /// @return Same as takeResult().
  Status takeTransferResult(TransferResult& out) { return takeResult(out); }
  /// @brief takeResult() only when the request ID matches the retained transfer.
  ///
  /// Mismatched IDs leave the retained result and output unchanged.
  /// @param requestId Expected request ID.
  /// @param out Receives the terminal result.
  /// @return BUSY (REQUEST_ID_MISMATCH) for another ID; otherwise as takeResult().
  Status takeTransferResult(uint32_t requestId, TransferResult& out);

private:
  // Store only changing transport telemetry; configuration and live transfer
  // state are composed into the public snapshot when requested.
  struct Health {
    DriverState state = DriverState::UNINIT;
    uint8_t consecutiveFailures = 0;
    uint32_t totalSuccess = 0;
    uint32_t totalFailures = 0;
    uint32_t writeBusyPolls = 0;
    uint32_t lastOkMs = 0;
    uint32_t lastErrorMs = 0;
    Status lastError = Status::Ok();
  };
  Config _config = {};
  Geometry _geometry = {};
  Health _health = {};
  bool _bound = false;
  TransferResult _result = {};
  uint32_t _nextRequestId = AUTOMATIC_REQUEST_ID_FIRST;
  uint8_t* _readBuffer = nullptr;
  const uint8_t* _sourceBuffer = nullptr;
  uint8_t _fillValue = 0;
  bool _verifyPhase = false;
  bool _updateCompared = false;
  bool _started = false;
  uint32_t _startedAt = 0;
  uint32_t _timeoutMs = 0;
  bool _deadlineExpired = false;
  uint32_t _nowMs = 0;
  bool _writePending = false;
  bool _writeTimed = false;
  bool _writeElapsed = false;
  bool _ackPolling = false;
  bool _lockSent = false;
  uint8_t _lockStep = 0;
  uint8_t _lockByte = 0;
  uint32_t _writeStartedAt = 0;
  uint32_t _writeCycleMs = 0;
  uint32_t _writeWaitMs = 0;
  uint8_t _writeAddress = 0;
  size_t _pendingLength = 0;
  bool _currentAddressKnown = false;
  uint32_t _currentAddress = 0;
  bool _pendingPointerKnown = false;
  uint32_t _pendingPointer = 0;
  uint8_t _tx[MAX_TRANSPORT_TX_BYTES] = {};
  uint8_t _rx[MAX_TRANSPORT_RX_BYTES] = {};

  bool active() const;
  bool terminal() const;
  Status idle(const Config& clock, bool canWait);
  Status gate(bool canWait);
  Status admit(TransferKind, uint32_t, size_t, uint32_t);
  Status request(uint32_t requestId, TransferKind kind, uint32_t address,
                 uint8_t* data, const uint8_t* source, uint8_t fillValue,
                 size_t length, uint32_t timeoutMs);
  Status requestIdentification(uint32_t requestId, TransferKind kind, uint32_t offset,
                               uint8_t* data, const uint8_t* source, uint8_t value,
                               size_t length, uint32_t timeoutMs);
  Status uniqueId(uint32_t requestId, uint8_t* data, size_t length, uint32_t timeoutMs);
  Status lockState(uint32_t requestId, uint32_t timeoutMs);
  Status lockForEver(uint32_t requestId, PermanentLock consent, uint32_t timeoutMs);
  void advance(uint32_t nowMs, uint32_t stepMs);
  void startWriteWait(uint32_t nowMs, uint32_t stepMs);
  void awaitWriteCycle(uint8_t busAddress, uint32_t nowMs);
  void checkLock(uint32_t& nowMs);
  uint32_t allocateRequestId();
  Status validateRead(uint32_t address, uint8_t* data, size_t length);
  Status validateCurrentRead(uint8_t* data, size_t length);
  Status readTransaction(uint32_t address, size_t length, bool current, uint32_t& nowMs);
  Status readChunk(uint32_t address, uint8_t* data, size_t length, bool current);
  void observeRead(uint32_t address, size_t length);
  void finish(Status status, TransferState state);
  void settleWrite();
  void track(const TransportResult& result, Status status, uint32_t nowMs);
  uint32_t afterCallback(uint32_t fallback) const;
  size_t encode(uint32_t address, uint8_t& busAddress);
  size_t chunkLength(uint32_t address, size_t remaining, bool writing) const;
  Status presence(bool tracked);
  static Status transportStatus(const TransportResult&, size_t tx, size_t rx);
};
} // namespace EEPROM24Cxx
