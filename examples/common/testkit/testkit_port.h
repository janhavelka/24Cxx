// Ports for testkit::Console: Arduino (Serial on UART, USB Serial/JTAG or USB CDC) and ESP-IDF (its console port).
//   testkit::BoardPort port;   then   port.begin();   before Console::start()
#pragma once

#include "testkit_console.h"

#ifndef TESTKIT_RX_BYTES
#define TESTKIT_RX_BYTES 512  // receive buffer that the port asks its driver for
#endif

namespace testkit {

/// A USB driver drops input without a word when its queue is full, up to one packet at a time. So less room than one
/// packet counts as lost input (K02). Nobody knows where the gap is, so all that waits is dropped with it.
constexpr size_t USB_PACKET = 64;
constexpr bool mayHaveLost(size_t waiting, size_t size) { return waiting + USB_PACKET > size; }

class Intake {
 public:
  /// lost: the driver said so, or its queue was too full. byte() gives the next byte or -1.
  template <class Byte>
  int read(bool lost, Byte&& byte) {
    if (lost) dropping_ = true;
    if (!dropping_) {
      const int c = byte();
      return c < 0 ? int{Port::NONE} : c;
    }
    for (size_t i = 0; i < 1024; ++i) {
      if (byte() >= 0) continue;
      dropping_ = false;
      return Port::LOST;
    }
    return Port::NONE;
  }

 private:
  bool dropping_ = false;
};

/// The host closed the port or the cable is out. The USB frame counter misses single frames on a good line too.
class HostWatch {
 public:
  bool gone(bool here, uint32_t now) {
    if (here) {
      seen_ = now;
      there_ = true;
    }
    if (!there_ || now - seen_ < 200) return false;
    there_ = false;
    return true;
  }

 private:
  uint32_t seen_ = 0;
  bool there_ = false;
};

}  // namespace testkit

#if defined(ESP_PLATFORM)

#include <esp_log.h>
#include <esp_mac.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sdkconfig.h>

#if defined(ARDUINO)
#include <Arduino.h>
#if ARDUINO_USB_CDC_ON_BOOT && !ARDUINO_USB_MODE
#include <tusb.h>
#endif
#elif CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include <driver/usb_serial_jtag.h>
#elif CONFIG_ESP_CONSOLE_USB_CDC
#include <esp_private/usb_console.h>
#include <esp_rom_sys.h>
#elif CONFIG_ESP_CONSOLE_UART
#include <driver/uart.h>
#else
#error "The console needs a port: UART0, USB CDC or USB Serial/JTAG (menuconfig, channel for console output)"
#endif
#if !defined(ARDUINO)
#include <esp_idf_version.h>
#endif

namespace testkit {

class BoardPort final : public Port {
 public:
  /// Opens the port and switches the log lines of ESP-IDF and the Arduino core off, because they would stand inside records.
  void begin(uint32_t baud = 115200) {
    uint8_t mac[6] = {};
    esp_efuse_mac_get_default(mac);
    for (size_t i = 0; i < 6; ++i) board[i] = "0123456789abcdef"[mac[3 + i / 2] >> (i % 2 ? 0 : 4) & 15];
    target = CONFIG_IDF_TARGET;
#if defined(ARDUINO)
    framework = "arduino";
    frameworkVersion = ESP_ARDUINO_VERSION_STR;
#else
    framework = "esp-idf";
    frameworkVersion = esp_get_idf_version();
#endif
    open(baud);
    esp_log_level_set("*", ESP_LOG_NONE);
#if defined(ARDUINO)
    // log_e() of the core prints past Serial, with ets_printf() straight into UART0 and USB Serial/JTAG. This closes both.
    uartSetDebug(nullptr);
#endif
  }
  uint32_t now() override { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }
  void sleep() override { vTaskDelay(1); }
  uint32_t random() override { return esp_random(); }

#if defined(ARDUINO) && ARDUINO_USB_CDC_ON_BOOT
  // ------------------------------------------------------------ Arduino, native USB
  int read() override {
    if (watch_.gone(isHere(), now())) return GONE;
    return intake_.read(mayHaveLost(static_cast<size_t>(Serial.available()), TESTKIT_RX_BYTES), [] { return Serial.read(); });
  }
  size_t write(const char* data, size_t size) override {
    // Without a host HWCDC throws old bytes away to take new ones, so it gets only what fits.
    const int room = Serial.availableForWrite();
    if (room <= 0) {
      (void)static_cast<bool>(Serial);  // HWCDC starts its stopped interrupt here
      return 0;
    }
    return Serial.write(reinterpret_cast<const uint8_t*>(data), size < static_cast<size_t>(room) ? size : static_cast<size_t>(room));
  }

 private:
  void open(uint32_t baud) {
    Serial.setRxBufferSize(TESTKIT_RX_BYTES);
    Serial.setTxTimeoutMs(0);
    Serial.begin(baud);
  }
#if ARDUINO_USB_MODE
  static bool isHere() { return HWCDC::isPlugged(); }  // the chip does not see that a program closed the port
#else
  static bool isHere() { return tud_cdc_n_connected(0); }
#endif

#elif defined(ARDUINO)
  // ------------------------------------------------------------ Arduino, UART
  int read() override {
    const bool lost = lost_;
    if (lost) lost_ = false;
    return intake_.read(lost, [] { return Serial.read(); });
  }
  size_t write(const char* data, size_t size) override {
    const int room = Serial.availableForWrite();  // more would wait
    if (room <= 0) return 0;
    return Serial.write(reinterpret_cast<const uint8_t*>(data), size < static_cast<size_t>(room) ? size : static_cast<size_t>(room));
  }

 private:
  void open(uint32_t baud) {
    Serial.setRxBufferSize(TESTKIT_RX_BYTES);
    Serial.begin(baud);
    Serial.onReceiveError([this](hardwareSerial_error_t error) {
      if (error == UART_FIFO_OVF_ERROR) lost_ = true;
    });
  }
  volatile bool lost_ = false;

#elif CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
  // ------------------------------------------------------------ ESP-IDF, USB Serial/JTAG
  int read() override {
    if (watch_.gone(usb_serial_jtag_is_connected(), now())) return GONE;
    // The driver does not tell how full its queue is. The bytes since it was empty are at least as many.
    return intake_.read(mayHaveLost(sinceEmpty_, TESTKIT_RX_BYTES), [this] { return next(); });
  }
  size_t write(const char* data, size_t size) override {
    const int n = usb_serial_jtag_write_bytes(data, size, 0);  // all or nothing
    return n > 0 ? static_cast<size_t>(n) : 0;
  }

 private:
  void open(uint32_t) {
    usb_serial_jtag_driver_config_t config = {};
    config.tx_buffer_size = 256;
    config.rx_buffer_size = TESTKIT_RX_BYTES;
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&config));
  }
  int next() {
    if (at_ == size_) {
      const int n = usb_serial_jtag_read_bytes(data_, sizeof(data_), 0);
      at_ = 0;
      size_ = n > 0 ? static_cast<uint8_t>(n) : 0;
      if (!size_) {
        sinceEmpty_ = 0;
        return -1;
      }
    }
    ++sinceEmpty_;
    return data_[at_++];
  }
  uint8_t data_[USB_PACKET];
  uint8_t at_ = 0, size_ = 0;
  size_t sinceEmpty_ = 0;

#elif CONFIG_ESP_CONSOLE_USB_CDC
  // ------------------------------------------------------------ ESP-IDF, USB CDC of the ROM
  // The ROM does not tell that the host closed the port. The time limit of a line and 0x18 have to do.
  static_assert(CONFIG_ESP_CONSOLE_USB_CDC_RX_BUF_SIZE >= 256, "sdkconfig.defaults needs CONFIG_ESP_CONSOLE_USB_CDC_RX_BUF_SIZE=256 (K02)");
  int read() override {
    // The ROM keeps 27 bytes more than this number and drops the rest.
    return intake_.read(esp_usb_console_available_for_read() >= CONFIG_ESP_CONSOLE_USB_CDC_RX_BUF_SIZE, [] {
      char c = 0;
      return esp_usb_console_read_buf(&c, 1) == 1 ? static_cast<uint8_t>(c) : -1;
    });
  }
  /// The ROM waits up to 100 ms if the host has not taken the packet before. So the next one goes when that one is gone,
  /// and without that sign ten times a second, because after a new start of the host the sign never comes.
  size_t write(const char* data, size_t size) override {
    for (int i = 0; !free_ && i < 20; ++i) {
      free_ = esp_usb_console_write_available();
      if (!free_ && now() - sentAt_ > 2) break;
      if (!free_) esp_rom_delay_us(50);
    }
    if (!free_ && now() - sentAt_ < 100) return 0;
    if (size > USB_PACKET) size = USB_PACKET;
    const ssize_t n = esp_usb_console_write_buf(data, size);
    // Only full packets and lines go out alone, "> " does not.
    if (n > 0 && size < USB_PACKET && data[size - 1] != '\n') esp_usb_console_flush();
    free_ = false;
    sentAt_ = now();
    return n > 0 ? static_cast<size_t>(n) : 0;
  }

 private:
  void open(uint32_t) {}
  uint32_t sentAt_ = 0;
  bool free_ = true;

#else
  // ------------------------------------------------------------ ESP-IDF, UART
  int read() override {
    // A full buffer only holds the input back. An overflow of the FIFO loses it, a full event queue may have lost that word.
    bool lost = uxQueueSpacesAvailable(events_) == 0;
    uart_event_t event;
    while (xQueueReceive(events_, &event, 0) == pdTRUE) lost = lost || event.type == UART_FIFO_OVF;
    return intake_.read(lost, [] {
      uint8_t c = 0;
      return uart_read_bytes(NUMBER, &c, 1, 0) == 1 ? c : -1;
    });
  }
  size_t write(const char* data, size_t size) override {
    const int n = uart_tx_chars(NUMBER, data, size);  // what fits into the FIFO
    return n > 0 ? static_cast<size_t>(n) : 0;
  }

 private:
  static constexpr uart_port_t NUMBER = static_cast<uart_port_t>(CONFIG_ESP_CONSOLE_UART_NUM);
  /// Speed and pins are those of the console in menuconfig.
  void open(uint32_t) { ESP_ERROR_CHECK(uart_driver_install(NUMBER, TESTKIT_RX_BYTES, 0, 20, &events_, 0)); }
  QueueHandle_t events_ = nullptr;
#endif

  Intake intake_;
  HostWatch watch_;
};

}  // namespace testkit

#endif  // ESP_PLATFORM
