// Diagnostic console of the 24Cxx memories with ESP-IDF. The commands are in examples/common/Eeprom24CxxConsole.cpp.
#include "BoardConfig.h"
#include "Eeprom24CxxConsole.h"
#include "WriteProtect.h"
#include "testkit/testkit_i2c_port.h"
#include "testkit/testkit_port.h"

namespace {
testkit::BoardPort port;
testkit::BoardI2c bus;
example::BoardProtectPin protectPin;
}  // namespace

extern "C" void app_main() {
  port.begin();
  if (board::WP_PIN >= 0) protectPin.begin(board::WP_PIN);
  const int32_t busError = bus.begin(board::I2C_SDA, board::I2C_SCL, board::I2C_FREQUENCY_HZ);
  example::startConsole({port, bus, busError, board::WP_PIN >= 0 ? &protectPin : nullptr});
  while (true) example::pollConsole();
}
