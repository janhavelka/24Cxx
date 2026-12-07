#pragma once

// Framework-neutral so the host tests exercise the filter used by the ESP32-S3
// USB Serial/JTAG consoles.
#include <cstdint>

namespace eeprom24cxx_cli {
// usb_serial_jtag_is_connected() samples the start-of-frame (SOF) flag from the
// FreeRTOS tick hook. ESP-IDF 5.4.4 to 6.1 start with a three-tick tolerance for
// ticks without a SOF but refill it only after reporting a disconnect. Once a
// few late or back-to-back tick hooks have used it up, any single tick without
// a SOF reports "disconnected" for about one tick while the host keeps the link
// up. A bench soak read one such sample after 2.6 hours, in a reply the host
// received. Report absence only after the raw flag stayed false for CONFIRM_MS.
// Sample on every owner loop pass so one-tick gaps are bridged; the loop pass is
// bounded by one physical transaction, far below CONFIRM_MS.
class HostPresence {
 public:
  static constexpr uint32_t CONFIRM_MS = 250;

  // Returns 1 while the host is present and 0 after confirmed absence. Before
  // the first present sample it reports 0.
  int8_t sample(bool raw, uint32_t nowMs) {
    if (raw) {
      lastPresentMs_ = nowMs;
      present_ = true;
    } else if (present_ && static_cast<uint32_t>(nowMs - lastPresentMs_) >= CONFIRM_MS) {
      present_ = false;
    }
    return present_ ? 1 : 0;
  }

 private:
  uint32_t lastPresentMs_ = 0;
  bool present_ = false;
};
} // namespace eeprom24cxx_cli
