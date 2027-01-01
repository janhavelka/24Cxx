#pragma once

#include <EEPROM24Cxx/Types.h>

// Example defaults only. Change these to the pins and pull-ups on your board.
#ifndef EEPROM24CXX_I2C_SDA
#define EEPROM24CXX_I2C_SDA 8
#endif
#ifndef EEPROM24CXX_I2C_SCL
#define EEPROM24CXX_I2C_SCL 9
#endif
#ifndef EEPROM24CXX_I2C_FREQUENCY_HZ
#define EEPROM24CXX_I2C_FREQUENCY_HZ 100000
#endif
#ifndef EEPROM24CXX_I2C_TIMEOUT_MS
#define EEPROM24CXX_I2C_TIMEOUT_MS 50
#endif
// The memory that the console binds when the board starts. A 24Cxx cannot tell what it is.
#ifndef EEPROM24CXX_MODEL
#define EEPROM24CXX_MODEL ZETTA_ZD24C02B
#endif
#ifndef EEPROM24CXX_I2C_ADDRESS
#define EEPROM24CXX_I2C_ADDRESS 0x50
#endif
// Opt-in board-owned WP control. Leave -1 when WP is physically strapped or
// controlled elsewhere. A configured GPIO starts HIGH (writes protected).
#ifndef EEPROM24CXX_WP_PIN
#define EEPROM24CXX_WP_PIN -1
#endif
namespace board {
inline constexpr int I2C_SDA = EEPROM24CXX_I2C_SDA;
inline constexpr int I2C_SCL = EEPROM24CXX_I2C_SCL;
// Conservative bring-up speed; select voltage-dependent limits from your part.
inline constexpr unsigned I2C_FREQUENCY_HZ = EEPROM24CXX_I2C_FREQUENCY_HZ;
inline constexpr unsigned I2C_TIMEOUT_MS = EEPROM24CXX_I2C_TIMEOUT_MS;
inline constexpr auto MODEL = EEPROM24Cxx::DeviceVariant::EEPROM24CXX_MODEL;
inline constexpr unsigned char I2C_ADDRESS = EEPROM24CXX_I2C_ADDRESS;
inline constexpr int WP_PIN = EEPROM24CXX_WP_PIN;
static_assert(I2C_SDA >= 0 && I2C_SCL >= 0 && I2C_SDA != I2C_SCL, "Select distinct valid I2C pins");
static_assert(I2C_FREQUENCY_HZ > 0, "The bus rate must be positive");
static_assert(I2C_TIMEOUT_MS > 0 && I2C_TIMEOUT_MS <= 1000, "I2C timeout must be 1..1000 ms");
static_assert(MODEL != EEPROM24Cxx::DeviceVariant::CUSTOM, "An own layout is set with the command layout");
static_assert(I2C_ADDRESS >= 0x50 && I2C_ADDRESS <= 0x57, "Address without the bank bits, 0x50 to 0x57");
static_assert(WP_PIN >= -1 && WP_PIN != I2C_SDA && WP_PIN != I2C_SCL, "WP must be disabled or use a separate GPIO");
}  // namespace board
