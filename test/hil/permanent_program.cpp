// The console of the permanent lock as a program on stdin and stdout, with a model of the memory.
// permanent_program FILE [FAULT]: the memory is kept in FILE, so a new start of the program is a power cycle of board and chip.
#include <fstream>

#include "BoardConfig.h"
#include "ModelPort.h"
#include "PermanentLock.h"

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  static MemoryModel chip(board::MODEL);
  static std::string fault;
  static const auto is = [](const char* name) { return fault == name; };
  fault = argc > 2 ? argv[2] : "";
  const std::string file = argv[1];
  chip.device = board::I2C_ADDRESS;

  std::ifstream old(file);
  const bool isSecondStart = static_cast<bool>(old >> chip.isLocked >> chip.lockCommands);
  for (uint8_t& byte : chip.page) {
    unsigned value = 0;
    if (old >> value) byte = static_cast<uint8_t>(value);
  }
  old.close();
  const auto keep = [&file] {
    std::ofstream now(file);
    now << chip.isLocked << ' ' << chip.lockCommands;
    for (const uint8_t byte : chip.page) now << ' ' << unsigned{byte};
  };
  keep();

  // The runner writes the page once and then sends the lock, so the lock is write number 2.
  if (is("lost answer")) chip.faultAtWrite = 2, chip.fault = MemoryModel::Fault::After;
  if (is("lock did not arrive")) chip.faultAtWrite = 2, chip.fault = MemoryModel::Fault::Before;
  if (is("lock without effect")) chip.hasDeadLock = true;
  if (is("write protect")) chip.isProtected = true;
  if (is("write without Stop")) chip.writesAtRestart = true;
  if (is("locked before")) chip.isLocked = true;
  if (is("open after the power cycle") && isSecondStart) chip.isLocked = false;
  if (is("other bytes after the power cycle") && isSecondStart) chip.page[20] ^= 1;
  if (is("other chip after the power cycle") && isSecondStart) chip.uid[0] ^= 1;
  if (is("wrong answer")) chip.onRead = [](uint8_t* data, size_t size) { if (chip.lockCommands && size > 8) data[size - 1] ^= 1; };
  chip.onTransfer = [](unsigned) {
    if (!chip.lockCommands) return;
    if (is("chip gone")) chip.isGone = true;
    if (is("power loss after the step") && chip.isBusy()) chip.restart();
  };

  ModelPort port(chip);
  permanent::startConsole({port, chip, 0, board::MODEL, board::I2C_ADDRESS});
  port.run([&keep] {
    static unsigned writes = 0;
    permanent::pollConsole();
    if (writes != chip.writes) writes = chip.writes, keep();
  });
}
