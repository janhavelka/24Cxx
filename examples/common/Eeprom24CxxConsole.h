// Diagnostic console of the 24Cxx driver, one source for Arduino, ESP-IDF and the PC test.
#pragma once

#include "testkit/testkit_console.h"
#include "testkit/testkit_i2c.h"

namespace example {

/// The write protect pin of the memory, if the board can switch it.
class ProtectPin {
 public:
  /// False: the pin does not have that level now.
  virtual bool set(bool isProtected) = 0;
  virtual bool isProtected() = 0;

 protected:
  ~ProtectPin() = default;
};

/// What the main program gives to the console. BoardConfig.h has the numbers.
struct Board {
  testkit::Port& port;
  testkit::I2cBus& bus;
  int32_t busError;              // what begin() of the bus gave
  ProtectPin* protect = nullptr;  // nullptr: not connected
};

/// Frees the bus and starts the memory. The port must have begun.
void startConsole(const Board& board);
/// One turn of the loop.
void pollConsole();
/// For the PC test.
const testkit::Row* consoleTable(size_t& rows);

}  // namespace example
