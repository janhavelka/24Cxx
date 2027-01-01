// Console for the lock of the Identification Page, which nobody can undo. One source for Arduino, ESP-IDF and the PC test.
#pragma once

#include <EEPROM24Cxx/Types.h>

#include "testkit/testkit_console.h"
#include "testkit/testkit_i2c.h"

namespace permanent {

struct Board {
  testkit::Port& port;
  testkit::I2cBus& bus;
  int32_t busError;  // what begin() of the bus gave
  EEPROM24Cxx::DeviceVariant model;
  uint8_t address;
};

/// Frees the bus and looks for the memory. The port must have begun.
void startConsole(const Board& board);
/// One turn of the loop.
void pollConsole();

}  // namespace permanent
