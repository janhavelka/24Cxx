// Locks the Identification Page of a 24Cxx memory FOR EVER, with Arduino or ESP-IDF. Read examples/permanent_lock/README.md first.
#ifdef ARDUINO
#include <Wire.h>  // here PlatformIO sees that the shared bus needs this library
#endif

#ifndef EEPROM24CXX_MODEL
#define EEPROM24CXX_MODEL ZETTA_ZD24C32A  // the part that is used up
#endif
#include "BoardConfig.h"
#include "PermanentLock.h"
#include "testkit/testkit_i2c_port.h"
#include "testkit/testkit_port.h"

static_assert(board::WP_PIN < 0, "This example does not switch the write protect pin, connect it to GND");

static testkit::BoardPort port;
static testkit::BoardI2c bus;

static void start() {
  port.begin();
  const int32_t busError = bus.begin(board::I2C_SDA, board::I2C_SCL, board::I2C_FREQUENCY_HZ);
  permanent::startConsole({port, bus, busError, board::MODEL, board::I2C_ADDRESS});
}

#ifdef ARDUINO
void setup() { start(); }
void loop() { permanent::pollConsole(); }
#else
extern "C" void app_main() {
  start();
  while (true) permanent::pollConsole();
}
#endif
