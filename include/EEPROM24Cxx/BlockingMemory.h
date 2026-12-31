// Copyright (c) 2026 THYMOS Solution s.r.o., Jan Havelka. SPDX-License-Identifier: MIT
/// @file BlockingMemory.h
/// @brief Optional synchronous facade and typed field helpers.
#pragma once
#include "EEPROM24Cxx/EEPROM24Cxx.h"
#include "EEPROM24Cxx/MemoryHelpers.h"

namespace EEPROM24Cxx {
/// @brief Application-provided wait/yield.
///
/// Must return, keep Config::nowMs advancing, and never re-enter this driver.
/// Platform delay/RTOS policy stays with owner. Arguments, in order: requested
/// wait in milliseconds (the facade asks for 1) and the user context given to
/// BlockingMemory.
using WaitMsFn = void (*)(uint32_t milliseconds, void* user);

/// @brief Optional synchronous facade over the cooperative driver.
///
/// The serialized bus owner calls every method. The facade owns neither bus
/// nor driver. It consumes each admitted result and releases borrowed buffers
/// before returning. Successful writes wait for the programming cycle to finish.
/// Failed writes are never retried. Use writeVerify(), fillVerify() or update()
/// with verification for readback.
///
/// Memory methods require Config::nowMs, a bounded application wait callback
/// and a deadline of 1..0x7FFFFFFF ms. Each request alternates one-callback
/// polls with 1 ms waits. The deadline counts from the start of the call: at or
/// after it no transfer starts, also if the task was stopped before the first
/// poll. crc32() shares one deadline across its read requests.
/// waitUntilReady() advances time without admitting a request or accessing the
/// bus. A stalled clock causes a timeout after 1024 consecutive waits. Deadlines
/// cannot preempt a physical callback or a blocked wait.
///
/// While the write cycle of an earlier write still runs, a method with a deadline
/// waits for its end first and uses only the rest of its time for the transfer.
/// If the deadline comes first, it returns TIMEOUT with the detail
/// BusyDetail::WRITE_CYCLE: nothing was sent and lastResult() still belongs to
/// the earlier request. begin() and bind() have no deadline and answer BUSY.
/// So does every method during an active transfer or before its result is taken.
class BlockingMemory {
 public:
  static constexpr uint32_t DEFAULT_TIMEOUT_MS = 1000; ///< Default per-call deadline in milliseconds.

  /// @brief Wrap a driver; neither the driver nor the bus is owned.
  /// @param driver Driver used by every call; must outlive the facade.
  /// @param wait Bounded application wait callback; required by memory methods.
  /// @param user Context passed to @p wait.
  BlockingMemory(EEPROM24Cxx& driver, WaitMsFn wait, void* user = nullptr)
      : _driver(driver), _wait(wait), _waitUser(user) {}
  BlockingMemory(const BlockingMemory&) = delete;
  BlockingMemory& operator=(const BlockingMemory&) = delete;
  /// @brief Forward to EEPROM24Cxx::begin().
  /// @param config Configuration to copy.
  /// @return Same as EEPROM24Cxx::begin().
  Status begin(const Config& config) { return _driver.begin(config); }
  /// @brief Alias of begin().
  /// @param config Configuration to copy.
  /// @return Same as EEPROM24Cxx::begin().
  Status init(const Config& config) { return begin(config); }
  /// @brief Forward to EEPROM24Cxx::bind().
  /// @param config Configuration to copy.
  /// @return Same as EEPROM24Cxx::bind().
  Status bind(const Config& config) { return _driver.bind(config); }
  /// @brief Forward to EEPROM24Cxx::end().
  void end() { _driver.end(); }
  /// @brief Access the wrapped driver.
  /// @return Driver reference.
  EEPROM24Cxx& driver() { return _driver; }
  /// @brief Access the wrapped driver.
  /// @return Driver reference.
  const EEPROM24Cxx& driver() const { return _driver; }
  /// @brief Return the evidence of the latest facade request.
  ///
  /// Most recent admitted request. Preflight failures and waitUntilReady do not
  /// overwrite this evidence. crc32 reports the most recent read chunk here.
  /// @return Copy of the latest consumed TransferResult.
  TransferResult lastResult() const { return _last; }

  /// @brief Read a range in bounded chunks.
  /// @param address First memory address.
  /// @param data Destination buffer; on failure it may hold an earlier prefix.
  /// @param length Bytes to read.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Terminal status, or a preflight/admission failure.
  Status read(uint32_t address, uint8_t* data, size_t length, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Read one byte.
  /// @param address Memory address.
  /// @param value Receives the byte; unchanged on failure.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Terminal status, or a preflight/admission failure.
  Status readByte(uint32_t address, uint8_t& value, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Read a nonempty range that fits one transaction.
  /// @param address First memory address.
  /// @param data Destination buffer.
  /// @param length Bytes, within one bank and maxReadDataBytes().
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return INVALID_PARAM when more than one transaction is needed; otherwise as read().
  Status readOnce(uint32_t address, uint8_t* data, size_t length, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Read from the tracked internal pointer.
  /// @param data Destination buffer.
  /// @param length Bytes, not crossing the current bank.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Terminal status, or a preflight/admission failure (see EEPROM24Cxx::startCurrentRead()).
  Status readCurrentAddress(uint8_t* data, size_t length, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Read one byte from the tracked internal pointer.
  /// @param value Receives the byte; unchanged on failure.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as readCurrentAddress(uint8_t*, size_t, uint32_t).
  Status readCurrentAddress(uint8_t& value, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Write a range and wait out every write cycle; no readback.
  /// @param address First memory address.
  /// @param data Source bytes.
  /// @param length Bytes to write.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Terminal status, or a preflight/admission failure.
  Status write(uint32_t address, const uint8_t* data, size_t length, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Write one byte and wait out its write cycle.
  /// @param address Memory address.
  /// @param value Byte to write.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeByte(uint32_t address, uint8_t value, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Write a nonempty range that fits one page and one transaction.
  /// @param address First memory address.
  /// @param data Source bytes.
  /// @param length Bytes, within one page, bank and maxWriteDataBytes().
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return INVALID_PARAM when more than one transaction is needed; otherwise as write().
  Status writeOnce(uint32_t address, const uint8_t* data, size_t length, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Fill a range with one byte value; no readback.
  /// @param address First memory address.
  /// @param value Byte written to every address.
  /// @param length Bytes to fill.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Terminal status, or a preflight/admission failure.
  Status fill(uint32_t address, uint8_t value, size_t length, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Compare memory with expected bytes; no write.
  /// @param address First memory address.
  /// @param expected Expected bytes.
  /// @param length Bytes to compare.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Ok, VERIFY_MISMATCH (see lastResult()), or another failure.
  Status verify(uint32_t address, const uint8_t* expected, size_t length, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Compare a nonempty range that fits one read transaction.
  /// @param address First memory address.
  /// @param expected Expected bytes.
  /// @param length Bytes, within one bank and maxReadDataBytes().
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return INVALID_PARAM when more than one transaction is needed; otherwise as verify().
  Status verifyOnce(uint32_t address, const uint8_t* expected, size_t length, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Write a range, then read back the whole range.
  /// @param address First memory address.
  /// @param data Source bytes.
  /// @param length Bytes to write.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Ok only when readback matched; otherwise the terminal,
  ///         preflight or admission failure.
  Status writeVerify(uint32_t address, const uint8_t* data, size_t length, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Fill a range, then read back the whole range.
  /// @param address First memory address.
  /// @param value Byte written to every address.
  /// @param length Bytes to fill.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Ok only when readback matched; otherwise the terminal,
  ///         preflight or admission failure.
  Status fillVerify(uint32_t address, uint8_t value, size_t length, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Compare-before-write update; verifies by default.
  /// @param address First memory address.
  /// @param data Desired bytes.
  /// @param length Bytes to update.
  /// @param verify True (default) to read back the whole range.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Terminal status, or a preflight/admission failure.
  Status update(uint32_t address, const uint8_t* data, size_t length,
                bool verify = true, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Update one byte, writing only if it differs; verifies by default.
  /// @param address Memory address.
  /// @param value Desired byte.
  /// @param verify True (default) to read back the byte.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as update().
  Status updateByte(uint32_t address, uint8_t value, bool verify = true,
                    uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Read the Identification Page (see EEPROM24Cxx::startReadIdentificationPage()).
  /// @param offset First byte in the page.
  /// @param data Destination buffer; on failure it may hold an earlier prefix.
  /// @param length Bytes to read; the range must stay in the page.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Terminal status, or a preflight/admission failure such as UNSUPPORTED.
  Status readIdentificationPage(uint32_t offset, uint8_t* data, size_t length, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Write the Identification Page and wait out every write cycle; no readback.
  /// @param offset First byte in the page.
  /// @param data Source bytes.
  /// @param length Bytes to write; the range must stay in the page.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Terminal status, or a preflight/admission failure such as UNSUPPORTED.
  Status writeIdentificationPage(uint32_t offset, const uint8_t* data, size_t length, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Write the Identification Page, then read back the whole range.
  /// @param offset First byte in the page.
  /// @param data Source bytes.
  /// @param length Bytes to write; the range must stay in the page.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Ok only when readback matched; otherwise as writeIdentificationPage().
  Status writeVerifyIdentificationPage(uint32_t offset, const uint8_t* data, size_t length,
                                       uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Read the unique ID that the factory wrote (see EEPROM24Cxx::startReadUniqueId()).
  /// @param id Receives the 8 bytes; unchanged on failure.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Terminal status, or a preflight/admission failure such as UNSUPPORTED.
  Status readUniqueId(uint8_t (&id)[cmd::UNIQUE_ID_BYTES], uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Read the lock state of the Identification Page (see EEPROM24Cxx::startReadIdentificationLock()).
  /// @param state Receives the state; unchanged on failure.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Terminal status, or a preflight/admission failure such as UNSUPPORTED.
  Status readIdentificationLock(IdentificationLock& state, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief PERMANENT lock of the Identification Page. Nothing can undo it.
  ///
  /// Sends the command once; see EEPROM24Cxx::startLockIdentificationPagePermanently().
  /// lastResult() says whether the chip confirmed the lock. After a failure the
  /// page may be locked. This call did not lock it if its own result has the
  /// evidence NOT_COMMITTED or NOT_APPLICABLE (nothing was sent), or if it returns
  /// TIMEOUT with the detail BusyDetail::WRITE_CYCLE. Even then the page can be
  /// locked since an earlier time. After a refusal such as ALREADY_SENT,
  /// lastResult() belongs to an earlier request.
  /// @param consent Must be PermanentLock::LOCK_IDENTIFICATION_PAGE_FOREVER.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Terminal status, or a preflight/admission failure such as ALREADY_SENT.
  Status lockIdentificationPagePermanently(PermanentLock consent, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Wait for a residual write-cycle barrier to elapse.
  ///
  /// Explicitly wait out an idle residual write barrier after an earlier fault.
  /// No probing, memory traffic or replay; retained/active work must be handled first.
  /// The deadline includes application waits, even if the barrier expires during one.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Ok when no barrier remains; BUSY with active work or a retained
  ///         result; TIMEOUT on deadline or a stalled clock; preflight failures.
  Status waitUntilReady(uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);
  /// @brief Compute CRC-32/ISO-HDLC over a memory range.
  ///
  /// Whole-range CRC with fixed memory. Output is unchanged unless the full
  /// range succeeds. One deadline covers all chunks, including application waits.
  /// @param address First memory address.
  /// @param length Bytes to cover.
  /// @param value Receives the CRC; unchanged on failure.
  /// @param timeoutMs Deadline for the whole range, 1..0x7FFFFFFF ms.
  /// @return Ok; a preflight failure, ADDRESS_OUT_OF_RANGE, TIMEOUT or a
  ///         chunk read failure.
  Status crc32(uint32_t address, size_t length, uint32_t& value, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);

  /// @brief Alias of readByte().
  /// @param address Memory address.
  /// @param value Receives the byte; unchanged on failure.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as readByte().
  Status readUint8(uint32_t address, uint8_t& value, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS) {
    return readByte(address, value, timeoutMs);
  }
  /// @brief Alias of writeByte().
  /// @param address Memory address.
  /// @param value Byte to write.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as writeByte().
  Status writeUint8(uint32_t address, uint8_t value, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS) {
    return writeByte(address, value, timeoutMs);
  }
  /// @brief Read one byte as a boolean; any nonzero value is true.
  /// @param address Memory address.
  /// @param value Receives the result; unchanged on failure.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as readByte().
  Status readBool(uint32_t address, bool& value, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS) {
    uint8_t raw = 0;
    const Status status = readByte(address, raw, timeoutMs);
    if (status.ok()) value = raw != 0;
    return status;
  }
  /// @brief Write a boolean as one byte, 1 or 0.
  /// @param address Memory address.
  /// @param value Value to store.
  /// @param timeoutMs Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as writeByte().
  Status writeBool(uint32_t address, bool value, uint32_t timeoutMs = DEFAULT_TIMEOUT_MS) {
    return writeByte(address, value ? uint8_t{1} : uint8_t{0}, timeoutMs);
  }
  /// @brief Read a little-endian uint16_t.
  /// @param a First memory address.
  /// @param v Receives the value; unchanged on failure.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as read().
  Status readUint16Le(uint32_t a, uint16_t& v, uint32_t t = DEFAULT_TIMEOUT_MS) { return readValue<2>(a, v, t, memory::decodeUint16Le); }
  /// @brief Read a little-endian uint32_t.
  /// @param a First memory address.
  /// @param v Receives the value; unchanged on failure.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as read().
  Status readUint32Le(uint32_t a, uint32_t& v, uint32_t t = DEFAULT_TIMEOUT_MS) { return readValue<4>(a, v, t, memory::decodeUint32Le); }
  /// @brief Read a little-endian uint64_t.
  /// @param a First memory address.
  /// @param v Receives the value; unchanged on failure.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as read().
  Status readUint64Le(uint32_t a, uint64_t& v, uint32_t t = DEFAULT_TIMEOUT_MS) { return readValue<8>(a, v, t, memory::decodeUint64Le); }
  /// @brief Read a big-endian uint16_t.
  /// @param a First memory address.
  /// @param v Receives the value; unchanged on failure.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as read().
  Status readUint16Be(uint32_t a, uint16_t& v, uint32_t t = DEFAULT_TIMEOUT_MS) { return readValue<2>(a, v, t, memory::decodeUint16Be); }
  /// @brief Read a big-endian uint32_t.
  /// @param a First memory address.
  /// @param v Receives the value; unchanged on failure.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as read().
  Status readUint32Be(uint32_t a, uint32_t& v, uint32_t t = DEFAULT_TIMEOUT_MS) { return readValue<4>(a, v, t, memory::decodeUint32Be); }
  /// @brief Read a big-endian uint64_t.
  /// @param a First memory address.
  /// @param v Receives the value; unchanged on failure.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as read().
  Status readUint64Be(uint32_t a, uint64_t& v, uint32_t t = DEFAULT_TIMEOUT_MS) { return readValue<8>(a, v, t, memory::decodeUint64Be); }
  /// @brief Read a little-endian two's-complement int32_t.
  /// @param a First memory address.
  /// @param v Receives the value; unchanged on failure.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as read().
  Status readInt32Le(uint32_t a, int32_t& v, uint32_t t = DEFAULT_TIMEOUT_MS) { return readValue<4>(a, v, t, memory::decodeInt32Le); }
  /// @brief Read a little-endian two's-complement int64_t.
  /// @param a First memory address.
  /// @param v Receives the value; unchanged on failure.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as read().
  Status readInt64Le(uint32_t a, int64_t& v, uint32_t t = DEFAULT_TIMEOUT_MS) { return readValue<8>(a, v, t, memory::decodeInt64Le); }
  /// @brief Read a little-endian IEEE-754 binary32 float.
  /// @param a First memory address.
  /// @param v Receives the value; unchanged on failure.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as read().
  Status readFloatLe(uint32_t a, float& v, uint32_t t = DEFAULT_TIMEOUT_MS) { return readValue<4>(a, v, t, memory::decodeFloatLe); }
  /// @brief Read a little-endian IEEE-754 binary64 double.
  /// @param a First memory address.
  /// @param v Receives the value; unchanged on failure.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as read().
  Status readDoubleLe(uint32_t a, double& v, uint32_t t = DEFAULT_TIMEOUT_MS) { return readValue<8>(a, v, t, memory::decodeDoubleLe); }
  /// @brief Write a little-endian uint16_t.
  /// @param a First memory address.
  /// @param v Value to store.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeUint16Le(uint32_t a, uint16_t v, uint32_t t = DEFAULT_TIMEOUT_MS) { return writeValue<2>(a, v, t, memory::encodeUint16Le); }
  /// @brief Write a little-endian uint32_t.
  /// @param a First memory address.
  /// @param v Value to store.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeUint32Le(uint32_t a, uint32_t v, uint32_t t = DEFAULT_TIMEOUT_MS) { return writeValue<4>(a, v, t, memory::encodeUint32Le); }
  /// @brief Write a little-endian uint64_t.
  /// @param a First memory address.
  /// @param v Value to store.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeUint64Le(uint32_t a, uint64_t v, uint32_t t = DEFAULT_TIMEOUT_MS) { return writeValue<8>(a, v, t, memory::encodeUint64Le); }
  /// @brief Write a big-endian uint16_t.
  /// @param a First memory address.
  /// @param v Value to store.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeUint16Be(uint32_t a, uint16_t v, uint32_t t = DEFAULT_TIMEOUT_MS) { return writeValue<2>(a, v, t, memory::encodeUint16Be); }
  /// @brief Write a big-endian uint32_t.
  /// @param a First memory address.
  /// @param v Value to store.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeUint32Be(uint32_t a, uint32_t v, uint32_t t = DEFAULT_TIMEOUT_MS) { return writeValue<4>(a, v, t, memory::encodeUint32Be); }
  /// @brief Write a big-endian uint64_t.
  /// @param a First memory address.
  /// @param v Value to store.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeUint64Be(uint32_t a, uint64_t v, uint32_t t = DEFAULT_TIMEOUT_MS) { return writeValue<8>(a, v, t, memory::encodeUint64Be); }
  /// @brief Write a little-endian two's-complement int32_t.
  /// @param a First memory address.
  /// @param v Value to store.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeInt32Le(uint32_t a, int32_t v, uint32_t t = DEFAULT_TIMEOUT_MS) { return writeValue<4>(a, v, t, memory::encodeInt32Le); }
  /// @brief Write a little-endian two's-complement int64_t.
  /// @param a First memory address.
  /// @param v Value to store.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeInt64Le(uint32_t a, int64_t v, uint32_t t = DEFAULT_TIMEOUT_MS) { return writeValue<8>(a, v, t, memory::encodeInt64Le); }
  /// @brief Write a little-endian IEEE-754 binary32 float.
  /// @param a First memory address.
  /// @param v Value to store.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeFloatLe(uint32_t a, float v, uint32_t t = DEFAULT_TIMEOUT_MS) { return writeValue<4>(a, v, t, memory::encodeFloatLe); }
  /// @brief Write a little-endian IEEE-754 binary64 double.
  /// @param a First memory address.
  /// @param v Value to store.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeDoubleLe(uint32_t a, double v, uint32_t t = DEFAULT_TIMEOUT_MS) { return writeValue<8>(a, v, t, memory::encodeDoubleLe); }
  // MB85RC TypedMemory spelling, with an explicit storage width.
  /// @brief MB85RC spelling of readFloatLe().
  /// @param a First memory address.
  /// @param v Receives the value; unchanged on failure.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as read().
  Status readFloat32Le(uint32_t a, float& v, uint32_t t = DEFAULT_TIMEOUT_MS) { return readFloatLe(a, v, t); }
  /// @brief MB85RC spelling of readDoubleLe().
  /// @param a First memory address.
  /// @param v Receives the value; unchanged on failure.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as read().
  Status readFloat64Le(uint32_t a, double& v, uint32_t t = DEFAULT_TIMEOUT_MS) { return readDoubleLe(a, v, t); }
  /// @brief MB85RC spelling of writeFloatLe().
  /// @param a First memory address.
  /// @param v Value to store.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeFloat32Le(uint32_t a, float v, uint32_t t = DEFAULT_TIMEOUT_MS) { return writeFloatLe(a, v, t); }
  /// @brief MB85RC spelling of writeDoubleLe().
  /// @param a First memory address.
  /// @param v Value to store.
  /// @param t Deadline, 1..0x7FFFFFFF ms.
  /// @return Same as write().
  Status writeFloat64Le(uint32_t a, double v, uint32_t t = DEFAULT_TIMEOUT_MS) { return writeDoubleLe(a, v, t); }

 private:
  static constexpr unsigned MAX_STALLED_WAITS = 1024;
  EEPROM24Cxx& _driver;
  WaitMsFn _wait;
  void* _waitUser;
  TransferResult _last{};
  uint32_t now() const;
  static Status busy(BusyDetail detail);
  Status validateBlocking(uint32_t timeout) const;
  Status singleChunk(uint32_t address, size_t length, bool writing) const;
  void observeClock(uint32_t& previous, unsigned& stalled) const;
  Status runAdmitted(uint32_t started);
  Status settleWriteCycle(uint32_t started, uint32_t timeoutMs); ///< Wait without bus traffic.
  template <typename Admit>
  Status run(uint32_t timeout, Admit admit) {
    const Status preflight = validateBlocking(timeout);
    return preflight.ok() ? runFrom(now(), timeout, admit) : preflight;
  }
  template <typename Admit>
  Status runFrom(uint32_t started, uint32_t timeout, Admit admit) {
    Status admitted = admit();
    const int32_t writeCycle = static_cast<int32_t>(BusyDetail::WRITE_CYCLE);
    if (admitted.is(Err::BUSY) && admitted.detail == writeCycle) {
      if (!settleWriteCycle(started, timeout).ok())
        return Status::Error(Err::TIMEOUT, "Earlier write cycle outlasted the deadline", writeCycle);
      admitted = admit();
    }
    return admitted.ok() ? runAdmitted(started) : admitted;
  }
  template <size_t N, typename Value, typename Decode>
  Status readValue(uint32_t address, Value& value, uint32_t timeout, Decode decode) {
    uint8_t bytes[N]{};
    const Status status = read(address, bytes, N, timeout);
    if (status.ok()) value = decode(bytes);
    return status;
  }
  template <size_t N, typename Value, typename Encode>
  Status writeValue(uint32_t address, Value value, uint32_t timeout, Encode encode) {
    uint8_t bytes[N]{};
    encode(value, bytes);
    return write(address, bytes, N, timeout);
  }
};
} // namespace EEPROM24Cxx
