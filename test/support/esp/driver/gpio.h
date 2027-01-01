// One GPIO of the ESP32 on the PC, for the write protect pin of the examples.
#pragma once

#include <cstdint>

enum gpio_num_t { GPIO_NUM_NC = -1, GPIO_NUM_7 = 7 };
enum gpio_mode_t { GPIO_MODE_INPUT_OUTPUT = 3 };

struct FakeGpio {
  int pin = -1, latch = 0, outputs = 0;
  int64_t us = 0, changedAt = 0;
  int64_t heldBefore = 0;  // how long the pin kept its level before the last change
  bool isStuckLow = false, wasLowAsOutput = false;
};
inline FakeGpio gpio;

inline int gpio_set_level(gpio_num_t pin, uint32_t level) {
  gpio.pin = pin;
  gpio.latch = static_cast<int>(level);
  gpio.heldBefore = gpio.us - gpio.changedAt;
  gpio.changedAt = gpio.us;
  return 0;
}
inline int gpio_set_direction(gpio_num_t, gpio_mode_t) {
  ++gpio.outputs;
  gpio.wasLowAsOutput = !gpio.latch;
  return 0;
}
inline int gpio_get_level(gpio_num_t) { return gpio.outputs && !gpio.isStuckLow ? gpio.latch : 0; }
