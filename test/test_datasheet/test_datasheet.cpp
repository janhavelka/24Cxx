// Values of the presets and of the protocol, typed from the data sheets and not
// from the code. Page numbers are PDF pages.
#include "EEPROM24Cxx/EEPROM24Cxx.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace e = EEPROM24Cxx;
using V = e::DeviceVariant;
static int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::printf("[FAIL] %s %s:%d %s\n", name, __func__, __LINE__, #expr); ++failures; return; } } while (false)

struct Preset {
  V variant;
  uint32_t capacity, page, pointerBytes, writeCycleMs;
  uint32_t address;            // A data address with every address bit set that the array has.
  uint8_t straps;              // The highest base address that the chip's pins allow.
  std::vector<uint8_t> frame;  // Device address and memory address of a write to it.
  const char* source;
};
static const std::vector<Preset> presets = {
    {V::ZETTA_ZD24C02B, 256, 8, 1, 5, 0xFF, 0x57, {0x57, 0xFF}, "Zetta ZD24C02B rev 1.1: array and page p.1, address p.6, tWR p.13"},
    {V::C01, 128, 8, 1, 5, 0x7F, 0x57, {0x57, 0x7F}, "Microchip 24AA01/24LC01B DS21711J: array and page p.1, tWC p.3, address p.7"},
    {V::C02, 256, 8, 1, 5, 0xFF, 0x57, {0x57, 0xFF}, "ROHM BR24G02-3A: page p.1, tWR p.3, address p.14"},
    {V::C04, 512, 16, 1, 5, 0x1FF, 0x56, {0x57, 0xFF}, "onsemi CAT24C04: array and page p.1, tWR p.4, a8 in the address p.6"},
    {V::C08, 1024, 16, 1, 5, 0x3FF, 0x54, {0x57, 0xFF}, "onsemi CAT24C08: array and page p.1, tWR p.4, a9 a8 in the address p.6"},
    {V::C16, 2048, 16, 1, 5, 0x7FF, 0x50, {0x57, 0xFF}, "onsemi CAT24C16: array and page p.1, tWR p.4, a10 a9 a8 in the address p.6"},
    {V::C32, 4096, 32, 2, 5, 0xFFF, 0x57, {0x57, 0x0F, 0xFF}, "Microchip 24AA32A/24LC32A DS21713M: array and page p.1, tWC p.3, address p.7"},
    {V::C64, 8192, 32, 2, 5, 0x1FFF, 0x57, {0x57, 0x1F, 0xFF}, "Zetta ZD24C64A: array and page p.7, address p.7-8, tWR p.17"},
    {V::C128, 16384, 64, 2, 5, 0x3FFF, 0x57, {0x57, 0x3F, 0xFF}, "Zetta ZD24C128A: array and page p.4, address p.6-7, tWR p.12"},
    {V::C256, 32768, 64, 2, 5, 0x7FFF, 0x57, {0x57, 0x7F, 0xFF}, "Microchip 24LC256 DS20001203Y: array and page p.1, tWC p.5, address p.10"},
    {V::C512, 65536, 128, 2, 5, 0xFFFF, 0x57, {0x57, 0xFF, 0xFF}, "Zetta ZD24C512A: array and page p.4, address p.6-7, tWR p.12"},
    {V::MICROCHIP_24LC1025, 131072, 128, 2, 5, 0x1FFFF, 0x53, {0x57, 0xFF, 0xFF}, "Microchip 24LC1025 DS20001941L: array and page p.1, tWC p.4, A16 in bit 2 of the address p.8"},
    {V::ST_M24M01, 131072, 256, 2, 5, 0x1FFFF, 0x56, {0x57, 0xFF, 0xFF}, "ST M24M01-R/-DF DocID12943 rev 14: array and page p.1, A16 in bit 0 of the address p.13, tW p.28"},
    {V::ZETTA_ZD24C32A, 4096, 32, 2, 3, 0xFFF, 0x57, {0x57, 0x0F, 0xFF}, "Zetta ZD24C32A: array and page p.4, address p.6, tWR p.11"},
    {V::ZETTA_ZD24C128A, 16384, 64, 2, 5, 0x3FFF, 0x57, {0x57, 0x3F, 0xFF}, "Zetta ZD24C128A: array and page p.4, address p.6-7, tWR p.12"},
    {V::ZETTA_ZD24C256A, 32768, 64, 2, 5, 0x7FFF, 0x57, {0x57, 0x7F, 0xFF}, "Zetta ZD24C256A: array and page p.4, address p.6, tWR p.12 (5 ms, p.1 says 3 ms)"},
    {V::ZETTA_ZD24C512A, 65536, 128, 2, 5, 0xFFFF, 0x57, {0x57, 0xFF, 0xFF}, "Zetta ZD24C512A: array and page p.4, address p.6-7, tWR p.12"},
    {V::ZETTA_ZD24C1MA, 131072, 256, 2, 5, 0x1FFFF, 0x56, {0x57, 0xFF, 0xFF}, "Zetta ZD24C1MA: array and page p.5, A16 in bit 0 of the address p.7, tWR p.14"},
    {V::ST_M24M01_D, 131072, 256, 2, 5, 0x1FFFF, 0x56, {0x57, 0xFF, 0xFF}, "ST M24M01-R/-DF DocID12943 rev 14: as ST_M24M01, order code D p.42"},
};
struct Identification { V variant; unsigned page, uniqueId; bool lockState; const char* source; };
static const Identification identification[] = {
    {V::ZETTA_ZD24C32A, 32, 8, false, "Zetta ZD24C32A: page p.1 and p.7, unique ID p.1 and p.9, lock p.9"},
    {V::ZETTA_ZD24C128A, 64, 0, false, "Zetta ZD24C128A: page p.7-8, lock p.10"},
    {V::ZETTA_ZD24C256A, 64, 0, false, "Zetta ZD24C256A: page p.8, lock p.10"},
    {V::ZETTA_ZD24C512A, 128, 0, false, "Zetta ZD24C512A: page p.8, lock p.10"},
    {V::ZETTA_ZD24C1MA, 256, 0, false, "Zetta ZD24C1MA: page p.9, lock p.11"},
    {V::ST_M24M01_D, 256, 0, true, "ST M24M01-R/-DF DocID12943 rev 14: page p.17, lock p.17, lock status p.21"},
};

// Keeps the frames of the driver. The clock runs on by itself.
struct Bus {
  std::vector<std::vector<uint8_t>> writes, reads;
  uint32_t ms = 0;
  static uint32_t clock(void* p) { return static_cast<Bus*>(p)->ms; }
  static e::TransportResult write(uint8_t slave, const uint8_t* tx, size_t n, uint32_t, void* p) {
    std::vector<uint8_t> frame(tx, tx + n); frame.insert(frame.begin(), slave); static_cast<Bus*>(p)->writes.push_back(frame);
    return e::TransportResult::Ok(n, 0);
  }
  static e::TransportResult read(uint8_t slave, const uint8_t* tx, size_t n, uint8_t* rx, size_t rxLen, uint32_t, void* p) {
    std::vector<uint8_t> frame(tx, tx + n); frame.insert(frame.begin(), slave); static_cast<Bus*>(p)->reads.push_back(frame);
    std::memset(rx, 0, rxLen); return e::TransportResult::Ok(n, rxLen);
  }
  e::Config config(V variant, uint8_t address) {
    e::Config c; c.i2cWrite = write; c.i2cWriteRead = read; c.i2cUser = this; c.nowMs = clock; c.timeUser = this;
    c.variant = variant; c.i2cAddress = address; c.maxTxBytes = 300; return c;
  }
};
static void presetValues(const Preset& p) {
  const char* name = e::variantName(p.variant); const e::Geometry g = e::geometryFor(p.variant);
  CHECK(g.capacityBytes == p.capacity && g.pageSizeBytes == p.page && g.wordAddressBytes == p.pointerBytes && g.writeCycleMs == p.writeCycleMs);
  CHECK(g.bankAddressBits != 0 || g.bankAddressShift == 0);
  Bus b; e::EEPROM24Cxx d; uint8_t byte = 0xA7; std::vector<uint8_t> frame = p.frame;
  CHECK(p.address == p.capacity - 1U); CHECK(d.bind(b.config(p.variant, p.straps)).ok()); CHECK(d.capacityBytes() == p.capacity);
  CHECK(d.readByte(p.address, byte).ok() && b.reads.back() == frame); byte = 0xA7;
  CHECK(d.startWrite(p.address, &byte, 1).ok()); CHECK(d.poll(0).inProgress()); frame.push_back(0xA7); CHECK(b.writes.back() == frame);
  b.ms = p.writeCycleMs; CHECK(d.poll(b.ms).inProgress()); b.ms = p.writeCycleMs + 1U; CHECK(d.poll(b.ms).ok()); // Plus one clock step.
  // Every base address with a pin in place of an address bit is refused.
  for (unsigned address = 0x50; address <= 0x57; ++address) {
    e::EEPROM24Cxx other; CHECK(other.bind(b.config(p.variant, static_cast<uint8_t>(address))).ok() == ((address & ~unsigned{p.straps}) == 0));
  }
  // The first chunk ends at the page: 128 data bytes per write are the limit of this library.
  e::TransferResult r; CHECK(d.takeResult(r).ok()); b.writes.clear(); CHECK(d.startFill(0, 0, 512 < p.capacity ? 512 : p.capacity).ok());
  CHECK(d.poll(b.ms).inProgress()); CHECK(b.writes[0].size() == 1U + p.pointerBytes + (p.page < 128 ? p.page : 128));
}
static void everyPresetHasSource() {
  const char* name = "presets"; unsigned variants = 0;
  while (std::strcmp(e::variantName(static_cast<V>(variants)), "invalid") != 0) ++variants;
  CHECK(presets.size() == variants - 1U); // CUSTOM has no values of its own.
  for (size_t i = 0; i < presets.size(); ++i) for (size_t k = 0; k < i; ++k) CHECK(presets[i].variant != presets[k].variant);
  // Only the parts of the table have an Identification Page.
  for (unsigned v = 0; v <= variants; ++v) {
    const Identification* row = nullptr; for (const Identification& i : identification) if (i.variant == static_cast<V>(v)) row = &i;
    const e::IdentificationPage page = e::identificationPageFor(static_cast<V>(v));
    CHECK(page.pageBytes == (row ? row->page : 0) && page.uniqueIdBytes == (row ? row->uniqueId : 0) && page.lockStatusReadable == (row && row->lockState));
    if (row) CHECK(e::geometryFor(row->variant).pageSizeBytes == row->page); // The driver splits both by one size.
  }
  for (const uint32_t value : {e::geometryFor(V::CUSTOM).capacityBytes, e::geometryFor(static_cast<V>(variants)).capacityBytes}) CHECK(value == 0);
}

struct Constant { const char* text; uint32_t code, sheet; const char* source; };
#define CONSTANT(text, sheet, source) {#text, static_cast<uint32_t>(e::text), sheet, source}
static const Constant constants[] = {
    CONSTANT(cmd::DEFAULT_ADDRESS, 0x50, "ZD24C02B p.6: 1010b, A2 A1 A0 low"),
    CONSTANT(cmd::MIN_ADDRESS, 0x50, "ZD24C02B p.6"),
    CONSTANT(cmd::MAX_ADDRESS, 0x57, "ZD24C02B p.6: 1010b, A2 A1 A0 high"),
    CONSTANT(cmd::DEFAULT_WRITE_CYCLE_MS, 5, "ZD24C02B p.13: tWR max"),
    CONSTANT(cmd::MAX_WRITE_DATA_BYTES, 128, "limit of this library, not of a chip"),
    CONSTANT(cmd::MAX_READ_CHUNK, 128, "limit of this library, not of a chip"),
    CONSTANT(cmd::IDENTIFICATION_ADDRESS, 0x58, "M24M01-D p.13, ZD24C32A p.7: 1011b, address pins low"),
    CONSTANT(cmd::IDENTIFICATION_SELECT, 0x04, "M24M01-D p.17, ZD24C32A p.9: address bit A10, in the high byte"),
    CONSTANT(cmd::IDENTIFICATION_LOCK_DATA, 0x02, "M24M01-D p.17, ZD24C32A p.9: xxxx xx1x"),
    CONSTANT(cmd::UNIQUE_ID_BYTES, 8, "ZD24C32A p.9: the first 8 bytes are effective"),
    CONSTANT(cmd::UNIQUE_ID_READ_BYTES, 32, "ZD24C32A p.9"),
    CONSTANT(cmd::TIMER_QUANTIZATION_MARGIN_MS, 1, "default clock step, not a chip value"),
};
static void constantValues() {
  for (const Constant& c : constants) { const char* name = c.text; CHECK(c.code == c.sheet); }
}
int main() {
  everyPresetHasSource(); constantValues();
  for (const Preset& p : presets) presetValues(p);
  if (failures == 0) std::printf("[PASS] data sheet values\n");
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
