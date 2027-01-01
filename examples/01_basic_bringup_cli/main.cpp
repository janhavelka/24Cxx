// Diagnostic console of the 24Cxx memories with Arduino. The commands are in examples/common/Eeprom24CxxConsole.cpp.
#include <Wire.h>

#include "../common/BoardConfig.h"
#include "../common/Eeprom24CxxConsole.h"
#include "../common/WriteProtect.h"
#include "../common/testkit/testkit_i2c_port.h"
#include "../common/testkit/testkit_port.h"

testkit::BoardPort port;
testkit::BoardI2c bus;
example::BoardProtectPin protectPin;

void setup() {
  port.begin();
  if (board::WP_PIN >= 0) protectPin.begin(board::WP_PIN);
  const int32_t busError = bus.begin(board::I2C_SDA, board::I2C_SCL, board::I2C_FREQUENCY_HZ);
  example::startConsole({port, bus, busError, board::WP_PIN >= 0 ? &protectPin : nullptr});
}

void loop() { example::pollConsole(); }
