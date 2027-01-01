# EEPROM24Cxx

EEPROM24Cxx is a framework-neutral C++17 driver for I2C EEPROMs. It defaults
to the **Zetta ZD24C02B-MAGMT** with 256 bytes, 8-byte pages, a one-byte
address pointer and a maximum write cycle of 5 ms.

Choose the [memory layout](docs/integration.md#presets-and-custom-geometry)
for the fitted part before writing. Presets cover common 24C01 through 24C512
layouts, Microchip 24LC1025 and ST M24M01. Custom geometry is also supported.
Presets for larger Zetta parts and the ST M24M01-D add their
[Identification Page](docs/field-helpers.md#identification-page-unique-id-and-permanent-lock)
with its unique ID and permanent lock.
An address ACK establishes neither identity nor capacity.

- Read by byte address or from a known current pointer. Writes and fills split
  at page, bank and transport limits. Updates skip matching chunks.
- Poll a bounded number of transactions at a time, or use the optional
  [blocking and typed helpers](docs/field-helpers.md) for synchronous calls.
- Track requests, cancellation, health and partial writes with fixed buffers.
  Readback verifies contents even when write protection can suppress a write.
- Reach every function except the permanent lock from the
  [diagnostic console](examples/README.md) on ESP32-S2 or ESP32-S3 with Arduino
  or native ESP-IDF. It writes nothing at the start, and every command that
  writes asks for the word `confirm`.

## Integration

```cpp
#include <EEPROM24Cxx/EEPROM24Cxx.h>

EEPROM24Cxx::EEPROM24Cxx memory;
uint8_t bytes[16]; // Remains valid until the operation finishes.

void initializeMemory() {
  EEPROM24Cxx::Config config;
  config.i2cWrite = applicationWrite;       // Terminal TransportResult callbacks
  config.i2cWriteRead = applicationWriteRead;
  config.i2cProbe = applicationAddressProbe; // Optional SLA+W/ACK/STOP only
  config.i2cUser = &applicationBus;
  config.nowMs = applicationClock;
  config.timeUser = &applicationClockState;
  config.variant = EEPROM24Cxx::DeviceVariant::ZETTA_ZD24C02B;
  config.i2cAddress = 0x50;                 // Actual A2:A0 board straps
  config.maxTxBytes = 32;                  // Includes the pointer byte(s)
  config.maxRxBytes = 32;
  auto status = memory.bind(config);        // No I2C, does not identify the chip
  if (status.ok()) status = memory.startRead(0, bytes, sizeof(bytes), 1000);
  handleAdmission(status);                 // OK means admitted, not completed
}

void serviceMemory(uint32_t nowMs) {
  (void)memory.poll(nowMs, 1);              // At most one physical callback
  EEPROM24Cxx::TransferResult result;
  if (memory.takeResult(result).ok()) {
    consumeResult(result, bytes);          // Consume every terminal result once
  }
}
```

Supply the named callbacks, contexts and handlers in your application.
One serialized owner manages the bus, pins, locking, write protection and
recovery. Each I2C callback must enforce its timeout, complete one transaction
before returning and report exact successful byte counts. Never retain borrowed
buffers, retry a transaction internally or re-enter the driver.
The clock hook and `poll()` argument must use the same wrapping millisecond domain.
Nonzero logical deadlines require the clock hook. Clockless owners use a zero
logical deadline and may cancel through their own scheduling policy.

For an explicit programming operation, call
`startWrite(address, data, length, true, timeoutMs)` to enable readback verification,
then service and consume it the same way. Keep `data` unchanged until completion.
STOP starts the write cycle. The driver polls readiness with an address-only
probe when configured, otherwise it waits for the configured write time.
After a failure or cancellation the write cycle still runs. With a clock hook the
next call answers BUSY until it is over; without one, call `tick()` or `poll()`.
If the chip may have lost power, or after a bus recovery, call
`invalidateDeviceState()`. Inspect accepted, completed and verified byte counts
and write-commit evidence before deciding what to do next. The driver never
replays an uncertain write.

| Header | Contents |
| --- | --- |
| `EEPROM24Cxx/EEPROM24Cxx.h` | Cooperative driver `EEPROM24Cxx::EEPROM24Cxx` and `SettingsSnapshot`; includes every header below except `BlockingMemory.h` and `MemoryHelpers.h` |
| `EEPROM24Cxx/Config.h` | `Config`, callback signatures, timeout and transport limits |
| `EEPROM24Cxx/Types.h` | `DeviceVariant`, `Geometry`, `TransportResult`, `TransferResult`, state enums and name functions |
| `EEPROM24Cxx/Status.h` | `Status`, `Err`, `BusyDetail` |
| `EEPROM24Cxx/Version.h` | Generated version constants and build metadata |
| `EEPROM24Cxx/BlockingMemory.h` | Optional synchronous facade and typed reads/writes (compiled from `src/BlockingMemory.cpp`) |
| `EEPROM24Cxx/MemoryHelpers.h` | Header-only endian/IEEE codecs, range/page helpers and CRC32 |
| `EEPROM24Cxx/CommandTable.h` | Address range, chunk and timing constants in `EEPROM24Cxx::cmd` |

Read the [ownership and completion contract](docs/integration.md) before
writing an adapter. It also lists `Config` defaults and status codes.
The [documentation index](docs/README.md) links to the API guides, test
procedures and recorded results.

## Console and bench tools

See the [console guide](examples/README.md) for building, flashing and all
commands. Start with these lines, they write nothing:

```console
help
scan
settings
status
read 0 64
```

The [hardware procedure](docs/hardware-validation.md) covers the host tools
available in a repository checkout. They speak the console of release 1.1.1 and
do not work with the one above. Preview the default read-only campaign without
opening a serial port.

```sh
python tools/hil_runner.py --dry-run --model zetta --address 0x50 --out build-hil
```

| Tool | Purpose |
| --- | --- |
| `tools/hil_runner.py` | Read-only qualification, optional rejection checks and scratch suites, then an optional **read-only** soak |
| `tools/hil_bench.py` | Benchmarks, fault procedures, timeout sweeps and a **mixed write/read** soak |
| `tools/hil_flash.py` | Flash a single firmware image with esptool on an explicit port |

Both qualification tools require `--allow-write`, `--scratch-address` and
`--scratch-length` before programming EEPROM. Use a disposable range and keep
an independent backup. Scratch tests consume endurance even when restoration
succeeds. The backup of the console in RAM is lost on reset.

## Build and test

Run these commands from a repository checkout. The PlatformIO library package
omits the test suites, host tools, scripts and root PlatformIO project.

```sh
cmake -S . -B build-eeprom -DEEPROM24CXX_BUILD_TESTS=ON
cmake --build build-eeprom
ctest --test-dir build-eeprom --output-on-failure
python tools/check_contracts.py
python tools/check_reference_archive.py
```

Host tests require Python 3.10 or newer and use only its standard library.
CTest also runs the Python tool tests and the console of the examples with a
model of the memory. The live serial tools separately require `pyserial`;
`tools/hil_flash.py` needs esptool.
On Windows use Ninja (`-G Ninja`) or MinGW Makefiles. The existing VS Code-managed
PlatformIO installation is used through the repository wrapper:

```powershell
.\scripts\pio.cmd test -e native
.\scripts\pio.cmd run -e native_core_no_arduino
.\scripts\pio.cmd run -e esp32s3dev -e esp32s2dev
.\scripts\pio.cmd run --project-dir examples/esp_idf/basic -e esp32s3 -e esp32s2
```

Native ESP-IDF 5.5.5 or newer, using `driver/i2c_master.h`, also supports:

```sh
idf.py -C examples/esp_idf/basic set-target esp32s3 build
```

The IDF example resolves its component dependency from the checkout folder name,
so `24Cxx` and renamed package checkouts work.

Configure example pins in `examples/common/BoardConfig.h` for your board.

## Version

Release notes are in the [changelog](CHANGELOG.md).
`library.json` is the version source. After changing it, run
`python scripts/generate_version.py sync`, which regenerates
`include/EEPROM24Cxx/Version.h` and the versions in `idf_component.yml` and
`Doxyfile`. The same script's `bump patch|minor|major` and `set X.Y.Z` commands
update `library.json` first. Never edit `Version.h` by hand.

`Version.h` provides `EEPROM24Cxx::VERSION` (`"X.Y.Z"`), `VERSION_MAJOR`,
`VERSION_MINOR`, `VERSION_PATCH`, `VERSION_CODE` (`MAJOR * 10000 + MINOR * 100 + PATCH`),
its compatibility alias `VERSION_INT` and `VERSION_FULL`, plus `BUILD_DATE`, `BUILD_TIME`,
`BUILD_TIMESTAMP`, `GIT_COMMIT` and `GIT_STATUS`. Each string comes from an
`EEPROM24CXX_*` macro, such as `EEPROM24CXX_VERSION_STRING`, that a build may
predefine. Build metadata reads `unknown` unless the build defines it. The root
PlatformIO environments run the same script as `pre:` and `post:` extra
scripts, and the `examples/esp_idf/basic` PlatformIO project runs it through
its `version_metadata.py`; both add the build time and commit to project
sources only, so repeat builds reuse the compiled framework. The example built
with `idf.py` gets the commit from the same script. CMake and builds from an
exported package default to `unknown` for this metadata, and so does the state
if Git gives no answer. The console shows version, commit and state with
`version`.

## References and evidence

[Manufacturer datasheets and source research](docs/reference/README.md) include
local reference files, revisions, URLs and checksums. Generic family layouts are
not interchangeable across every manufacturer: verify the fitted part's page
size, bank-bit placement, write time, address pins and supply limits.
See [source provenance](docs/provenance.md) and the
[sibling-library comparison](docs/library-comparison.md) for implementation history.

[Recorded bench results](docs/validation.md#summary) come from serial output
on one ESP32-S3 board with a ZD24C02B-MAGMT at `0x54`. The December 2026 runs
covered Arduino and native ESP-IDF. On Arduino, two back-to-back mixed soaks
passed over 16 h 51 min at 400 kHz. A separate [24-hour read-only soak](docs/validation.md#runners-24-hour-read-only-soak-2026-12-07-to-2026-12-08)
passed 52,367 cycles at 100 kHz. The records also describe earlier failures.

The [bench checklist](docs/hardware-validation.md#bench-coverage) distinguishes
serial observations from outstanding tests, including electrical timing, WP,
ESP32-S2 hardware, other EEPROM families, power loss, retention and endurance.
