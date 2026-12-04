#pragma once

// Framework-neutral so the host tests exercise the exact conversion used by the
// ESP32 adapters.
#include <cstdint>

namespace eeprom24cxx_cli {
// ESP-IDF I2C calls convert a millisecond timeout with pdMS_TO_TICKS, which
// rounds down, and a FreeRTOS wait of N ticks can end just after N-1 tick
// periods. Passing the requested value unchanged can therefore give up early:
// at a 1 kHz tick a 1 ms timeout may expire almost at once, and at 100 Hz any
// value below 10 ms becomes zero ticks. Return the smallest platform value whose
// tick conversion still waits at least requestedMs, capped at limitMs. Each such
// wait can last up to two ticks longer than requested. ESP-IDF applies the value
// to every wait inside one call (bus lock, each chunk, completion), so a whole
// call can exceed it. A zero tick rate means the platform waits in exact
// milliseconds and returns the request.
constexpr uint32_t rtosTimeoutMs(uint32_t requestedMs, uint32_t tickRateHz, uint32_t limitMs) {
  if (requestedMs == 0 || tickRateHz == 0) return requestedMs < limitMs ? requestedMs : limitMs;
  const uint64_t ticks = (uint64_t{requestedMs} * tickRateHz + 999U) / 1000U + 1U;
  const uint64_t platformMs = (ticks * 1000U + tickRateHz - 1U) / tickRateHz;
  return platformMs < limitMs ? static_cast<uint32_t>(platformMs) : limitMs;
}
} // namespace eeprom24cxx_cli
