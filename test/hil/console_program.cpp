// The console that the boards get as a program on stdin and stdout, with a model of the memory, for the hardware test runner.
// It ends when stdin is closed. Options for the tests of the runner:
//   --firmware WORD           the console is set to this model first, as if it was built for it
//   --chip NAME               the memory is this part, and not that of the build
//   --only FIRST SIZE CYCLES  the chip is dead after a write outside of this range, or after more write cycles of one page, and stderr says so
//   --fault NAME              the chip, the bus or the port does something wrong, see faults()
//   --say OLD NEW             each record says NEW instead of OLD, with a right checksum
#include <cstdio>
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
  int read() override {
    if (at_ == typed.size()) return ModelPort::read();
    return static_cast<unsigned char>(typed[at_++]);
  }

  std::string typed;  // comes before the lines of the runner

 private:
  bool arrives(std::string& line) override {
    const auto has = [&line](const char* text) { return line.find(text) != std::string::npos; };
    if (is("late answer") && has(" type=done cmd=crc ")) std::this_thread::sleep_for(std::chrono::seconds(8));
    if (is("damaged line") && has(" type=done cmd=crc ")) line[line.size() / 2] ^= 1;
    return !isSilent && !(is("lost line") && has(" type=row cmd=crc "));
  }

  size_t at_ = 0;
};

/// What goes wrong. The numbers put it into the middle of the plan `normal`.
void faults() {
  static unsigned bytesRead = 0;
  if (is("dead byte")) chip.forgets = 200;
  if (is("write protect")) chip.isProtected = true;
  if (is("bus stays low")) chip.isStuck = true;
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

void setChip(const std::string& name) {
  using EEPROM24Cxx::DeviceVariant;
  for (uint8_t i = 0; i <= static_cast<uint8_t>(DeviceVariant::ST_M24M01_D); ++i) {
    if (name == EEPROM24Cxx::variantName(static_cast<DeviceVariant>(i))) return chip.setPart(static_cast<DeviceVariant>(i));
  }
  std::exit(2);
}

/// Dead after the first write that the runner did not announce
void allowOnly(uint32_t first, uint32_t size, unsigned most) {
  static std::map<uint32_t, unsigned> cycles;
  static unsigned last = 0;
  chip.onWrite = [=](bool, uint32_t at) {
    if (last != chip.writes) last = chip.writes, ++cycles[at / chip.g.pageSizeBytes];
    if (at >= first && at < first + size && cycles[at / chip.g.pageSizeBytes] <= most) return;
    chip.isGone = true;
    std::fprintf(stderr, "write to %u is not allowed\n", static_cast<unsigned>(at));
  };
}

}  // namespace

int main(int argc, char** argv) {
  Port port;
  const auto number = [argv](int i) { return static_cast<uint32_t>(std::strtoul(argv[i], nullptr, 10)); };
  for (int i = 1; i < argc;) {
    const std::string option = argv[i];
    const int left = argc - i - 1;
    if (option == "--firmware" && left >= 1) port.typed = std::string("model ") + argv[i + 1] + "\ninit\n", i += 2;
    else if (option == "--chip" && left >= 1) setChip(argv[i + 1]), i += 2;
    else if (option == "--fault" && left >= 1) fault = argv[i + 1], i += 2;
    else if (option == "--say" && left >= 2) port.oldText = argv[i + 1], port.newText = argv[i + 2], i += 3;
    else if (option == "--only" && left >= 3) allowOnly(number(i + 1), number(i + 2), number(i + 3)), i += 4;
    else return 2;
  }
  chip.device = board::I2C_ADDRESS;
  faults();
  example::startConsole({port, chip, 0});
  port.run([&port] {
    example::pollConsole();
    if (isRestart) isRestart = false, example::startConsole({port, chip, 0});
  });
}
