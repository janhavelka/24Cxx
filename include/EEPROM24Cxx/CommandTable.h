// Copyright (c) 2026 THYMOS Solution s.r.o., Jan Havelka. SPDX-License-Identifier: MIT
/// @file CommandTable.h
/// @brief I2C address range and protocol limits.
#pragma once
#include <cstddef>
#include <cstdint>

namespace EEPROM24Cxx {
/// @brief Protocol constants.
///
/// 24Cxx uses a control/slave address and memory pointer, not command registers.
namespace cmd {
constexpr uint8_t DEFAULT_ADDRESS = 0x50; ///< 7-bit address with A2:A0 strapped low.
constexpr uint8_t MIN_ADDRESS = 0x50; ///< Lowest accepted Config::i2cAddress.
constexpr uint8_t MAX_ADDRESS = 0x57; ///< Highest accepted Config::i2cAddress.
constexpr size_t MAX_WRITE_DATA_BYTES = 128; ///< Data bytes per write transaction, excluding the pointer.
constexpr size_t MAX_READ_CHUNK = 128; ///< Data bytes per read transaction.
constexpr uint32_t DEFAULT_WRITE_CYCLE_MS = 5; ///< Maximum tWR of the default Zetta part.
constexpr uint8_t IDENTIFICATION_ADDRESS = 0x58; ///< Identification Page (type 1011b), 7-bit, A2:A0 low.
constexpr uint8_t IDENTIFICATION_SELECT = 0x04; ///< Address bit 10 in the high byte: 0 page data, 1 lock or unique ID.
constexpr uint8_t IDENTIFICATION_LOCK_DATA = 0x02; ///< Data byte xxxx xx1x that locks the page for ever.
constexpr size_t UNIQUE_ID_BYTES = 8; ///< Effective bytes of the unique ID.
constexpr size_t UNIQUE_ID_READ_BYTES = 32; ///< Bytes that the chip wants read in one unique ID transaction.
constexpr uint32_t TIMER_QUANTIZATION_MARGIN_MS = 1; ///< Default Config::clockStepMs, the margin of every timed tWR wait.
}} // namespace EEPROM24Cxx::cmd
