// The console that the boards get as a program on stdin and stdout, with a model of the memory, for the hardware test runner.
// It ends when stdin is closed. Options for the tests of the runner:
//   --only FIRST SIZE CYCLES  the chip is dead after a write outside of this range, or after more write cycles of one page
//   --fault NAME              the chip, the bus or the port does something wrong, see faults()
//   --say OLD NEW             each record says NEW instead of OLD, with a right checksum
#include <cstdlib>
#include <map>
#include <string>

#include "BoardConfig.h"
#include "Eeprom24CxxConsole.h"
#include "ModelPort.h"

namespace {

MemoryModel chip(board::MODEL);
std::string fault;
bool isRestart = false, isSilent = false;
bool is(const char* name) { return fault == name; }

class Port final : public ModelPort {
 public:
  Port() : ModelPort(chip) {}

 private:
  bool arrives(std::string& line) override {
    const auto has = [&line](const char* text) { return line.find(text) != std::string::npos; };
    if (is("late answer") && has(" type=done cmd=crc ")) std::this_thread::sleep_for(std::chrono::seconds(8));
    if (is("damaged line") && has(" type=done cmd=crc ")) line[line.size() / 2] ^= 1;
    return !isSilent && !(is("lost line") && has(" type=row cmd=crc "));
  }
};

/// What goes wrong. The numbers put it into the middle of the plan `normal`.
void faults() {
  static unsigned bytesRead = 0;
  if (is("dead byte")) chip.forgets = 200;
  if (is("write protect")) chip.isProtected = true;
  if (is("bus stays low")) chip.isStuck = true;
  if (is("larger chip")) chip.setPart(EEPROM24Cxx::DeviceVariant::C04);
  if (is("smaller page")) chip.g.pageSizeBytes = 4;
  if (is("slow write")) chip.g.writeCycleMs = 200;
  if (is("lost answer of a write")) chip.faultAtWrite = 60, chip.fault = MemoryModel::Fault::After;
  if (is("one failed read")) chip.faultAt = 2000, chip.fault = MemoryModel::Fault::Before;
  if (is("one wrong bit")) chip.onRead = [](uint8_t* data, size_t size) { if ((bytesRead += static_cast<unsigned>(size)) > 20000) data[0] ^= 1, bytesRead = 0, chip.onRead = nullptr; };
  if (is("one write changes byte 0")) chip.onWrite = [](bool, uint32_t) { if (chip.writes == 60) chip.memory[0] = 0; };
  if (is("page write changes the memory")) chip.onWrite = [](bool isPage, uint32_t) { if (isPage) chip.memory[0] = 0; };
  chip.onTransfer = [](unsigned) {
    if (is("wrong pointer")) chip.pointer = 0;
    if (chip.writes < 60) return;
    if (is("power loss in a write") && chip.writes == 60 && chip.isBusy()) chip.restart();
    if (is("chip gone")) chip.isGone = true;
    if (is("silence")) isSilent = true;
    if (is("restart")) isRestart = true, fault.clear();
  };
}

/// Dead after the first write that the runner did not announce
void allowOnly(uint32_t first, uint32_t size, unsigned most) {
  static std::map<uint32_t, unsigned> cycles;
  static unsigned last = 0;
  chip.onWrite = [=](bool, uint32_t at) {
    if (last != chip.writes) last = chip.writes, ++cycles[at / chip.g.pageSizeBytes];
    if (at < first || at >= first + size || cycles[at / chip.g.pageSizeBytes] > most) chip.isGone = true;
  };
}

}  // namespace

int main(int argc, char** argv) {
  Port port;
  const std::string option = argc > 1 ? argv[1] : "";
  if (option == "--fault" && argc == 3) fault = argv[2];
  if (option == "--say" && argc == 4) port.oldText = argv[2], port.newText = argv[3];
  if (option == "--only" && argc == 5) allowOnly(std::strtoul(argv[2], nullptr, 10), std::strtoul(argv[3], nullptr, 10), std::strtoul(argv[4], nullptr, 10));
  chip.device = board::I2C_ADDRESS;
  faults();
  example::startConsole({port, chip, 0});
  port.run([&port] {
    example::pollConsole();
    if (isRestart) isRestart = false, example::startConsole({port, chip, 0});
  });
}
