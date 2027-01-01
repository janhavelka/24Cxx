// Copyright (c) 2026 THYMOS Solution s.r.o., Jan Havelka. SPDX-License-Identifier: MIT
/// @file Config.h
/// @brief Transport callbacks, limits and binding configuration.
#pragma once
#include "EEPROM24Cxx/Types.h"
#include "EEPROM24Cxx/CommandTable.h"

namespace EEPROM24Cxx {
/// @brief Write callback: pointer byte(s) and data, then STOP.
///
/// Callbacks are synchronous, enforce timeout, perform one transaction, do not
/// re-enter the driver, retain buffers, retry, or reset or clock the bus. An
/// adapter may start its own master driver again before the transaction if
/// nothing of that shows on the bus.
/// For nonzero TX and RX, writeRead must use repeated START without a STOP.
/// With supportsCurrentAddressRead, tx=nullptr/txLen=0 requests a pure SLA+R
/// read followed by master NACK and STOP, without an address-write phase.
/// Successful completion requires exact TX/RX counts. Failed RX is discarded.
///
/// Arguments, in order: 7-bit I2C address including bank bits, TX bytes
/// (memory-address prefix followed by data), TX length, timeout in
/// milliseconds (Config::i2cTimeoutMs) and Config::i2cUser. Returns the
/// terminal TransportResult; on failure report WriteCommit evidence honestly.
using I2cWriteFn = TransportResult (*)(uint8_t, const uint8_t*, size_t, uint32_t, void*);
/// @brief Write-then-read callback: optional pointer write, repeated START, read, STOP.
///
/// The rules of I2cWriteFn apply. Arguments, in order: 7-bit I2C address
/// including bank bits, TX bytes, TX length, RX buffer, RX length, timeout in
/// milliseconds and Config::i2cUser. TX is null with zero length only for a
/// pure current-address read. Returns the terminal TransportResult.
using I2cWriteReadFn = TransportResult (*)(uint8_t, const uint8_t*, size_t, uint8_t*, size_t, uint32_t, void*);
/// @brief Optional address-only SLA+W/ACK/STOP; no data or memory pointer byte.
///
/// Only this callback is used for write-cycle ACK polling. NACK_ADDRESS from a
/// call that starts before tWR expires is expected write-busy, also if the call
/// returns later; undifferentiated NACK is a failure.
/// It also serves presence checks. Arguments, in order: 7-bit I2C address,
/// timeout in milliseconds and Config::i2cUser. Success reports zero TX/RX
/// bytes. Returns the terminal TransportResult.
using I2cProbeFn = TransportResult (*)(uint8_t, uint32_t, void*);
/// @brief Optional monotonic millisecond clock.
///
/// Uses the same domain as poll()/tick(). Required only for logical transfer
/// deadlines and BlockingMemory; otherwise allows tighter post-STOP waits.
/// Must be bounded, non-reentrant, and wrap naturally as uint32_t milliseconds.
/// The argument is Config::timeUser; returns the current time.
using NowMsFn = uint32_t (*)(void*);
constexpr uint32_t MIN_I2C_TIMEOUT_MS = 1; ///< Smallest accepted Config::i2cTimeoutMs.
constexpr uint32_t DEFAULT_I2C_TIMEOUT_MS = 50; ///< Default Config::i2cTimeoutMs.
constexpr uint32_t MAX_I2C_TIMEOUT_MS = 1000; ///< Largest accepted Config::i2cTimeoutMs.
constexpr uint32_t MAX_CLOCK_STEP_MS = 1000; ///< Largest accepted Config::clockStepMs.

/// Internal TX buffer size: a two-byte pointer plus cmd::MAX_WRITE_DATA_BYTES.
constexpr size_t MAX_TRANSPORT_TX_BYTES = 130;
constexpr size_t MAX_TRANSPORT_RX_BYTES = 128; ///< Internal RX buffer size per read transaction.

/// @brief Binding configuration.
///
/// Configuration is copied. Callback contexts remain application-owned and
/// valid until end() or successful replacement bind(). Failed bind validation
/// preserves the existing configuration. Callbacks never outlive their caller.
struct Config {
  I2cWriteFn i2cWrite = nullptr; ///< Required write callback.
  I2cWriteReadFn i2cWriteRead = nullptr; ///< Required write-then-read callback.
  I2cProbeFn i2cProbe = nullptr; ///< Optional address-only probe; enables ACK polling.
  void* i2cUser = nullptr; ///< Context passed to the I2C callbacks.
  NowMsFn nowMs = nullptr; ///< Optional clock; required for nonzero logical deadlines.
  void* timeUser = nullptr; ///< Context passed to nowMs.
  uint8_t i2cAddress = cmd::DEFAULT_ADDRESS; ///< Strap/base address: bank bits must be zero.
  uint32_t i2cTimeoutMs = DEFAULT_I2C_TIMEOUT_MS; ///< Per-callback timeout, 1 to 1000 ms.
  size_t maxTxBytes = 128; ///< Total transaction size, including pointer prefix.
  size_t maxRxBytes = 128; ///< Payload bytes per read transaction; nonzero.
  DeviceVariant variant = DeviceVariant::ZETTA_ZD24C02B; ///< Memory layout preset.
  Geometry customGeometry = {}; ///< Layout used only when variant is CUSTOM.
  uint32_t writeCycleMs = 0; ///< Zero uses geometry; override cannot shorten its tWR.
  uint8_t offlineThreshold = 0; ///< Diagnostic only; zero disables OFFLINE.
  bool supportsCurrentAddressRead = false; ///< Opt in only if zero-TX reads are supported.

  /// Step of the clock behind nowMs, tick() and poll(), 1 to 1000 ms. Set it to
  /// the tick length if the time comes from a scheduler tick, such as 10 ms.
  /// The timed tWR wait is rounded up to whole steps, plus one step.
  uint32_t clockStepMs = cmd::TIMER_QUANTIZATION_MARGIN_MS;
};
} // namespace EEPROM24Cxx
