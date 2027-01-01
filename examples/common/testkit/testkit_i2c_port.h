// testkit::BoardI2c: the I2cBus on Arduino (Wire) and on ESP-IDF (i2c_master.h).
//   testkit::BoardI2c bus;   then   bus.begin(sda, scl);
#pragma once

#include <driver/gpio.h>
#include <esp_err.h>
#include <esp_idf_version.h>
#include <esp_rom_sys.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>

#include "testkit_i2c.h"

#if defined(ARDUINO)
#include <Wire.h>
#else
#include <driver/i2c_master.h>
#include <esp_log.h>
#endif

#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 5, 5)
#error "The I2C driver before ESP-IDF 5.5.5 (Arduino-ESP32 3.3.11) can wait for ever after a missing acknowledge"
#endif

#ifndef TESTKIT_I2C_BYTES
#define TESTKIT_I2C_BYTES 130  // Wire only: longest write and longest read, a library can raise it in its build flags
#endif

namespace testkit {

class BoardI2c final : public I2cBus, private I2cPins {
 public:
#if defined(ARDUINO)
  explicit BoardI2c(TwoWire& wire = Wire) : wire_(wire) {}
#else
  explicit BoardI2c(int port = 0) : port_(port) {}
#endif
  BoardI2c(const BoardI2c&) = delete;
  BoardI2c& operator=(const BoardI2c&) = delete;

  /// 0 or an esp_err_t. Also changes pins and clock of a bus that runs.
  int32_t begin(int sda, int scl, uint32_t hz = I2C_DEFAULT_HZ) {
    if (!isOutput(sda) || !isOutput(scl) || sda == scl || hz == 0) return ESP_ERR_INVALID_ARG;
    // The old pins first. If the driver is not open any more, another use has them.
    if (const int32_t error = started_ && isOpen() ? stop() : 0) return error;
    sda_ = static_cast<gpio_num_t>(sda);
    scl_ = static_cast<gpio_num_t>(scl);
    hz_ = hz;
    const int32_t error = stop();  // also a Wire that the application has started
    return error ? error : start();
  }

  I2cResult transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs) override {
    if (txSize == 0 && rxSize == 0) return probe(address, limitMs);
    // ESP-IDF 5.5.5 to 6.1 would put the address of the read as byte 33 into the full FIFO, on all chips but ESP32. Refused on
    // all of them, so that a library behaves the same everywhere.
    if (rxSize && txSize % 32 == 31) return refused(ESP_ERR_INVALID_SIZE);
    return timed(address, txSize + rxSize, limitMs, hz_, [&](uint32_t waitMs) {
      I2cResult result = exchange(address, tx, txSize, rx, rxSize, waitMs);
      if (result.sent) brokenRead_ = rxSize > 0 && !result.ok();
      return result;
    });
  }

  I2cResult probe(uint8_t address, uint32_t limitMs) override {
    return timed(address, 0, limitMs, 100000, [&](uint32_t waitMs) {
      // After a read that timed out, i2c_master_probe() still has the place for the data and lets the interrupt write there,
      // but that memory has another use by then. A new start of the driver clears it.
      if (brokenRead_) {
        int32_t error = stop();
        if (!error) error = start();
        if (error) return refused(error);
      }
      return ask(address, waitMs);
    });
  }

  I2cReset reset(bool nineOnes = false) override {
    I2cReset result;
    if (sda_ == GPIO_NUM_NC) {
      result.driver = ESP_ERR_INVALID_STATE;
      return result;
    }
    const int32_t stopped = stop();
    gpio_config_t pins = {};
    pins.pin_bit_mask = 1ULL << sda_ | 1ULL << scl_;
    pins.mode = GPIO_MODE_INPUT_OUTPUT_OD;
    pins.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_set_level(sda_, 1);
    gpio_set_level(scl_, 1);
    gpio_config(&pins);
    result.lines = i2cFreeLines(*this, nineOnes);
    gpio_reset_pin(sda_);
    gpio_reset_pin(scl_);
    // Also with a line that stays low, so that the next transfer is tried and tells its own error. Not after a failed stop:
    // Wire would then say that it runs, without its buffers.
    result.driver = stopped ? stopped : start();
    return result;
  }

  /// Transfers and probes that took longer than their limit, since the start of the program.
  uint32_t lateCount() const { return lateCount_; }

 private:
  /// The macro shifts by the pin number, so the range comes first (D23).
  static bool isOutput(int pin) { return pin >= 0 && pin < GPIO_NUM_MAX && GPIO_IS_VALID_OUTPUT_GPIO(pin); }

  static I2cResult refused(int32_t raw) {
    I2cResult result;
    if (raw == ESP_ERR_TIMEOUT) result.cause = I2cCause::Timeout;  // another task has the driver
    result.raw = raw;
    return result;
  }

  template <class Action>
  I2cResult timed(uint8_t address, size_t bytes, uint32_t limitMs, uint32_t hz, Action&& action) {
    // Another use of a pin, such as pinMode(), stops Wire. Its endTransmission() then gives 2 like for a NACK, but sends nothing.
    if (!started_ || !isOpen()) return refused(ESP_ERR_INVALID_STATE);
    if (address > 0x7F) return refused(ESP_ERR_INVALID_ARG);  // ESP-IDF would keep its lock for ever
    const int64_t start = esp_timer_get_time();
    I2cResult result = action(i2cWaitMs(bytes, limitMs, hz, configTICK_RATE_HZ));
    result.tookUs = static_cast<uint32_t>(esp_timer_get_time() - start);
    result.late = result.tookUs > uint64_t{limitMs} * 1000;
    if (result.late) ++lateCount_;
    return result;
  }

  int32_t start() {
    const int32_t error = open();
    started_ = error == 0;
    if (started_) brokenRead_ = false;
    return error;
  }
  int32_t stop() {
    // The driver switches open drain off before the output, so for a moment it would drive the lines high.
    gpio_set_direction(sda_, GPIO_MODE_INPUT);
    gpio_set_direction(scl_, GPIO_MODE_INPUT);
    started_ = false;
    return close();
  }

  void setSda(bool released) override { gpio_set_level(sda_, released); }
  void setScl(bool released) override { gpio_set_level(scl_, released); }
  bool isSdaHigh() override { return gpio_get_level(sda_) != 0; }
  bool isSclHigh() override { return gpio_get_level(scl_) != 0; }
  void waitUs(uint32_t us) override { esp_rom_delay_us(us); }

#if defined(ARDUINO)
  // ------------------------------------------------------------ Wire
  bool isOpen() { return i2cIsInit(wire_.getBusNum()); }
  int32_t open() { return wire_.setBufferSize(TESTKIT_I2C_BYTES) && wire_.begin(sda_, scl_, hz_) ? ESP_OK : ESP_FAIL; }
  int32_t close() { return wire_.end() ? ESP_OK : ESP_FAIL; }

  /// 2 to 4 can be a missing acknowledge or something else: the core gives 4 for most errors of the driver.
  static I2cResult fromWire(uint8_t code) {
    I2cResult result;
    result.sent = true;
    result.raw = code;
    result.cause = code == 0 ? I2cCause::Ok : code == 5 ? I2cCause::Timeout : I2cCause::Error;
    result.maybeNack = code >= 2 && code <= 4;
    return result;
  }
  I2cResult exchange(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t waitMs) {
    if (rxSize > TESTKIT_I2C_BYTES) return refused(ESP_ERR_INVALID_SIZE);
    if (txSize) {
      wire_.beginTransmission(address);
      if (wire_.write(tx, txSize) != txSize) {
        wire_.requestFrom(address, size_t{0});  // sends nothing and gives the lock of Wire back
        return refused(ESP_ERR_INVALID_SIZE);
      }
    }
    const uint16_t before = wire_.getTimeOut();
    wire_.setTimeOut(static_cast<uint16_t>(waitMs));
    I2cResult result = fromWire(txSize ? wire_.endTransmission(rxSize == 0) : uint8_t{0});
    if (rxSize && result.ok()) {
      result.received = wire_.requestFrom(address, rxSize);  // the reason of a failed read stays in the core
      if (result.received != rxSize) {
        result.cause = I2cCause::Error;
        result.maybeNack = true;
        result.raw = static_cast<int32_t>(result.received);
      }
      for (size_t i = 0; result.ok() && i < rxSize; ++i) rx[i] = static_cast<uint8_t>(wire_.read());
    }
    wire_.setTimeOut(before);
    return result;
  }
  I2cResult ask(uint8_t address, uint32_t waitMs) {
    const uint16_t before = wire_.getTimeOut();
    wire_.setTimeOut(static_cast<uint16_t>(waitMs));
    wire_.beginTransmission(address);
    I2cResult result = fromWire(wire_.endTransmission());
    if (result.raw == 2 && isOpen()) result.cause = I2cCause::Nack;  // still open, so another task did not stop it on the way
    wire_.setTimeOut(before);
    return result;
  }
  TwoWire& wire_;

#else
  // ------------------------------------------------------------ ESP-IDF
  static bool isOpen() { return true; }  // nobody else has the handle
  int32_t open() {
    esp_log_level_set("i2c.master", ESP_LOG_NONE);  // a line on a UART takes longer than a transfer. Arduino does it too
    i2c_master_bus_config_t bus = {};
    bus.i2c_port = static_cast<i2c_port_num_t>(port_);
    bus.sda_io_num = sda_;
    bus.scl_io_num = scl_;
    bus.clk_source = I2C_CLK_SRC_DEFAULT;
    bus.glitch_ignore_cnt = 7;
    bus.flags.enable_internal_pullup = true;
    if (const esp_err_t error = i2c_new_master_bus(&bus, &bus_)) return error;
    i2c_device_config_t device = {};  // one for all addresses, so nothing takes memory after the start
    device.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    device.scl_speed_hz = hz_;
    const esp_err_t error = i2c_master_bus_add_device(bus_, &device, &device_);
    if (error) stop();
    return error;
  }
  int32_t close() {
    esp_err_t error = device_ ? i2c_master_bus_rm_device(device_) : ESP_OK;
    if (error == ESP_OK) device_ = nullptr;
    if (error == ESP_OK && bus_) error = i2c_del_master_bus(bus_);
    if (error == ESP_OK) bus_ = nullptr;
    return error;
  }

  static I2cResult fromDriver(esp_err_t error) {
    constexpr esp_err_t NACK_OR_OTHER = ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0) ? ESP_ERR_INVALID_STATE : ESP_ERR_INVALID_RESPONSE;
    I2cResult result;
    result.sent = true;
    result.raw = error;
    result.cause = error == ESP_OK ? I2cCause::Ok : error == ESP_ERR_TIMEOUT ? I2cCause::Timeout : I2cCause::Error;
    result.maybeNack = error == NACK_OR_OTHER;
    return result;
  }
  I2cResult exchange(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t waitMs) {
    const int wait = static_cast<int>(waitMs);
    if (const esp_err_t error = i2c_master_device_change_address(device_, address, wait)) return refused(error);
    I2cResult result = fromDriver(rxSize == 0   ? i2c_master_transmit(device_, tx, txSize, wait)
                                  : txSize == 0 ? i2c_master_receive(device_, rx, rxSize, wait)
                                                : i2c_master_transmit_receive(device_, tx, txSize, rx, rxSize, wait));
    result.received = result.ok() ? rxSize : 0;
    return result;
  }
  I2cResult ask(uint8_t address, uint32_t waitMs) {
    I2cResult result = fromDriver(i2c_master_probe(bus_, address, static_cast<int>(waitMs)));
    if (result.raw == ESP_ERR_NOT_FOUND) result.cause = I2cCause::Nack;
    return result;
  }
  const int port_;
  i2c_master_bus_handle_t bus_ = nullptr;
  i2c_master_dev_handle_t device_ = nullptr;
#endif

  gpio_num_t sda_ = GPIO_NUM_NC, scl_ = GPIO_NUM_NC;
  uint32_t hz_ = I2C_DEFAULT_HZ;
  uint32_t lateCount_ = 0;
  bool started_ = false;
  bool brokenRead_ = false;  // the last transfer was a read that failed
};

}  // namespace testkit
