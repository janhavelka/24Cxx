// Copyright (c) 2026 THYMOS Solution s.r.o., Jan Havelka. SPDX-License-Identifier: MIT
/// @file MemoryHelpers.h
/// @brief Range, page and bank arithmetic, endian codecs and CRC32.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include "EEPROM24Cxx/Types.h"

namespace EEPROM24Cxx {
/// @brief Pure memory helpers.
///
/// Pure helpers: no bus, allocation, native struct layout or persistence policy.
/// Byte arrays supplied to codecs must have the indicated number of bytes.
namespace memory {
/// @brief Test whether a range fits within a capacity without wrapping.
/// @param capacity Memory size in bytes.
/// @param address First address.
/// @param length Range length; zero is allowed at address == capacity.
/// @return True when address + length does not exceed capacity.
constexpr bool fitsRange(uint32_t capacity, uint32_t address, size_t length) {
  return address <= capacity && length <= static_cast<size_t>(capacity - address);
}
/// @brief Return the first address of the page containing an address.
/// @param geometry Memory layout.
/// @param address Memory address.
/// @return Page start, or address unchanged when the page size is zero.
constexpr uint32_t pageStart(const Geometry& geometry, uint32_t address) {
  return geometry.pageSizeBytes ? address - address % geometry.pageSizeBytes : address;
}
/// @brief Return the bytes from an address to the end of its write page.
/// @param geometry Memory layout.
/// @param address Memory address.
/// @return Bytes left in the page, clipped to capacity; zero for an invalid
///         page size or an address at or beyond capacity.
constexpr size_t pageRemaining(const Geometry& geometry, uint32_t address) {
  if (!geometry.pageSizeBytes || address >= geometry.capacityBytes) return 0;
  const uint32_t inPage = geometry.pageSizeBytes - address % geometry.pageSizeBytes;
  const uint32_t inMemory = geometry.capacityBytes - address;
  return inPage < inMemory ? inPage : inMemory;
}
/// @brief Return the bytes from an address to the end of its pointer bank.
///
/// A bank spans 256 bytes with one pointer byte or 65536 bytes with two.
/// @param geometry Memory layout.
/// @param address Memory address.
/// @return Bytes left in the bank, clipped to capacity; zero for an invalid
///         pointer width or an address at or beyond capacity.
constexpr size_t bankRemaining(const Geometry& geometry, uint32_t address) {
  if ((geometry.wordAddressBytes != 1 && geometry.wordAddressBytes != 2) ||
      address >= geometry.capacityBytes) return 0;
  const uint32_t bankSize = uint32_t{1} << (8U * geometry.wordAddressBytes);
  const uint32_t inBank = bankSize - address % bankSize;
  const uint32_t inMemory = geometry.capacityBytes - address;
  return inBank < inMemory ? inBank : inMemory;
}
/// @brief Encode a uint16_t as 2 little-endian bytes.
/// @param value Value to encode.
/// @param out Destination bytes.
inline void encodeUint16Le(uint16_t value, uint8_t out[2]) {
  out[0] = static_cast<uint8_t>(value); out[1] = static_cast<uint8_t>(value >> 8U);
}
/// @brief Encode a uint32_t as 4 little-endian bytes.
/// @param value Value to encode.
/// @param out Destination bytes.
inline void encodeUint32Le(uint32_t value, uint8_t out[4]) {
  for (unsigned i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(value >> (i * 8U));
}
/// @brief Encode a uint64_t as 8 little-endian bytes.
/// @param value Value to encode.
/// @param out Destination bytes.
inline void encodeUint64Le(uint64_t value, uint8_t out[8]) {
  for (unsigned i = 0; i < 8; ++i) out[i] = static_cast<uint8_t>(value >> (i * 8U));
}
/// @brief Decode 2 little-endian bytes as a uint16_t.
/// @param in Source bytes.
/// @return Decoded value.
inline uint16_t decodeUint16Le(const uint8_t in[2]) {
  return static_cast<uint16_t>(static_cast<uint16_t>(in[0]) | (static_cast<uint16_t>(in[1]) << 8U));
}
/// @brief Decode 4 little-endian bytes as a uint32_t.
/// @param in Source bytes.
/// @return Decoded value.
inline uint32_t decodeUint32Le(const uint8_t in[4]) {
  uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i) value |= static_cast<uint32_t>(in[i]) << (i * 8U);
  return value;
}
/// @brief Decode 8 little-endian bytes as a uint64_t.
/// @param in Source bytes.
/// @return Decoded value.
inline uint64_t decodeUint64Le(const uint8_t in[8]) {
  uint64_t value = 0;
  for (unsigned i = 0; i < 8; ++i) value |= static_cast<uint64_t>(in[i]) << (i * 8U);
  return value;
}
/// @brief Encode a uint16_t as 2 big-endian bytes.
/// @param value Value to encode.
/// @param out Destination bytes.
inline void encodeUint16Be(uint16_t value, uint8_t out[2]) {
  out[0] = static_cast<uint8_t>(value >> 8U); out[1] = static_cast<uint8_t>(value);
}
/// @brief Encode a uint32_t as 4 big-endian bytes.
/// @param value Value to encode.
/// @param out Destination bytes.
inline void encodeUint32Be(uint32_t value, uint8_t out[4]) {
  for (unsigned i = 0; i < 4; ++i) out[3U - i] = static_cast<uint8_t>(value >> (i * 8U));
}
/// @brief Encode a uint64_t as 8 big-endian bytes.
/// @param value Value to encode.
/// @param out Destination bytes.
inline void encodeUint64Be(uint64_t value, uint8_t out[8]) {
  for (unsigned i = 0; i < 8; ++i) out[7U - i] = static_cast<uint8_t>(value >> (i * 8U));
}
/// @brief Decode 2 big-endian bytes as a uint16_t.
/// @param in Source bytes.
/// @return Decoded value.
inline uint16_t decodeUint16Be(const uint8_t in[2]) {
  return static_cast<uint16_t>((static_cast<uint16_t>(in[0]) << 8U) | in[1]);
}
/// @brief Decode 4 big-endian bytes as a uint32_t.
/// @param in Source bytes.
/// @return Decoded value.
inline uint32_t decodeUint32Be(const uint8_t in[4]) {
  uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i) value = (value << 8U) | in[i];
  return value;
}
/// @brief Decode 8 big-endian bytes as a uint64_t.
/// @param in Source bytes.
/// @return Decoded value.
inline uint64_t decodeUint64Be(const uint8_t in[8]) {
  uint64_t value = 0;
  for (unsigned i = 0; i < 8; ++i) value = (value << 8U) | in[i];
  return value;
}
/// @brief Encode an int32_t as 4 little-endian two's-complement bytes.
/// @param value Value to encode.
/// @param out Destination bytes.
inline void encodeInt32Le(int32_t value, uint8_t out[4]) { encodeUint32Le(static_cast<uint32_t>(value), out); }
/// @brief Decode 4 little-endian two's-complement bytes as an int32_t.
/// @param in Source bytes.
/// @return Decoded value.
inline int32_t decodeInt32Le(const uint8_t in[4]) {
  const uint32_t value = decodeUint32Le(in);
  return value <= static_cast<uint32_t>(INT32_MAX) ? static_cast<int32_t>(value) :
      -1 - static_cast<int32_t>(UINT32_MAX - value);
}
/// @brief Encode an int64_t as 8 little-endian two's-complement bytes.
/// @param value Value to encode.
/// @param out Destination bytes.
inline void encodeInt64Le(int64_t value, uint8_t out[8]) { encodeUint64Le(static_cast<uint64_t>(value), out); }
/// @brief Decode 8 little-endian two's-complement bytes as an int64_t.
/// @param in Source bytes.
/// @return Decoded value.
inline int64_t decodeInt64Le(const uint8_t in[8]) {
  const uint64_t value = decodeUint64Le(in);
  return value <= static_cast<uint64_t>(INT64_MAX) ? static_cast<int64_t>(value) :
      -1 - static_cast<int64_t>(UINT64_MAX - value);
}
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559, "IEEE-754 binary32 required");
static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559, "IEEE-754 binary64 required");
/// @brief Encode a float as its 4-byte IEEE-754 binary32 pattern, little-endian.
/// @param value Value to encode.
/// @param out Destination bytes.
inline void encodeFloatLe(float value, uint8_t out[4]) {
  uint32_t raw = 0; std::memcpy(&raw, &value, sizeof(raw)); encodeUint32Le(raw, out);
}
/// @brief Decode a 4-byte little-endian IEEE-754 binary32 pattern.
/// @param in Source bytes.
/// @return Decoded value.
inline float decodeFloatLe(const uint8_t in[4]) {
  const uint32_t raw = decodeUint32Le(in); float value = 0; std::memcpy(&value, &raw, sizeof(value)); return value;
}
/// @brief Encode a double as its 8-byte IEEE-754 binary64 pattern, little-endian.
/// @param value Value to encode.
/// @param out Destination bytes.
inline void encodeDoubleLe(double value, uint8_t out[8]) {
  uint64_t raw = 0; std::memcpy(&raw, &value, sizeof(raw)); encodeUint64Le(raw, out);
}
/// @brief Decode an 8-byte little-endian IEEE-754 binary64 pattern.
/// @param in Source bytes.
/// @return Decoded value.
inline double decodeDoubleLe(const uint8_t in[8]) {
  const uint64_t raw = decodeUint64Le(in); double value = 0; std::memcpy(&value, &raw, sizeof(value)); return value;
}
/// @brief Feed bytes into a running CRC-32 state.
///
/// CRC32/ISO-HDLC: start with 0xFFFFFFFF, update chunks, then XOR 0xFFFFFFFF.
/// data may be null only when length is zero. This is error detection, not security.
/// @param state Running state, without the final XOR.
/// @param data Bytes to add.
/// @param length Number of bytes.
/// @return Updated running state.
inline uint32_t crc32Update(uint32_t state, const uint8_t* data, size_t length) {
  for (size_t i = 0; i < length; ++i) {
    state ^= data[i];
    for (unsigned bit = 0; bit < 8; ++bit)
      state = (state >> 1U) ^ ((state & 1U) ? 0xEDB88320U : 0U);
  }
  return state;
}
/// @brief Compute a complete CRC-32/ISO-HDLC over one buffer.
/// @param data Bytes to check; may be null only when length is zero.
/// @param length Number of bytes.
/// @return Final CRC, including the initial value and final XOR.
inline uint32_t crc32(const uint8_t* data, size_t length) {
  return crc32Update(0xFFFFFFFFU, data, length) ^ 0xFFFFFFFFU;
}
}} // namespace EEPROM24Cxx::memory
