// Copyright (c) 2026 THYMOS Solution s.r.o., Jan Havelka. SPDX-License-Identifier: MIT
/// @file Status.h
/// @brief Typed Status, error codes and BUSY details.
///
/// Status and transport conventions follow the sibling MB85RC library.
#pragma once
#include <cstdint>

namespace EEPROM24Cxx {
/// @brief Status error code.
///
/// Logical/preflight statuses stay separate from physical I2C outcomes.
/// TIMEOUT is an owner deadline; I2C_TIMEOUT is a callback/controller timeout.
/// WRITE_PROTECTED is reserved for independently established protection; an
/// acknowledged write or VERIFY_MISMATCH cannot identify the WP pin state.
/// Values match MB85RC's Err numbering; 6 and 7, MB85RC's device-detection
/// codes, are unused here.
enum class Err : uint8_t {
  OK = 0, ///< Success.
  NOT_INITIALIZED = 1, ///< No valid binding.
  INVALID_CONFIG = 2, ///< Rejected configuration, or a required clock/wait hook is missing.
  I2C_ERROR = 3, ///< Transport IO_ERROR or unknown code, or a success report with wrong counts.
  TIMEOUT = 4, ///< Owner logical deadline expired; no bus transaction is implied.
  INVALID_PARAM = 5, ///< Invalid argument, request ID, deadline or pointer state.
  ADDRESS_OUT_OF_RANGE = 8, ///< Range exceeds the selected capacity or current-read bank.
  WRITE_PROTECTED = 9, ///< Reserved for independently proven protection; never emitted by the core.
  BUSY = 10, ///< Work, a retained result or a write cycle blocks the call; see BusyDetail.
  IN_PROGRESS = 11, ///< Admitted transfer still needs poll() service.
  I2C_NACK_ADDR = 12, ///< Transport reported TransportCode::NACK_ADDRESS.
  I2C_NACK_DATA = 13, ///< Transport reported TransportCode::NACK_DATA.
  I2C_TIMEOUT = 14, ///< Transport reported TransportCode::TIMEOUT.
  I2C_BUS = 15, ///< Transport reported TransportCode::BUS_ERROR.
  VERIFY_MISMATCH = 16, ///< Readback differs; detail holds the request-relative offset.
  UNSUPPORTED = 17, ///< Feature not enabled by the transport, such as pure current-address reads.
  NO_RESULT = 18, ///< No active transfer or terminal result to act on.
  CANCELLED = 19, ///< Transfer cancelled by cancel(), cancelTransfer() or end().
  I2C_NACK = 20, ///< Transport reported TransportCode::NACK_UNSPECIFIED.
  ALREADY_SENT = 21 ///< A permanent command already went out. Read its effect, the driver does not repeat it.
};
/// @brief Reason carried in Status::detail when the code is Err::BUSY.
///
/// BlockingMemory also uses WRITE_CYCLE with Err::TIMEOUT: it sent nothing,
/// because an earlier write cycle lasted longer than the deadline of the call.
enum class BusyDetail : int32_t {
  TRANSFER_ACTIVE = 2, ///< An admitted transfer has not reached a terminal state.
  RESULT_PENDING = 7, ///< A terminal result awaits takeResult().
  REQUEST_ID_MISMATCH = 8, ///< The request ID does not match the retained transfer.
  WRITE_CYCLE = 10 ///< A physical write-cycle barrier is still pending.
};
/// @brief Return the enumerator name of an error code.
/// @param e Error code.
/// @return Static enumerator name, or "UNKNOWN" for an out-of-range value.
constexpr const char* errorName(Err e) {
  switch (e) {
    case Err::OK: return "OK";
    case Err::NOT_INITIALIZED: return "NOT_INITIALIZED";
    case Err::INVALID_CONFIG: return "INVALID_CONFIG";
    case Err::I2C_ERROR: return "I2C_ERROR";
    case Err::TIMEOUT: return "TIMEOUT";
    case Err::INVALID_PARAM: return "INVALID_PARAM";
    case Err::ADDRESS_OUT_OF_RANGE: return "ADDRESS_OUT_OF_RANGE";
    case Err::WRITE_PROTECTED: return "WRITE_PROTECTED";
    case Err::BUSY: return "BUSY";
    case Err::IN_PROGRESS: return "IN_PROGRESS";
    case Err::I2C_NACK_ADDR: return "I2C_NACK_ADDR";
    case Err::I2C_NACK_DATA: return "I2C_NACK_DATA";
    case Err::I2C_TIMEOUT: return "I2C_TIMEOUT";
    case Err::I2C_BUS: return "I2C_BUS";
    case Err::VERIFY_MISMATCH: return "VERIFY_MISMATCH";
    case Err::UNSUPPORTED: return "UNSUPPORTED";
    case Err::NO_RESULT: return "NO_RESULT";
    case Err::CANCELLED: return "CANCELLED";
    case Err::I2C_NACK: return "I2C_NACK";
    case Err::ALREADY_SENT: return "ALREADY_SENT";
    default: return "UNKNOWN";
  }
}
/// @brief Alias of errorName().
/// @param e Error code.
/// @return Static enumerator name, or "UNKNOWN".
constexpr const char* toString(Err e) { return errorName(e); }
/// @brief Result of a driver call: code, numeric detail and static message.
struct Status {
  Err code = Err::OK; ///< Error code.

  /// Numeric detail: BusyDetail for BUSY, the transport detail for I2C codes,
  /// or the request-relative offset for VERIFY_MISMATCH.
  int32_t detail = 0;
  const char* msg = ""; ///< Always static-lifetime text.

  /// @brief Construct a success status with an empty message.
  constexpr Status() = default;
  /// @brief Construct a status from its parts.
  /// @param c Error code.
  /// @param d Numeric detail.
  /// @param m Static-lifetime message; the pointer is stored, not copied.
  constexpr Status(Err c, int32_t d, const char* m) : code(c), detail(d), msg(m) {}
  /// @brief Test for success.
  /// @return True when the code is Err::OK.
  constexpr bool ok() const { return code == Err::OK; }
  /// @brief Test for one error code.
  /// @param e Code to compare.
  /// @return True when the code equals @p e.
  constexpr bool is(Err e) const { return code == e; }
  /// @brief Test for an unfinished admitted transfer.
  /// @return True when the code is Err::IN_PROGRESS.
  constexpr bool inProgress() const { return code == Err::IN_PROGRESS; }
  /// @brief Explicit success test, equivalent to ok().
  /// @return True when the code is Err::OK.
  constexpr explicit operator bool() const { return ok(); }
  /// @brief Construct a success status with message "OK".
  /// @return Success status.
  static constexpr Status Ok() { return {Err::OK, 0, "OK"}; }
  /// @brief Construct an error status.
  /// @param e Error code.
  /// @param m Static-lifetime message.
  /// @param d Numeric detail.
  /// @return Status holding the given values.
  static constexpr Status Error(Err e, const char* m, int32_t d = 0) { return {e, d, m}; }
};
} // namespace EEPROM24Cxx
