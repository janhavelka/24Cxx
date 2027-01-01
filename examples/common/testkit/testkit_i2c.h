// Shared I2C bus of the device libraries: the result of a transfer, the interface, the times and the bus reset.
// README.md of this folder says how to use it. No framework header, no heap, no exceptions. One task owns the bus.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace testkit {

// ---------------------------------------------------------------- result (D04, D05)
enum class I2cCause : uint8_t {
  Ok,
  Nack,     // nobody acknowledged the address. Only a probe can prove that
  Timeout,  // the framework said so
  Error,    // everything else, also fewer bytes than asked for
};

struct I2cResult {
  I2cCause cause = I2cCause::Error;
  bool sent = false;       // false: refused before the bus was touched, raw says why
  bool maybeNack = false;  // the framework uses this error for a missing acknowledge, and for other causes too
  bool late = false;       // took longer than the limit. Cause and data stay valid
  int32_t raw = 0;         // esp_err_t, for Wire the number of endTransmission(). For a short read the received bytes
  size_t received = 0;     // bytes that came from the device
  uint32_t tookUs = 0;
  constexpr bool ok() const { return cause == I2cCause::Ok; }
  /// True: no device got data. False after an error: nobody knows whether a write happened.
  constexpr bool noEffect() const { return !sent || cause == I2cCause::Nack; }
};

enum class I2cLines : uint8_t { Free, SdaLow, SclLow, NotTried };

struct I2cReset {
  I2cLines lines = I2cLines::NotTried;
  int32_t driver = 0;  // esp_err_t of the driver when it was stopped and started again
  constexpr bool ok() const { return lines == I2cLines::Free && driver == 0; }
};

// ---------------------------------------------------------------- interface
class I2cBus {
 public:
  I2cResult write(uint8_t address, const uint8_t* data, size_t size, uint32_t limitMs) {
    return transfer(address, data, size, nullptr, 0, limitMs);
  }
  I2cResult read(uint8_t address, uint8_t* data, size_t size, uint32_t limitMs) {
    return transfer(address, nullptr, 0, data, size, limitMs);
  }
  /// Write, repeated start, read. A size of 0 leaves that half out, without both it is a probe.
  /// Any address up to 0x7F, also 0x00 and the reserved ones. Every transfer is tried once. rx counts only if the result is ok().
  virtual I2cResult transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs) = 0;
  /// Address byte of a write and Stop, at 100 kHz.
  virtual I2cResult probe(uint8_t address, uint32_t limitMs) = 0;
  /// Frees the lines and starts the driver again with the same settings.
  virtual I2cReset reset(bool nineOnes = false) = 0;

 protected:
  ~I2cBus() = default;
};

// ---------------------------------------------------------------- times (D05, D24)
/// SCL is low for half of the period, counted in clocks of the source: 80 MHz on ESP32 and S2, 40 MHz on S3.
constexpr uint32_t i2cSclLowNs(uint32_t sourceHz, uint32_t busHz) {
  const uint64_t divider = sourceHz / (uint64_t{busHz} * 1024) + 1;
  return static_cast<uint32_t>(sourceHz / divider / busHz / 2 * divider * 1000000000 / sourceHz);
}
/// 400 kHz gives 1250 ns, but Fast mode asks for 1300 ns.
constexpr uint32_t I2C_DEFAULT_HZ = 380000;
static_assert(i2cSclLowNs(80000000, I2C_DEFAULT_HZ) >= 1300 && i2cSclLowNs(40000000, I2C_DEFAULT_HZ) >= 1300, "D24");

/// Rounded up and never 0. pdMS_TO_TICKS() rounds down, so 5 ms at 100 Hz would not wait at all.
constexpr uint32_t i2cTicks(uint32_t ms, uint32_t tickHz) {
  const uint64_t ticks = (uint64_t{ms} * tickHz + 999) / 1000;
  return ticks == 0 ? 1 : ticks > INT32_MAX ? INT32_MAX : static_cast<uint32_t>(ticks);
}
/// Smallest time that pdMS_TO_TICKS() turns into these ticks.
constexpr uint32_t i2cTicksToMs(uint32_t ticks, uint32_t tickHz) {
  return static_cast<uint32_t>((uint64_t{ticks} * 1000 + tickHz - 1) / tickHz);
}
/// Limit for the framework in ms. A wait of one tick can end after a few us, and a limit below the time of the frame would
/// cut it off. So the framework waits at least as long as the frame needs. Wire takes 65535 ms at most.
constexpr uint32_t i2cWaitMs(size_t bytes, uint32_t limitMs, uint32_t busHz, uint32_t tickHz) {
  const uint64_t clocks = (uint64_t{bytes} + 2) * 9 + 3;  // two address bytes, Start, repeated start, Stop
  const uint32_t frame = i2cTicks(static_cast<uint32_t>((clocks * 1000 + busHz - 1) / busHz), tickHz) + 1;
  const uint32_t limit = i2cTicks(limitMs, tickHz), most = 65535 * tickHz / 1000;
  const uint32_t ticks = limit > frame ? limit : frame;
  return i2cTicksToMs(ticks < most ? ticks : most, tickHz);
}
/// Longest time of one transfer in ms, for Wire and for ESP-IDF on ESP32-S2 and S3. The driver waits for each full FIFO of 32
/// bytes, for the end, after a NACK for the Stop, and up to twice 50 ms for its own bus clear. Without the time that other
/// tasks take, and only true if one task uses the bus. A probe is 0, 0 at 100000 Hz.
constexpr uint32_t i2cLongestMs(size_t txSize, size_t rxSize, uint32_t limitMs, uint32_t busHz, uint32_t tickHz) {
  const uint32_t wait = i2cTicks(i2cWaitMs(txSize + rxSize, limitMs, busHz, tickHz), tickHz);
  const uint32_t waits = static_cast<uint32_t>(txSize / 32 + rxSize / 32) + 2;
  return i2cTicksToMs(wait * waits + 1 + 2 * (i2cTicks(50, tickHz) + 1), tickHz);
}

// ---------------------------------------------------------------- bus reset (D19)
/// Two open drain lines. Released means that only the pull-up holds the line high. Nothing may drive a line high.
class I2cPins {
 public:
  virtual void setSda(bool released) = 0;
  virtual void setScl(bool released) = 0;
  virtual bool isSdaHigh() = 0;
  virtual bool isSclHigh() = 0;
  virtual void waitUs(uint32_t us) = 0;

 protected:
  ~I2cPins() = default;
};

constexpr uint32_t I2C_STRETCH_US = 35000;  // for all clocks together. A chip on SMBus lets SCL go after 35 ms

/// Ends a transfer that was cut off. A clock before the Start could give a chip the last bits of a byte that it then writes,
/// so there is only one while a chip holds SDA low. Takes at most 36 ms and leaves both lines released.
/// nineOnes: some chips (MCP45HVX1) want nine 1 bits and a second Start.
inline I2cLines i2cFreeLines(I2cPins& pins, bool nineOnes = false) {
  constexpr uint32_t HALF_US = 10;  // slow enough for weak pull-ups
  uint32_t patience = I2C_STRETCH_US;
  const auto sda = [&](bool released) {
    pins.setSda(released);
    pins.waitUs(HALF_US);
  };
  const auto down = [&] {
    pins.setScl(false);
    pins.waitUs(HALF_US);
  };
  const auto up = [&] {
    pins.setScl(true);
    for (; !pins.isSclHigh(); patience -= HALF_US) {
      if (patience < HALF_US) return pins.setSda(true), false;
      pins.waitUs(HALF_US);
    }
    pins.waitUs(HALF_US);
    return true;
  };
  sda(true);
  if (!up()) return I2cLines::SclLow;
  for (int i = 0; i < 9 && !pins.isSdaHigh(); ++i) {
    down();
    if (!up()) return I2cLines::SclLow;
  }
  if (!pins.isSdaHigh()) return I2cLines::SdaLow;
  sda(false);  // Start
  down();
  if (nineOnes) {
    sda(true);
    for (int i = 0; i < 9; ++i) {
      if (!up()) return I2cLines::SclLow;
      down();
    }
    if (!up()) return I2cLines::SclLow;
    sda(false);  // Start
    down();
  }
  if (!up()) return I2cLines::SclLow;
  sda(true);  // Stop
  return !pins.isSclHigh() ? I2cLines::SclLow : pins.isSdaHigh() ? I2cLines::Free : I2cLines::SdaLow;
}

}  // namespace testkit
