// Write protect pin of the memory at a GPIO, for Arduino and ESP-IDF.
#pragma once

#include <driver/gpio.h>
#include <esp_rom_sys.h>

#include "Eeprom24CxxConsole.h"

namespace example {

class BoardProtectPin final : public ProtectPin {
 public:
  /// Starts with the memory protected. The level is set before the output is switched on, so the pin never shows low.
  void begin(int pin) {
    pin_ = static_cast<gpio_num_t>(pin);
    gpio_set_level(pin_, 1);
    gpio_set_direction(pin_, GPIO_MODE_INPUT_OUTPUT);
    esp_rom_delay_us(HOLD_US);
  }
  bool set(bool isProtected) override {
    esp_rom_delay_us(HOLD_US);
    gpio_set_level(pin_, isProtected ? 1 : 0);
    esp_rom_delay_us(HOLD_US);
    return this->isProtected() == isProtected;
  }
  bool isProtected() override { return gpio_get_level(pin_) != 0; }

 private:
  static constexpr uint32_t HOLD_US = 5;  // ZD24C02B rev. 1.1 p. 13 asks for 1.2 us after Stop and before Start
  gpio_num_t pin_ = GPIO_NUM_NC;
};

}  // namespace example
