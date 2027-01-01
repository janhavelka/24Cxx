# Changelog

All notable changes to EEPROM24Cxx are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- Presets for Zetta ZD24C32A, ZD24C128A, ZD24C256A, ZD24C512A, ZD24C1MA and
  ST M24M01-D with their Identification Page: calls to read and write it, to
  read the unique ID (ZD24C32A) and the lock state (M24M01-D). Other presets
  answer UNSUPPORTED and work as before. The state LOCKED needs a transport that
  can name the refused byte. The ESP32 cannot, so a locked page stays UNKNOWN there.
- `startLockIdentificationPagePermanently()`, its `request*` form and
  `BlockingMemory::lockIdentificationPagePermanently()` lock that page for ever.
  They need a named consent, send the command once and answer ALREADY_SENT until
  the chip shows that the page is open. A successful `bind()` lifts this guard,
  because the new binding can be another chip. No other call can lock the page.
- `Config::clockStepMs` for clocks with steps longer than 1 ms, such as a 10 ms
  scheduler tick. The write-cycle wait is rounded up to whole steps, plus one.
- `invalidateDeviceState()` tells the driver that the chip may have restarted.
- `TransportCode::NOT_STARTED` for a callback that refuses before any bus
  traffic. It changes no health counter and proves that a write had no effect.
- Tests compare every preset and protocol constant with the values of a data
  sheet, and `tools/check_contracts.py` reports a constant without such a row.
- `examples/common/testkit` holds the shared console and I2C bus of the THYMOS
  device libraries as a copy, `tools/testkit/check_copy.py` proves that nobody
  changed it here.
- `tools/run_24cxx_hil.py` tests a memory on a board with the new console: every
  command, each setting with two values, refusals, cancelled jobs, a bus reset
  and soaks. It writes only to 64 bytes that the bench file names, puts them back
  and gives a verdict. CI runs the same plan against the console with a model of
  each part, good, with more than 30 faults and with firmware for another part.
  See the [hardware validation guide](docs/hardware-validation.md#hardware-test).
- `examples/permanent_lock` for Arduino and ESP-IDF is the only example that can
  lock the Identification Page. It needs the serial number of the chip, a page
  that was written and read back, and a proven open page. Its `state` also tells
  on an ESP32 whether the page is locked, without a write.
  `tools/run_24cxx_permanent.py` does the lock with a person at the board and
  proves it, also after a power cycle. Tested with a model of the memory, not yet
  with a real chip.
- The examples take the memory for the start from the build defines
  `EEPROM24CXX_MODEL` and `EEPROM24CXX_I2C_ADDRESS`.
- The driver header lists all calls that write, with their effect, limits and
  wear, and names the longest time of the synchronous reads.

### Fixed

- The old console kept half a typed line when the host went away, gave wrong
  offsets and values for some differences, answered OK for `scratch` without a
  test, stayed BUSY after `job auto 0`, joined strings into one line and said OK
  after a failed bus reset. The new one does none of that.
- A build says `unknown` for the state of its sources when Git gives no answer.
  Before, it said `clean`. The version script no longer takes the commit of
  another repository around an unpacked package. The ESP-IDF example built with
  `idf.py` now shows its commit.
- An accepted write no longer fails when an ACK-polling callback gets the busy
  answer within the write cycle but returns after it. The driver now decides by
  the time the probe started, and the next `poll()` probes again. Before, such a
  late return ended the write with I2C_NACK_ADDR and one tracked failure.
- The deadline of a `BlockingMemory` call now counts from the start of the call.
  Before, it started with the first poll, so a task that was stopped in between
  could still start a write after the limit.
- Without a clock hook, the write-cycle wait now starts with the first later time
  that the driver gets after the write. Before, it counted from the time given to
  `poll()` plus the callback timeouts, so a task stopped between its clock
  reading and the write could end the wait while the chip was still busy.
  `writeReadyAtMs` is only the earliest possible value until that first time.
- An expired write-cycle wait or logical deadline stays expired. Before, it could
  open again when nobody serviced the driver for 25 or 50 days.
- With a clock hook, `bind`, `begin`, `start*`, `request*`, `probe`, `recover` and
  the synchronous reads now see the end of an earlier write cycle themselves.
  Before, they answered BUSY until somebody called `tick()` or `poll()`.
- Without a clock hook, `bind`, `start*` and `request*` are now accepted during an
  earlier write cycle, and the transfer waits for its end in `poll()`. Before,
  they could answer BUSY for ever.
- An update that skipped every chunk reports `writeStatus` OK also when its last
  comparison reaches the logical deadline.
- A callback that reports NACK_ADDRESS and NOT_COMMITTED together with completed
  TX bytes contradicts itself. The driver now treats the write as INDETERMINATE
  and keeps the write-cycle barrier.

### Changed

- The examples have a new console on the shared parts, with one source for
  Arduino and ESP-IDF. It reaches every call of the driver and of
  `BlockingMemory` except the permanent lock, now also the Identification Page
  (`page read`, `page write`, `page wverify`, `page state`, `uid`), models with
  that page, transfers past the driver (`raw read`, `raw current`, `raw write`)
  and typed values (`get`, `put`). A program can send numbered requests with a
  checksum. [examples/README.md](examples/README.md) lists all commands.
  - Every command that writes needs a last word `confirm`: `write`, `wverify`,
    `update`, `uverify`, `fill`, `fillverify`, also `busreset`. Data is one word
    of hex digits, `write 0 0102 confirm`.
  - A write without an answer is read back first, then the end line says
    `stored=yes`, `no` or `unknown`. A difference has its real address. The end
    line counts the writes.
  - A test that writes puts the old bytes back by itself, also after an error or
    a stop, and says `restored`. `restore confirm` is only for a test that could
    not.
  - Settings can change at any time and take effect with `init` or `bind`.
    Before, they needed `end` first.
  - Same word, other meaning or form: `probe` also takes an address; `status`
    shows the driver and the job; `result` repeats the last end line; `stats`
    counts transfers; `selftest` reads all twice; `stress` needs its number of
    rounds; `text` has rows of 32 bytes; `init` takes no address; `limits`,
    `offline`, `timeout`, `writecycle` and `layout` have fixed ranges.
  - Other words:

    | Before | Now |
    | --- | --- |
    | `stop` | `cancel` |
    | `discover`, `detect` | `scan` |
    | `dump`, `hexdump`, `readbyte`, `cur` | `read`, `sync byte`, `current` |
    | `strings` | `text` |
    | `writebyte` | `put u8` |
    | `wp 1`, `wp 0` | `wp on`, `wp off` |
    | `iface_reset` | `busreset confirm` |
    | `cfg`, `snapshot`, `bus`, `size`, `geometry`, `timing`, `variants`, `model` alone | `settings`, `help model` |
    | `page` with an address | `where` |
    | `progress`, `job`, `health`, `drv`, `state`, `online`, `diag` | `status` |
    | `job auto 0`, `job auto 1` | the `job` commands wait for `job step` or `job go` |
    | `job cancel`, `job timeout`, `job result` | `job end cancel`, `job end timeout`, `result` |
    | `deadline` | `job limit` for transfers by hand. Each long command has its own limit |
    | `xfer_stats`, `xfer_reset`, `xfer_assert` | `stats`, `stats reset` |
    | `rw_suite`, `stress_mix`, `randbench` | `test write` |
    | `xfer_demo`, `typed_demo` | the `job` commands, `get` and `put` |
    | `scratch` | the end line of the test, `status` |
    | `?`, `ver`, `selfcheck` | `help`, `version`, `selftest` |
    | `verbose`, `hilmark`, `console`, `heap`, `watch` | none |
- The ESP-IDF example on ESP32-S2 now uses the USB port of the chip. Before, it
  used UART0 at GPIO43 and GPIO44, and `EEPROM24CXX_SERIAL_TX` and `_RX` are
  gone. Delete an old `sdkconfig` once.
- Where the build sets them, `GIT_COMMIT` and `VERSION_FULL` have all 40 digits
  of the commit (were 7).
- The new hardware test replaces `tools/hil_runner.py`, `tools/hil_bench.py` and
  `tools/hil_flash.py`, which only knew the old console. The recorded results of
  these tools stay. Host tests need Python 3.11 now.
- The examples use the shared I2C bus for Arduino and ESP-IDF. It takes every
  address up to 0x7F, so the Identification Page at 0x58 to 0x5F works. The old
  adapters refused these addresses. Arduino now sends up to 130 bytes in one
  transfer (was 32). A write that failed on Arduino or ESP-IDF ends as
  I2C_ERROR with unknown effect, because neither framework can prove which byte
  got no acknowledge. Both examples free the bus once at the start.
- The rule for I2C callbacks in `Config.h` now says that they must not reset or
  clock the bus. An adapter may start its own master driver again before a
  transaction, if nothing of that shows on the bus.
- The lowest supported ESP-IDF version is now 5.5.5 (was 5.3). The I2C driver of
  5.4 can wait without a limit for a free bus after a NACK, so a call could
  outlast its timeout. CI builds the native example with 5.5.5 and 6.0.1, and
  with 6.1 for ESP32-S3.
  Projects on ESP-IDF 5.3 to 5.5.4 stay on EEPROM24Cxx 1.1.1.
- `BlockingMemory` methods now wait for the end of an earlier write cycle inside
  their own deadline. Before, they answered BUSY. If the deadline comes first,
  they return TIMEOUT with the detail `BusyDetail::WRITE_CYCLE` and send nothing.
  An active transfer or an unconsumed result still gives BUSY.
- Updated the integration and hardware guides to distinguish read-only
  and mixed soaks, explain backup and restoration checks, and link the
  recorded ESP32-S3 results. Consolidated older software test reports and
  retired the completed scratch validation prompt.
- Simplified write-cycle timing and transfer bookkeeping and cleaned up unused
  test and host-tool code. The public driver API is unchanged.

## [1.1.1] - 2026-12-08

### Fixed

- `tools/hil_flash.py` runs esptool with UTF-8 output. esptool 5.x prints a
  Unicode progress bar; with piped or redirected output on Windows it crashed
  after erasing the flash, leaving the board boot-looping on a blank image.
- The native ESP-IDF example's PlatformIO project now reports the build time
  and Git commit in `version` instead of `unknown`. Its `version_metadata.py`
  runs `scripts/generate_version.py` when building from a repository checkout.
  For ESP-IDF projects the script adds the metadata to `build_src_flags` during
  the `pre:` phase, because PlatformIO's ESP-IDF builder compiles project
  sources in its own environment; only those sources recompile on a repeat
  build. `generate_version.py` also finds the library root from a project in a
  subfolder.
- The ESP32-S3 examples no longer report a false `connected=0` in `console`.
  ESP-IDF's `usb_serial_jtag_is_connected()` uses up its tolerance for ticks
  without a USB start-of-frame and does not refill it while connected, so after
  a few hours a single such tick reads as a disconnect for about 1 ms. A 24-hour
  read-only soak stopped on one such sample after 2.6 hours, although the host
  received that reply. The new `examples/common/HostPresence.h` reports absence
  only after the flag stays false for 250 ms and is sampled on every loop pass.

### Changed

- `docs/validation.md` records the runner's 24-hour read-only soak on the
  ESP32-S3 bench board (Arduino example, 100 kHz). It passed 52 367 cycles
  with every read and CRC equal to the saved image, no failed driver transfer,
  a flat heap and no dropped console bytes. The first attempt, stopped by the
  false disconnect reading fixed above, is recorded too.
- `docs/validation.md` and `docs/hardware-validation.md` record the bench chip's
  top marking as read by the operator (`ZD24C02`, `01GE60`) and the board's WP
  strap (tied low through a 0 Ω resistor; testing WP high needs rework).
- The root PlatformIO project and the native ESP-IDF example share the
  platform pin through `platformio-pins.ini` (also in the package), so the two
  can no longer drift apart.
- The Zetta preset and `Geometry`'s default write-cycle time use
  `cmd::DEFAULT_WRITE_CYCLE_MS` instead of a separate literal; the value is
  unchanged (5 ms).
- Document the whole public API for Doxygen and build it strictly: every
  public type, member, enum value, function and parameter in
  `include/EEPROM24Cxx/` is described, `Doxyfile` fails on any warning and
  publishes the README, guides and validation records as pages, and a CI
  `docs` job builds it. The generated `Version.h` macros are documented too.
- Documentation cleanup against the code:
  - `docs/integration.md` gains tables of every `Config` field with its default
    and range, the status codes and the presets with their legal addresses.
  - `examples/README.md` lists every CLI command, alias and data limit, the
    build-time defines and flashing notes.
  - `docs/validation.md` opens with a summary of what is validated on hardware
    and what is still open; `docs/hardware-validation.md` has one coverage
    table.
  - Stale statements, numbers and links are corrected throughout.
- Rewrite the 1.1.0 changelog entries for accuracy: fixes to features that
  were new in 1.1.0 moved into the matching Added items, and missing
  user-visible changes (example build requirements, CLI behavior changes, the
  scan-during-write-cycle fix) are listed.

## [1.1.0] - 2026-12-07

### Fixed

- A transport callback that returns an unknown `TransportCode` can no longer
  claim `NOT_COMMITTED` and so skip the write-cycle wait after a write that may
  have been accepted. Only recognized failure codes can prove that nothing was
  written; unknown or malformed results count as `INDETERMINATE`, which keeps
  the wait and the rule that a write is never replayed.
- `TransferResult::writeStatus` reports `IN_PROGRESS` until the first write is
  attempted (it reported `OK` before), and a `VERIFY_MISMATCH` status carries
  the mismatch offset in its detail. `end()` now clears the selected geometry,
  so an unbound `settingsSnapshot()` no longer mixes the previous chip's layout
  with the default variant; a retained result and a pending write-cycle wait
  still survive `end()`.
- Round ESP32 example I2C timeouts up to whole RTOS ticks
  (`examples/common/RtosTimeout.h`), so ESP-IDF never gives up before the
  requested time. Before this, `timeout 1` failed 13 of 30 selftests at 1 MHz on
  the Arduino build, and in the native IDF example (100 Hz tick) values below
  10 ms became zero ticks. Each ESP-IDF wait can now last up to two ticks longer
  than requested. The example `WireTransport` adapter takes the tick rate, and
  the native IDF adapter caps the value so `pdMS_TO_TICKS` cannot overflow. On
  the 2026-12-05 bench, `timeout` 1, 2, 3 and 5 ms each passed 30 of 30
  selftests and a read stress on both examples (Arduino at 400 kHz, native IDF
  at 100 kHz; the 1 MHz case was not rerun).
- Route ROM printf output to UART0 in the ESP32-S3 Arduino example, so Arduino
  core logs no longer interleave with CLI output on the USB Serial/JTAG console.
  Besides the ROM print channels, this clears the S3 ROM flag (`g_usb_print`)
  that copies ROM output to USB; without it the logs still reached USB on the
  bench. Core logs and early boot, watchdog and brownout messages now need a
  USB-serial adapter on GPIO43; panic output still reaches USB.
- The example CLI refuses `scan` and `discover` while a cancelled write's
  programming cycle is still pending. These scans bypassed the driver and could
  probe the EEPROM in the middle of its write cycle.
- Example consoles no longer block the loop that owns the EEPROM when the host
  is slow or paused: output goes through a fixed 16 KiB queue with zero-wait
  writes, input is polled in bounded steps, and a line damaged by detected
  receive overflow is discarded instead of executed. The native IDF example no
  longer reads input in a separate task.
- Arduino example Wire adapter: it restores the previous Wire timeout after
  every call, sets the 32-byte buffer size before enabling I2C, checks every
  received byte, and disables itself after a buffer error until the application
  reinitializes it. The native IDF example reports ordinary NACKs as
  `NACK_UNSPECIFIED` instead of a generic I/O error, and its failed reads and
  probes no longer carry write-effect uncertainty.
- The CLI's direct `processCommand()` entry rejects control and non-ASCII
  characters, as serial input already did. Calling `Cli::setup()` again while
  work, a write-cycle wait or a scratch backup is pending is refused instead of
  replacing the CLI's target and callbacks underneath it; an invalid replacement
  keeps the current target.
- Stop recompiling the Arduino framework on every PlatformIO build.
  `generate_version.py` now also runs as a `post:` script and adds the build
  date, time and Git commit to project sources only (bench host: 152 s framework
  build, then 39 s per repeat build). Without the `post:` entry it warns and
  keeps the old global defines.
- Native tests: PlatformIO's `native` environment now runs the CLI tests it
  previously skipped, and the test EEPROM models use explicit `uint32_t` bank
  arithmetic, fixing Linux GCC conversion errors without weakening CI warnings
  or sanitizers.

### Changed

- The examples now drive their consoles directly, which changes how to build
  and connect:
  - Both examples build only for ESP32-S2 and ESP32-S3. The Arduino example
    requires Arduino-ESP32 3.3.11 or newer and `ARDUINO_USB_CDC_ON_BOOT=0`, and
    stops with a build error otherwise. On S3 it uses the USB Serial/JTAG
    driver; on S2 it uses TinyUSB CDC, which needs DTR asserted (`--dtr 1` in
    the host tools) and no longer reboots on a 1200-baud/control-line sequence,
    so later flashing may need the board's BOOT/RESET buttons.
  - The native ESP-IDF example disables the SDK console, so `printf` and
    `ESP_LOG` output no longer reaches the terminal; regenerate an existing
    `sdkconfig`. On ESP32-S2 its console is UART0 through a USB-UART adapter
    (GPIO43 TX, GPIO44 RX by default). Power management and tickless idle are
    disabled for long connected runs.
- The library has a second source file, `src/BlockingMemory.cpp`, for the
  optional blocking facade. The CMake, ESP-IDF component and PlatformIO builds
  include it; builds that list sources by hand must add it to use
  `BlockingMemory`.
- CLI startup binds the target and calls `recover()` for a tracked presence
  check, so a missing EEPROM shows as degraded health. Startup prints health
  and help and never programs the EEPROM.
- `read`/`dump` (and the new `hexdump` alias) accept any range within the
  configured chip and print hex with ASCII; they were limited to 256 bytes of
  hex.
- `stress [N [interval_ms]]` reads each window of up to 16 bytes twice, compares
  the two reads and moves across the whole array; it previously read the same
  16 bytes at address 0. It takes an optional interval and prints periodic
  `Repeat:` summaries with rounds, bytes and latency. A mismatch fails the
  command without discarding the successful read evidence.
- CLI transfer reports print symbolic kind, state and status names instead of
  numbers, plus the request ID, separate write, verify and compare statuses, and
  full error detail.
- Package metadata: authors and copyright are THYMOS Solution s.r.o. and Jan
  Havelka, with info@thymos.cz as contact, in LICENSE, source headers,
  `library.json` and `idf_component.yml`. Both manifests name the GitHub
  repository as homepage and repository.
- Internal simplification with no intended behavior change: each driver stores
  only its changing health counters (a smaller object; `settingsSnapshot()`
  reports the same fields), reads share one transaction path, write-effect
  evidence is checked in one place, the blocking facade consumes results in one
  place, and the examples share one command-alias table, adapter counters,
  probe-status mapping and Wire initialization for startup and recovery.

### Added

- Request IDs: `requestRead`, `requestWrite`, `requestFill`, `requestVerify`,
  `requestVerifiedWrite`, `requestVerifiedFill`, `requestCurrentRead` and
  `requestUpdate` take a caller ID (1..0x7FFFFFFF), and `pollTransfer`,
  `cancelTransfer`, `takeTransferResult` and `timeoutTransfer` take it back, so
  a delayed owner action cannot affect newer work: it gets `BUSY` with
  `REQUEST_ID_MISMATCH` and causes no I2C. `start*` calls get automatic IDs,
  reported in `TransferResult::requestId`. `timeoutTransfer()` lets owners
  without a clock hook end a transfer as timed out, keeping its write evidence
  and the write-cycle wait.
- Current-address reads (`readCurrentAddress`, `startCurrentRead`,
  `requestCurrentRead`) for transports that opt in with
  `Config::supportsCurrentAddressRead`. They run only while the driver knows the
  chip's pointer. It tracks the pointer conservatively after reads (and after
  Zetta page writes) and forgets it on bind, on failures or through
  `invalidateCurrentAddress()`.
- Compare-before-write updates (`startUpdate`, `requestUpdate`): each page
  chunk is read first and written only if it differs, saving endurance.
  `TransferResult` adds `bytesCompared`, `bytesSkipped`, `comparisonAttempted`
  and `compareStatus`; `TransferKind` adds `CURRENT_READ`, `UPDATE` and
  `VERIFIED_UPDATE`.
- `TransferResult::verificationAttempted` and `verifyStatus` keep the last
  readback result apart from the overall status, so it survives a later cancel
  or timeout.
- Synchronous `readByte()`, `readOnce()` and `read()` (no waiting or retries;
  tracked by health), and `init()`/`unbind()` aliases.
- Optional `BlockingMemory` facade for synchronous code: read, write, fill,
  verify, update and CRC32 calls that run to completion through an
  application-supplied wait callback and clock; typed little- and big-endian
  integer, `bool`, `float` and `double` accessors; and `waitUntilReady()`, which
  returns `TIMEOUT` if an application wait overruns the deadline, even when the
  write cycle ended meanwhile. Header-only `MemoryHelpers.h` holds the codecs,
  page/bank/range helpers and CRC32.
- Getters and names matching the sibling libraries such as MB85RC:
  `driverState()`, `getConfig()`, `getSettings()`, `capacityBytes()`,
  `maxAddress()`, `variantName()`, `pageSizeBytes()`, `pageRemaining()`,
  `maxWriteDataBytes()`, `maxReadDataBytes()`, the health counters and
  timestamps, `toString()` overloads and `transportCodeName()`,
  `writeCommitName()`, `transferKindName()` and `transferStateName()`, and the
  `SettingsSnapshot` fields `bound`, `maxAddress` and current-address state.
- First physical bench validation (2026-12-04, `docs/validation.md`): a
  ZD24C02B-MAGMT on an ESP32-S3 board with the Arduino example passed
  whole-array scratch campaigns at 100 kHz, 400 kHz, 800 kHz and 1 MHz, the
  scheduler and fault procedures, and a one-hour mixed write/read soak at
  1 MHz. Its findings led to the timeout, S3 console and rebuild fixes above.
  It also documents:
  - Arduino-ESP32 reports a read from an absent address as a generic
    `I2C_ERROR`, not `I2C_NACK_ADDR`;
  - USB resets left this board in ROM download mode; `--after watchdog_reset`
    starts the firmware;
  - every device on a shared bus must be rated for the chosen clock;
  - how to build clock variants without editing files.
- Second bench session (2026-12-05): the `hil_bench.py` `bench`, `procedures`
  and `timeouts` runs passed on the Arduino example at 400 kHz and, for the
  first time on hardware, on the native ESP-IDF example at 100 kHz. An
  interrupted restoration was recovered with `restore confirm`, and the driver's
  tracked pointer matched the chip's page-write pointer. Three Arduino soaks at
  400 kHz: an 8-hour run and an 8 h 51 min extension passed back to back; an
  earlier run stopped after 7 h 8 min when a console response was missing
  64 bytes. No EEPROM failure was observed. The native ESP-IDF example also
  reports a read from an absent address as `I2C_ERROR` (ESP-IDF 5.5.5 returned
  `ESP_ERR_INVALID_STATE`); probes and `begin` keep `I2C_NACK_ADDR`.
- CLI memory commands: `text` (escaped ASCII), `strings` and `crc` (CRC32)
  stream any range one transaction at a time; `selftest` reads the whole
  configured array; `watch` repeats a read; `current` performs a current-address
  read; `update`/`uverify` compare before writing. Also `variants`, `size`,
  `heap` and `verbose`.
- CLI help and detection: `help <topic>`, `help <command>` and a read-only
  `help quickstart`; `detect` (alias of `discover`) reports configured bank
  coverage and keeps per-address transport errors apart from absent addresses;
  `probe <address>` checks one address; profile lists show every legal base
  address; `page` shows an address's page/bank mapping, `geometry`/`timing` the
  cached layout and timing, and `offline` sets the OFFLINE threshold; `console`
  reports output-queue, loss and capability telemetry.
- CLI command sessions for automation: each asynchronous command prints
  `CLI accepted` and one terminal `CLI result` line with a session ID (`result`
  repeats it), and finished commands keep their final elapsed time. `hilmark`
  echoes serial framing markers, `job auto/step/cancel/timeout` give manual
  control of polling, `deadline <ms>` bounds a whole command, and `bus` shows
  the configured pins and clock.
- CLI test controls: while ended, `limits` lowers transfer sizes, `ackpoll`
  switches between ACK polling and the timed write wait, and `writecycle`
  lengthens (never shortens) the programming wait. `stats`,
  `xfer_stats`/`xfer_reset` and `xfer_assert` show, reset and check physical
  transfer counters.
- Optional WP control and bus recovery, shared by both examples: `wp` drives a
  WP GPIO selected with `EEPROM24CXX_WP_PIN`; it starts protected, waits 5 us
  around each change to meet the Zetta setup/hold time and stays unavailable if
  initialization fails. `iface_reset` runs the Zetta recovery sequence (up to
  nine clocks, START, then STOP) and then waits a full write cycle. Neither runs
  automatically.
- Example build settings in `BoardConfig.h`: `EEPROM24CXX_I2C_FREQUENCY_HZ`,
  `EEPROM24CXX_I2C_TIMEOUT_MS`, `EEPROM24CXX_SERIAL_BAUD`,
  `EEPROM24CXX_SERIAL_TX`/`EEPROM24CXX_SERIAL_RX` (native S2 UART) and
  `EEPROM24CXX_WP_PIN`.
- Scratch tests that consume endurance only in a caller-chosen region and only
  with a final `confirm`: `rw_suite`, `xfer_demo` (cooperative-ownership
  checks), `stress_mix` (nine-operation mixed cycles), `randbench` (random reads
  checked against a shadow image) and `typed_demo` (every public typed codec).
  Each backs up the region in RAM, checks the whole window before restoring,
  then restores and verifies it. If programming may have changed the window,
  failure or cancellation keeps the backup for an explicit `restore confirm`.
  Use `scratch` to see the primary and restoration results separately.
- `tools/hil_runner.py`, a serial qualification runner for the example CLI
  (repository-only, like all `tools/`). The default campaign is read-only: it
  saves a full-array copy, compares firmware CRC and selftest results with it,
  and exercises discovery, presence, current-address reads, stress and watch.
  `--soak-hours` adds a timed read-only soak (up to seven days) that compares
  reads and CRCs with the saved copy, samples heap, health and console, and
  keeps its logs bounded. Before the soak the runner checks the saved
  full-array image against the campaign hash. Programming tests need
  `--allow-write` and a scratch window. The runner saves the scratch preimage
  to disk before the first write and rechecks it before each programming
  step. It checks transfer counts, write effects, stage statuses and
  restoration, and stops on failure without retrying or restoring.
  Serial framing and session matching stay bounded on long runs, and error
  statuses with digits (`I2C_ERROR`, `I2C_NACK_ADDR`) are recognized.
- Runner checks and reports: firmware expectations (`--expect-version`,
  `--expect-commit`, `--expect-target`, `--expect-framework`,
  `--expect-clean`), a 30-command read-only rejection matrix
  (`--include-guards`), heap limits and checks that read-only work made no
  physical write. JSON and Markdown reports record host provenance and omitted
  procedures and are checkpointed before and after each command. A failed report
  write cannot leave a newly published PASS, a later artifact or serial-close
  error cannot hide an established FAIL, and `--require-run` makes a dry run
  exit 2 so automation cannot mistake it for a pass.
- `tools/hil_bench.py`, built from the 2026-12-04 session scripts, with
  `bench` (functional checks and timings), `procedures` (scheduler and fault
  procedures), `soak` (mixed write/read) and `timeouts` (transaction-timeout
  sweep) modes. Port, model, address, expected ACK set and expected clock come
  from arguments. Programming needs `--allow-write` and a scratch window.
  Runs that reach the final checks after programming restore any changes
  in the window and compare the whole array. The timeout sweep records failed
  selftests and stress runs, continues sampling and reports failure overall.
  `tools/hil_flash.py` runs esptool `write_flash` on
  an explicit port, with `--after watchdog_reset` as an option.
- Host tests and CI: new transport (including pure reads and bus recovery),
  helper, diagnostics, detection and console suites. CTest also runs the Python
  tool tests and a CLI transcript test against a host build of the CLI with a
  modeled EEPROM, so the runner and bench flows run in CI instead of being
  skipped; building the tests now needs Python 3.10 or newer. CI packs the
  PlatformIO package, checks its contents and builds the extracted copy with
  strict warnings.
- Documentation: `docs/field-helpers.md` maps the Zetta chip's functions to APIs
  and CLI commands. `docs/integration.md` adds guidance for firmware that runs
  the driver from its own I2C task (written for FieldCore-node): one driver per
  EEPROM behind a multiplexer, request IDs, wrapping millisecond clocks and a
  write-cycle wait that outlives cancellation. `docs/hardware-validation.md`
  covers USB/console settings, backpressure, disconnect and long-run
  procedures, and restoring an `idf_component.yml` rewritten by pioarduino when
  projects share a PlatformIO package folder. `docs/audit-2026-09-26.md`
  records the API audit against sixteen sibling I2C libraries.

### Removed

- `tools/check_idf_sdk_compile.py`, a syntax-only check against ESP-IDF
  headers; full native ESP-IDF firmware builds cover it.
- `generate_version.py` no longer guesses the header folder, a leftover from
  the TMP1x2 migration; it uses the first header listed in `library.json` and
  fails if that file is missing.

## [1.0.0] - 2026-09-22

### Added

- Zetta ZD24C02B default, generic C01 to C512 layouts, Microchip 24LC1025,
  ST M24M01 and custom geometry profiles.
- Framework-neutral, owner-polled EEPROM reads, page writes, fill and verification.
- Typed transport outcomes, write-effect evidence, write-cycle handling and passive health.
- Shared colored Arduino/native ESP-IDF diagnostic CLI, native tests and S2/S3 builds.
- Manufacturer datasheets and source research with provenance and checksums.

### Changed

- Corrected the library target from the mistakenly requested TMP102/TMP112
  temperature sensors to 24Cxx EEPROM memory. The former API is removed;
  its original commit remains in Git history and its vendor references are
  archived under `docs/archive/tmp1x2-reference/`.
