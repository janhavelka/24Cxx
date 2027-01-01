#pragma once

#include "driver/gpio.h"

inline void esp_rom_delay_us(uint32_t us) { gpio.us += us; }
