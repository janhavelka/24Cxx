// Copyright (c) 2026 THYMOS Solution s.r.o., Jan Havelka. SPDX-License-Identifier: MIT
/// @file Types.h
/// @brief Memory layouts, transport results, health and transfer result types.
#pragma once
#include <cstddef>
#include <cstdint>
#include "EEPROM24Cxx/CommandTable.h"
#include "EEPROM24Cxx/Status.h"

namespace EEPROM24Cxx {
/// @brief Selected memory layout preset.
///
/// A preset is chosen by the application; the driver never detects silicon.
/// Presets use a 5 ms maximum write cycle where nothing else is named. Bank
/// bits are memory-address bits above the one- or two-byte pointer, carried in
/// the I2C address. Only the presets that say so have an Identification Page.
enum class DeviceVariant : uint8_t {
  ZETTA_ZD24C02B = 0, ///< Default exact preset: 256 B, 8-byte pages; tracks pointer wrap.
  C01, ///< 128 B, 8-byte pages, one pointer byte.
  C02, ///< 256 B, 8-byte pages, one pointer byte.
  C04, ///< 512 B, 16-byte pages; one bank bit in I2C address bit 0.
  C08, ///< 1 KiB, 16-byte pages; two bank bits in I2C address bits 0-1.
  C16, ///< 2 KiB, 16-byte pages; three bank bits in I2C address bits 0-2.
  C32, ///< 4 KiB, 32-byte pages, two pointer bytes.
  C64, ///< 8 KiB, 32-byte pages, two pointer bytes.
  C128, ///< 16 KiB, 64-byte pages, two pointer bytes.
  C256, ///< 32 KiB, 64-byte pages, two pointer bytes.
  C512, ///< 64 KiB, 128-byte pages, two pointer bytes.
  MICROCHIP_24LC1025, ///< A16 in SLA bit 2; physical A2 must be tied high.
  ST_M24M01, ///< M24M01-R/-DF DocID12943 layout; not configurable M24M01E-F.
  CUSTOM, ///< Use Config::customGeometry, validated by bind().
  ZETTA_ZD24C32A, ///< 4 KiB, 32-byte pages, 3 ms; Identification Page of 32 B and a unique ID.
  ZETTA_ZD24C128A, ///< 16 KiB, 64-byte pages; Identification Page of 64 B.
  ZETTA_ZD24C256A, ///< 32 KiB, 64-byte pages; Identification Page of 64 B.
  ZETTA_ZD24C512A, ///< 64 KiB, 128-byte pages; Identification Page of 128 B.
  ZETTA_ZD24C1MA, ///< 128 KiB, 256-byte pages, A16 in SLA bit 0; Identification Page of 256 B.
  ST_M24M01_D ///< M24M01-D order codes: ST_M24M01 with an Identification Page of 256 B and a lock status.
};
/// @brief Memory addressing layout.
///
/// Cxx presets are common/conservative addressing layouts, not detected silicon.
/// Verify the fitted manufacturer's page size, tWR and address-pin behavior.
/// bind() requires power-of-two capacity and page size, a page no larger than
/// one address bank, and exactly 2^bankAddressBits banks.
struct Geometry {
  uint32_t capacityBytes = 256; ///< Total main-array bytes; a power of two.
  uint16_t pageSizeBytes = 8; ///< Write page size; a power of two, at most one bank.
  uint8_t wordAddressBytes = 1; ///< Pointer bytes sent per access: 1 or 2, big-endian.
  uint8_t bankAddressBits = 0; ///< Upper address bits carried in the I2C address (0-3).
  uint8_t bankAddressShift = 0; ///< Location of bank bits in the 7-bit I2C address.
  uint32_t writeCycleMs = cmd::DEFAULT_WRITE_CYCLE_MS; ///< Manufacturer's maximum tWR, rounded up.
};
/// @brief Return the layout preset for a variant.
/// @param variant Preset to look up.
/// @return The preset; CUSTOM and invalid enum values return an invalid zero geometry.
Geometry geometryFor(DeviceVariant variant);
/// @brief Identification Page of a part: an extra page beside the main memory.
///
/// It is as large as a write page of the main memory. The application can write
/// it like memory until it locks the page, which can never be undone.
struct IdentificationPage {
  uint16_t pageBytes = 0; ///< Page size; 0 = the part has no such page.
  uint8_t uniqueIdBytes = 0; ///< Read-only factory ID; 0 = the part has none.
  bool lockStatusReadable = false; ///< The data sheet gives a way to read the lock state.
};
/// @brief Return the Identification Page of a variant.
/// @param variant Preset to look up.
/// @return Page data; all zero for a part without this page and for CUSTOM.
IdentificationPage identificationPageFor(DeviceVariant variant);
/// @brief Return a display name for a variant.
/// @param variant Preset to name.
/// @return Static name; "custom" for CUSTOM and "invalid" for out-of-range values.
const char* variantName(DeviceVariant variant);

/// @brief Terminal outcome of one physical transaction reported by a callback.
///
/// One terminal physical transaction; no queued outcomes or hidden retries.
enum class TransportCode : uint8_t {
  OK = 0, ///< The whole requested transaction completed.
  NACK_ADDRESS, ///< The device address byte was not acknowledged.
  NACK_DATA, ///< A pointer or data byte was not acknowledged.
  TIMEOUT, ///< The callback or controller timeout expired.
  BUS_ERROR, ///< Arbitration loss, controller or physical bus fault.
  IO_ERROR, ///< Other terminal platform failure.
  NACK_UNSPECIFIED, ///< A NACK occurred, but the controller cannot prove which byte.
  NOT_STARTED ///< Refused before any bus traffic, for example because the bus lock was not free.
};
/// @brief Return the enumerator name of a transport code.
/// @param code Transport code.
/// @return Static enumerator name, or "UNKNOWN" for an out-of-range value.
constexpr const char* transportCodeName(TransportCode code) {
  switch (code) {
    case TransportCode::OK: return "OK";
    case TransportCode::NACK_ADDRESS: return "NACK_ADDRESS";
    case TransportCode::NACK_DATA: return "NACK_DATA";
    case TransportCode::TIMEOUT: return "TIMEOUT";
    case TransportCode::BUS_ERROR: return "BUS_ERROR";
    case TransportCode::IO_ERROR: return "IO_ERROR";
    case TransportCode::NACK_UNSPECIFIED: return "NACK_UNSPECIFIED";
    case TransportCode::NOT_STARTED: return "NOT_STARTED";
    default: return "UNKNOWN";
  }
}
/// @brief Write-effect evidence for memory data.
///
/// Describes transport acceptance, not persistence: hardware WP can let a
/// write be acknowledged while preserving the old contents.
enum class WriteCommit : uint8_t {
  NOT_APPLICABLE = 0, ///< No memory-data write attempted.
  NOT_COMMITTED, ///< Transport proves none of the requested memory data accepted.
  ACCEPTED, ///< Data acknowledged; hardware WP may still suppress storage.
  INDETERMINATE, ///< Some/all data may have reached memory. Never replay automatically.
  VERIFIED ///< Complete requested content observed by readback.
};
/// @brief Return the enumerator name of write-effect evidence.
/// @param commit Write-effect evidence.
/// @return Static enumerator name, or "UNKNOWN" for an out-of-range value.
constexpr const char* writeCommitName(WriteCommit commit) {
  switch (commit) {
    case WriteCommit::NOT_APPLICABLE: return "NOT_APPLICABLE";
    case WriteCommit::NOT_COMMITTED: return "NOT_COMMITTED";
    case WriteCommit::ACCEPTED: return "ACCEPTED";
    case WriteCommit::INDETERMINATE: return "INDETERMINATE";
    case WriteCommit::VERIFIED: return "VERIFIED";
    default: return "UNKNOWN";
  }
}
/// @brief Terminal result of one transport callback.
///
/// Exact completion counts are mandatory on success. A failed write can claim
/// NOT_COMMITTED only with independent proof and no completed memory-data bytes.
/// ACCEPTED on failure needs full counts and TIMEOUT/BUS_ERROR/IO_ERROR after
/// acceptance. Unknown codes, malformed counts and contradictory failure
/// claims normalize to INDETERMINATE. NOT_STARTED with zero counts proves that
/// nothing reached the chip: the write is NOT_COMMITTED and health stays as it
/// was. Exact successful counts prove transport
/// acceptance regardless of the writeCommit hint. Failed reads expose no
/// received bytes to application buffers.
struct TransportResult {
  TransportCode code = TransportCode::IO_ERROR; ///< Terminal transport classification.
  int32_t detail = 0; ///< Platform-defined numeric detail, copied to Status::detail.
  WriteCommit writeCommit = WriteCommit::INDETERMINATE; ///< Write-effect hint for failed writes.
  size_t completedTxBytes = 0; ///< Includes memory-address prefix, excludes slave address.
  size_t completedRxBytes = 0; ///< Received bytes completed.

  /// @brief Construct a transport result.
  /// @param c Transport code.
  /// @param d Platform-defined detail.
  /// @param w Write-effect hint.
  /// @param tx Completed TX bytes, including the memory-address prefix.
  /// @param rx Completed RX bytes.
  constexpr TransportResult(TransportCode c = TransportCode::IO_ERROR, int32_t d = 0,
                            WriteCommit w = WriteCommit::INDETERMINATE,
                            size_t tx = 0, size_t rx = 0)
      : code(c), detail(d), writeCommit(w), completedTxBytes(tx), completedRxBytes(rx) {}
  /// @brief Test for a successful transaction.
  /// @return True when code is TransportCode::OK.
  constexpr bool ok() const { return code == TransportCode::OK; }
  /// @brief Construct a success result.
  /// @param tx Exact TX bytes transferred, including the memory-address prefix.
  /// @param rx Exact RX bytes received.
  /// @return OK result with NOT_APPLICABLE write evidence.
  static constexpr TransportResult Ok(size_t tx, size_t rx) {
    return {TransportCode::OK, 0, WriteCommit::NOT_APPLICABLE, tx, rx};
  }
  /// @brief Construct a failure result.
  /// @param c Failure code.
  /// @param d Platform-defined detail.
  /// @param w Write-effect evidence; keep INDETERMINATE unless proven.
  /// @param tx TX bytes completed before the failure.
  /// @param rx RX bytes completed before the failure.
  /// @return Result holding the given values.
  static constexpr TransportResult Error(TransportCode c, int32_t d = 0,
      WriteCommit w = WriteCommit::INDETERMINATE, size_t tx = 0, size_t rx = 0) {
    return {c, d, w, tx, rx};
  }
};
/// @brief Passive transport health of a binding.
///
/// Health is diagnostic only and never gates owner-directed work. Tracked
/// transactions update it; probe(), validation, cancellation, deadlines,
/// content mismatches and expected ACK-polling busy NACKs do not.
enum class DriverState : uint8_t {
  UNINIT = 0, ///< Not bound.
  READY, ///< Bound; the latest tracked transaction succeeded or none has run.
  DEGRADED, ///< The latest tracked transaction failed.
  OFFLINE ///< Consecutive tracked failures reached a nonzero Config::offlineThreshold.
};
/// @brief Return the enumerator name of a driver state.
/// @param state Driver state.
/// @return Static enumerator name, or "UNKNOWN" for an out-of-range value.
constexpr const char* driverStateName(DriverState state) {
  switch (state) {
    case DriverState::UNINIT: return "UNINIT";
    case DriverState::READY: return "READY";
    case DriverState::DEGRADED: return "DEGRADED";
    case DriverState::OFFLINE: return "OFFLINE";
    default: return "UNKNOWN";
  }
}
/// @brief Operation type of an admitted transfer.
enum class TransferKind : uint8_t {
  NONE = 0, ///< No transfer.
  READ, ///< Addressed read into a caller buffer.
  WRITE, ///< Write from a caller buffer.
  FILL, ///< Write one repeated byte value.
  VERIFY, ///< Read back and compare against a caller buffer; no write.
  VERIFIED_WRITE, ///< WRITE followed by a full readback.
  VERIFIED_FILL, ///< FILL followed by a full readback.
  CURRENT_READ, ///< Pure read from the tracked current address.
  UPDATE, ///< Compare each chunk, then write only chunks that differ.
  VERIFIED_UPDATE, ///< UPDATE followed by a full readback, including skipped chunks.
  IDENTIFICATION_READ, ///< Read of the Identification Page.
  IDENTIFICATION_WRITE, ///< Write of the Identification Page.
  VERIFIED_IDENTIFICATION_WRITE, ///< IDENTIFICATION_WRITE followed by a full readback.
  UNIQUE_ID_READ, ///< Read of the factory ID.
  IDENTIFICATION_LOCK_READ, ///< Read of the lock state of the Identification Page.
  IDENTIFICATION_LOCK ///< Permanent lock of the Identification Page.
};
/// @brief Lock state of the Identification Page, as far as the chip has shown it.
enum class IdentificationLock : uint8_t {
  UNKNOWN = 0, ///< Not read, not proven by the transport, or the part has no documented way to read it.
  UNLOCKED, ///< The chip accepted a data byte for the page.
  LOCKED ///< The chip refused a data byte for the page and still answered reads, as it also does with write protect high.
};
/// @brief Return the enumerator name of a lock state.
/// @param lock Lock state.
/// @return Static enumerator name; "UNKNOWN" also for an out-of-range value.
constexpr const char* identificationLockName(IdentificationLock lock) {
  switch (lock) {
    case IdentificationLock::UNLOCKED: return "UNLOCKED";
    case IdentificationLock::LOCKED: return "LOCKED";
    default: return "UNKNOWN";
  }
}
/// @brief Named consent to the permanent lock of the Identification Page.
///
/// No number, bool or default value converts to the consent.
enum class PermanentLock : uint32_t {
  NOT_CONFIRMED = 0, ///< Refused with INVALID_PARAM.
  LOCK_IDENTIFICATION_PAGE_FOREVER = 0x4C4F434BUL ///< The page becomes read-only and can never be written again.
};
/// @brief Lifecycle state of the retained transfer.
enum class TransferState : uint8_t {
  IDLE = 0, ///< No transfer admitted, or its result has been taken.
  ACTIVE, ///< Admitted; poll() must perform more transactions.
  WAITING_WRITE_CYCLE, ///< An accepted write chunk is programming (tWR or ACK polling).
  SUCCEEDED, ///< Terminal: every requested byte completed (and verified, if requested).
  FAILED, ///< Terminal: transport failure, mismatch or invalidated current pointer.
  CANCELLED, ///< Terminal: cancelled by the owner or end().
  TIMED_OUT ///< Terminal: logical deadline expired or timeoutTransfer() was called.
};
/// @brief Return the enumerator name of a transfer kind.
/// @param kind Transfer kind.
/// @return Static enumerator name, or "UNKNOWN" for an out-of-range value.
constexpr const char* transferKindName(TransferKind kind) {
  switch (kind) {
    case TransferKind::NONE: return "NONE";
    case TransferKind::READ: return "READ";
    case TransferKind::WRITE: return "WRITE";
    case TransferKind::FILL: return "FILL";
    case TransferKind::VERIFY: return "VERIFY";
    case TransferKind::VERIFIED_WRITE: return "VERIFIED_WRITE";
    case TransferKind::VERIFIED_FILL: return "VERIFIED_FILL";
    case TransferKind::CURRENT_READ: return "CURRENT_READ";
    case TransferKind::UPDATE: return "UPDATE";
    case TransferKind::VERIFIED_UPDATE: return "VERIFIED_UPDATE";
    case TransferKind::IDENTIFICATION_READ: return "IDENTIFICATION_READ";
    case TransferKind::IDENTIFICATION_WRITE: return "IDENTIFICATION_WRITE";
    case TransferKind::VERIFIED_IDENTIFICATION_WRITE: return "VERIFIED_IDENTIFICATION_WRITE";
    case TransferKind::UNIQUE_ID_READ: return "UNIQUE_ID_READ";
    case TransferKind::IDENTIFICATION_LOCK_READ: return "IDENTIFICATION_LOCK_READ";
    case TransferKind::IDENTIFICATION_LOCK: return "IDENTIFICATION_LOCK";
    default: return "UNKNOWN";
  }
}
/// @brief Return the enumerator name of a transfer state.
/// @param state Transfer state.
/// @return Static enumerator name, or "UNKNOWN" for an out-of-range value.
constexpr const char* transferStateName(TransferState state) {
  switch (state) {
    case TransferState::IDLE: return "IDLE";
    case TransferState::ACTIVE: return "ACTIVE";
    case TransferState::WAITING_WRITE_CYCLE: return "WAITING_WRITE_CYCLE";
    case TransferState::SUCCEEDED: return "SUCCEEDED";
    case TransferState::FAILED: return "FAILED";
    case TransferState::CANCELLED: return "CANCELLED";
    case TransferState::TIMED_OUT: return "TIMED_OUT";
    default: return "UNKNOWN";
  }
}
/// @brief Alias of transportCodeName().
/// @param code Transport code.
/// @return Static enumerator name, or "UNKNOWN".
constexpr const char* toString(TransportCode code) { return transportCodeName(code); }
/// @brief Alias of writeCommitName().
/// @param commit Write-effect evidence.
/// @return Static enumerator name, or "UNKNOWN".
constexpr const char* toString(WriteCommit commit) { return writeCommitName(commit); }
/// @brief Alias of driverStateName().
/// @param state Driver state.
/// @return Static enumerator name, or "UNKNOWN".
constexpr const char* toString(DriverState state) { return driverStateName(state); }
/// @brief Alias of transferKindName().
/// @param kind Transfer kind.
/// @return Static enumerator name, or "UNKNOWN".
constexpr const char* toString(TransferKind kind) { return transferKindName(kind); }
/// @brief Alias of transferStateName().
/// @param state Transfer state.
/// @return Static enumerator name, or "UNKNOWN".
constexpr const char* toString(TransferState state) { return transferStateName(state); }
/// @brief Alias of variantName().
/// @param variant Layout preset.
/// @return Static display name.
inline const char* toString(DeviceVariant variant) { return variantName(variant); }
/// @brief First automatically allocated request ID.
///
/// Automatic request IDs reserve the upper half. Explicit owner IDs are
/// 1..0x7FFFFFFF and must not be reused while stale owner messages can arrive.
constexpr uint32_t AUTOMATIC_REQUEST_ID_FIRST = 0x80000000UL;
/// @brief Progress and terminal evidence of one transfer.
///
/// Counts are request-relative bytes. Writes distinguish accepted bytes
/// (acknowledged by the transport), completed bytes (write cycle elapsed) and
/// verified bytes (observed equal by readback). Results retain no caller pointers.
struct TransferResult {
  uint32_t requestId = 0; ///< Explicit owner ID or automatic upper-half ID; 0 while idle.
  TransferKind kind = TransferKind::NONE; ///< Operation type.
  TransferState state = TransferState::IDLE; ///< Lifecycle state.
  Status status = Status::Ok(); ///< Overall result: IN_PROGRESS while active, then terminal.
  uint32_t address = 0; ///< First memory address; the tracked pointer for current reads.
  size_t bytesRequested = 0; ///< Requested length.
  size_t bytesAccepted = 0; ///< Definite whole-chunk transport acceptance, not persistence; excludes skipped update chunks.
  size_t bytesCompleted = 0; ///< Read/processed prefix; includes skipped updates and accepted writes whose tWR elapsed.
  size_t bytesSkipped = 0; ///< Update bytes already equal, with no memory-data write issued.
  size_t bytesCompared = 0; ///< Successfully read update comparison bytes, whether equal or different.
  bool comparisonAttempted = false; ///< An update comparison read was attempted.
  Status compareStatus = Status::Ok(); ///< Last update pre-read result; meaningful only if attempted.
  size_t bytesVerified = 0; ///< Prefix observed equal by readback.

  /// Request-relative offset of the failed chunk or mismatching byte. On
  /// cancellation or deadline it is the current phase prefix; on success it
  /// equals bytesRequested.
  size_t failedChunkOffset = 0;
  /// Length of the failed chunk, 1 for a mismatch, or the pending write
  /// length when cancelled during a write cycle; 0 on success.
  size_t failedChunkLength = 0;
  /// Aggregate knowledge: ACCEPTED means definite accepted chunks, not that
  /// every requested byte was written (updates may skip chunks).
  /// INDETERMINATE preserves any uncertainty.
  WriteCommit writeCommit = WriteCommit::NOT_APPLICABLE;
  WriteCommit lastChunkCommit = WriteCommit::NOT_APPLICABLE; ///< Evidence for the most recent write chunk.

  /// Most recent physical write result, IN_PROGRESS before the first nonempty
  /// write, or OK for operations that need no memory-data write.
  Status writeStatus = Status::Ok();
  bool verificationAttempted = false; ///< A readback transaction was attempted.

  /// Last readback transport/content result; meaningful only if attempted.
  /// Overall status can subsequently become CANCELLED/TIMEOUT without losing it.
  Status verifyStatus = Status::Ok();
  bool match = false; ///< True when a verification phase found every requested byte equal.
  size_t mismatchOffset = 0; ///< Request-relative offset of the first mismatch, if any.
  uint8_t expected = 0; ///< Expected byte at mismatchOffset.
  uint8_t actual = 0; ///< Byte read back at mismatchOffset.

  /// Lock state read by this transfer. A read alone also gives LOCKED while write
  /// protect is high. After the permanent lock it is LOCKED only if the chip took
  /// the command and then refused the data byte.
  IdentificationLock identificationLock = IdentificationLock::UNKNOWN;
};
} // namespace EEPROM24Cxx
