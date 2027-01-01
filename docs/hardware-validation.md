# Hardware validation

This guide has the hardware test of a board, the settings of its serial port,
the manual fault procedures and the [bench checklist](hardware-validation.md#bench-coverage)
of what still needs hardware evidence. The [validation results](validation.md#summary)
cover a single ESP32-S3 board with a ZD24C02B-MAGMT so far.

## Hardware test

`tools/run_24cxx_hil.py` sends commands to the [console](../examples/README.md) of
a board, compares the answers with what the data sheet and the settings demand,
puts back everything it changed and ends with a verdict. It needs Python 3.11
and `pyserial`, and a repository checkout. It does not flash.

1. Commit, then build and flash an example for the memory that is on the board.
   Its type and base address are the
   [build defines](../examples/README.md#build-and-flash) `EEPROM24CXX_MODEL` and
   `EEPROM24CXX_I2C_ADDRESS`, so the firmware has them after each restart too.
   The commit of the firmware must be the one of the checkout. The test needs a
   build without `EEPROM24CXX_WP_PIN`, because with that pin the memory is write
   protected at the start.
2. Copy `docs/hil/bench.example.json` to a place outside
   of the repository and describe your board, see the
   [table below](hardware-validation.md#bench-file).
3. Look at the plan. This opens no port and shows every command, its limit, the
   wanted answer and the number of writes for one page:

   ```sh
   python tools/run_24cxx_hil.py --bench bench.json --dry-run --full
   ```

4. Close other programs that use the port, then run it. The first line only
   reads. `--full` allows all classes of commands that the bench file allows.

   ```sh
   python tools/run_24cxx_hil.py --bench bench.json --framework arduino --port COM5
   python tools/run_24cxx_hil.py --bench bench.json --framework arduino --port COM5 --full
   ```

   For the ESP-IDF example say `--framework esp-idf`. At 100 kHz a full run takes
   about 2 minutes with a ZD24C02B and about 6 minutes with 128 KiB.

| Plan | Writes | Tests |
| --- | --- | --- |
| `normal` | The first 64 bytes of `scratch`, 80 to 99 times to one page. `--dry-run` shows the number for your part | All commands for the memory, the driver and the bus, each setting of the driver with two values, refused commands, cancelled and timed out jobs, an address where nobody is, a bus reset, noise with write-back and two soaks. A CRC shows that no other byte has changed |
| `--plan id_page` | The first 32 bytes of the Identification Page | The commands of that page, for a part that has one. A CRC shows that the memory has not changed |

No plan can lock the Identification Page. The lock has its
[own example and script](../examples/permanent_lock/README.md).

| Verdict | Exit code | Meaning |
| --- | --- | --- |
| PASS | 0 | All cases that were allowed ran and were good, everything is as before |
| FAIL | 1 | The board, the memory or the library did something wrong |
| BLOCKED | 2 | Nothing was tested, for example other firmware or a wrong option |
| INCONCLUSIVE | 3 | Nobody can tell, for example after Ctrl+C or a lost port |

Each run makes a folder in `hil_logs/` with `result.json` (cases, causes, what
was not tested) and `raw.log` (every line of the port). After a failed case the
runner puts the old bytes and settings back and goes on with the cases that
write nothing, because the firmware may be for another memory than the one on
the board. To notice that early, the first write is one byte. Ctrl+C once puts
everything back too. If a run was killed, the board stays claimed and the next
one says what to do: `--restore-from FOLDER` puts back what the killed run left
changed. Store the newest full run on a board as `docs/hil/<run_id>.json`.

For a longer soak give its length. Without `--full` it only reads:

```sh
python tools/run_24cxx_hil.py --bench bench.json --framework arduino --port COM5 --soak-seconds 86400
```

With `--full` each cycle also writes four times to the scratch pages. The runner
refuses a run with more than 1 % of the write cycles of the data sheet, unless
`--max-writes` allows more.

### Bench file

| Key | What to write |
| --- | --- |
| `board` | The six digits that `version` shows for your board |
| `label` | Your own name for the board |
| `target` | The chip: `esp32s3` or `esp32s2` |
| `dtr` | `true` only for Arduino on an ESP32-S2, see [the port settings](hardware-validation.md#usb-and-console-settings) |
| `part`, `part_proof` | Name, package and marking as you read them on the chip. A 24Cxx has no register for its name, so the proof stays `person` |
| `probe` | Base address and model as `probe` of the console shows them |
| `supply_mv`, `wiring` | Voltage in mV, pins, pull-ups and the level of the write protect pin, which must be low |
| `other_devices` | Every other address on the bus that `scan` shows, for example `{"name": "clock", "addr": "0x68", "general_call_ok": true}`, else `[]`. `general_call_ok` says that the device takes a bus reset without harm, the class `bus` needs that |
| `allowed_classes` | Remove `stored` for a memory that must not be written, `bus` if nobody may reset the bus |
| `scratch` | At least 64 bytes that you can lose if the power fails during the test, best over a page border and for a large memory over a bank border |
| `ranges` | Lowest and highest time in ms of one double read of 32 bytes, about 8 at 100 kHz |
| `operator` | Your initials |

`format`, `format_version`, `baud` and `off` stay as they are.

### Tests on the PC

CTest builds the console of the examples as a program with a model of the memory
and runs both plans against it (`tools/test_run_24cxx_hil.py`). Each of the 19
parts must pass with `scratch` at two places at the end of a page, and the model
says if a byte outside is written. Then come more than 30 faults of the memory,
the board and the answers and firmware for another part. None of these may end
as PASS. The script and the plan are checked by that, not the hardware.

The script of the permanent lock has the same kind of test with its own console
(`tools/test_run_24cxx_permanent.py`). CI stores the result as
`permanent-model-proof`. Without this file for its commit the script does not
open a port.

## USB and console settings

| Example | Port | Control lines of the PC |
| --- | --- | --- |
| Arduino and ESP-IDF on ESP32-S3 | USB Serial/JTAG at the USB pins of the chip | DTR=0, RTS=0 |
| Arduino on ESP32-S2 | TinyUSB at the USB pins | DTR=1, RTS=0. It sends nothing without DTR |
| ESP-IDF on ESP32-S2 | USB CDC of the ROM at the USB pins (UART0 up to 1.1.1) | DTR=0, RTS=0 |

`examples/common/testkit/testkit_port.h` opens the port. For ESP-IDF
`sdkconfig.defaults` and `sdkconfig.defaults.<chip>` select it, for Arduino the
define `ARDUINO_USB_CDC_ON_BOOT`. Existing generated sdkconfig files retain old
choices, so delete them once. The native IDF defaults disable power management
and tickless idle; the application does not enter sleep. Do not enable
light/deep sleep during a connected USB qualification run.

- The console never waits for the port. If the host takes nothing, output is
  dropped and marked: people see `[E] output lost`, a program sees a gap in the
  numbers of the records.
- A program sends requests with a number and a checksum and gets records with
  both. An SDK that accepts bytes is no proof that the terminal received them:
  on 2026-12-05, 64 bytes accepted by the S3 driver never reached the host (see
  [validation results](validation.md#soaks-at-400-khz)).
- Input that may have a gap is dropped as a whole with one message. The USB
  drivers do not tell a loss, so less than one free packet counts as one.
- A line that is not finished within 30 s is dropped, and so is one that began
  before the host went away. ESP-IDF's `usb_serial_jtag_is_connected()` can
  report a false disconnect of one tick, so only 200 ms count. The S3 does not
  see that a program closed the port.

For a physical long-run qualification:

1. Use stable board power and a known data cable, record the USB topology and
   port, and close every other serial monitor. Record the host's suspend and USB
   power-saving settings; keep it awake for the planned run.
2. Run the hardware test without options, it only reads.
3. Run it with `--soak-seconds 86400`, then look at the soak in `result.json` and
   for lost lines in `raw.log`. Repeat on each intended framework/board, bus
   speed and hub/cable setup.
4. Separately pause host reads during a long read and confirm ordered continuation
   and bounded owner activity. Test disconnect/reconnect and control-line changes
   while observing power, resets and a bus trace. A disconnected runner must stop;
   resuming qualification requires a new operator-started campaign.
5. With an external backup and disposable scratch region, separately test a
   disconnect after physical programming starts. Check retained evidence and
   tWR, then inspect contents before explicitly choosing restoration. Do not
   interpret a surviving USB session as power-loss or endurance qualification.

The shared port was checked against the Arduino 3.3.11 and IDF sources,
including the [IDF USB driver contract](https://github.com/espressif/esp-idf/blob/v5.5.5/components/esp_driver_usb_serial_jtag/include/driver/usb_serial_jtag.h)
and [SDK console configuration](https://github.com/espressif/esp-idf/blob/v5.5.5/components/esp_system/Kconfig).

## Manual scheduler and fault procedures

Run these on the same disposable region with an external backup. Capture
terminal results and physical bus traces together; these deliberately failing
procedures are separate from the hardware test. That one covers all rows of the
table on a working bus except WP and the disconnect, but it captures no bus
traces.

| Procedure | Commands/actions | Required observation |
| --- | --- | --- |
| Admission and one-step scheduling | `job read 0 16`, `status`, `stats`, `job step 1`, `stats`, then `job go` | The job alone sends nothing, each step at most the given number of transfers. The end line has the number of the request that started the job. |
| Physical write wait after cancellation | `job write verify 0 11223344 confirm`, `job step 1`, then `job end cancel` and at once `status` and `read 0 4` | No later write. `status` shows `writing: yes`, the read waits for the end of the cycle. The end says `effect` as it was. |
| Owner timeout and deadline | `job end timeout` during a job; `job limit 1`, `job read 0 256`, wait, `job step 1`; then `job limit 0` | TIMEOUT with the counts of the transfer so far. Nothing is repeated. A callback that takes longer cannot be interrupted. |
| Timed fallback and chunk limits | `ackpoll off`, `limits 4 3`, `writecycle 10`, `init`, `test write 0 32 2 confirm`, then set the old values and `init` | `stats` shows no more probes; page and small transport limits hold. The wait is at least the write cycle. The test ends with `restored=yes`. |
| Hardware WP | `wp on` where wired, then `wverify` with other bytes than those in the memory | The write may be acknowledged; the end is VERIFY_MISMATCH and the old bytes remain. |
| Disconnect/partial transport fault | Disconnect or inject a failure during `job step`, `write` and `test write` in separate trials | The end keeps the counts and says `at` and `stored`; nothing is written again. A test that cannot put its bytes back says `cleanup`, and `restore confirm` does it later. |
| Equal update | `stats reset`, `uverify` with the bytes that are there, then `stats` | `writes=0` in the end line. Change one byte and only its page is written. |
| Pure current-address read | `read 0 4`, `current 1`; then `read 255 1` and `current 1` on the Zetta; `forget pointer`, `current 1` | A read without a pointer write; the exact Zetta wraps at the end of the array. After `forget`, `busreset` and raw transfers the driver refuses it. |
| Explicit interface recovery | `busreset confirm` on idle, recoverable and stuck buses | Up to nine clocks, START then STOP, bounded failure and one write cycle of waiting; inspect the physical lines. |

`writecycle` cannot shorten the wait of the layout. GPIO pins and bus frequency
are build defines; `settings` shows them. Repeat a campaign after each
intentional clock/adapter change.

## Bus clock, timeout and board notes

The bus clock is a build-time setting, `EEPROM24CXX_I2C_FREQUENCY_HZ` (default
100 kHz). Arduino-ESP32 Wire limits requests to 1 MHz. The ZD24C02B supports
1 MHz from 2.5 V and 400 kHz from 1.7 V. On a shared bus, every attached device
must also be rated for the chosen clock. For example, the TMP112A on the bench
board is rated to 400 kHz without high-speed mode entry. To build a clock
variant without editing files, use a separate build directory and a source-only
define:

```powershell
$env:PLATFORMIO_BUILD_DIR = "$PWD\build-freq-1m"
$env:PLATFORMIO_BUILD_SRC_FLAGS = "-DEEPROM24CXX_I2C_FREQUENCY_HZ=1000000"
.\scripts\pio.cmd run -e esp32s3dev
```

The root PlatformIO project runs `scripts/generate_version.py` twice per
build. The `pre:` phase syncs `Version.h`, `idf_component.yml` and `Doxyfile`.
The `post:` phase adds build metadata to project sources. The native ESP-IDF
example's PlatformIO project handles both jobs in its `pre:` script. Repeat
builds can reuse the compiled framework while its flags and build directory
stay unchanged.

PlatformIO projects with different platform pins share one package folder, so
building another project can replace the Arduino core package. When the
installed core package has no `idf_component.yml`, pioarduino's component
manager rewrites this repository's root `idf_component.yml` with sorted keys
and leaves `idf_component.yml.orig`. If that happens, compare both files with
the tracked version and preserve any local edits while undoing the rewrite.
Check the result with `python scripts/generate_version.py check` before
removing the redundant copy.

Both examples pass `timeout` to ESP-IDF's I2C driver, which counts in whole
RTOS ticks and rounds down. A raw value could therefore expire early. On the
2026-12-04 bench at 1 MHz, `timeout 1` failed 13 of 30 selftests on the Arduino
build (1 kHz tick). In the native IDF example (100 Hz tick), any value below
10 ms became zero ticks.

The examples of that time rounded each timeout up, so no ESP-IDF wait was
shorter than requested. The shared bus in `examples/common/testkit` does the
same and also never waits less than the time of the frame. ESP-IDF applies the
timeout to every wait inside one call (bus lock, each chunk, completion), so a
whole call can run past it. The timeout must still cover the transaction itself; at 100 kHz a
32-byte chunk takes about 3.2 ms on the wire. On the 2026-12-05 bench, the
Arduino S3 build at 400 kHz passed `timeout` 1, 2, 3 and 5, and the native IDF
S3 build at 100 kHz passed 1, 2, 3, 5 and 10: each value 30 of 30 selftests, a
read stress and a verified fill. The fix has not been retried at 1 MHz.

Error lines of the Arduino core, such as `[E][esp32-hal-i2c-ng.c:372]`, go
through the ROM to USB and would stand inside the lines of the console. The
examples compile them out with `CORE_DEBUG_LEVEL=0`, and the shared port
switches the log lines of ESP-IDF off after the start. Early SDK lines and the
output of a crash still reach the console port.

A read from an absent address fails as I2C_ERROR, not I2C_NACK_ADDR, on both S3
examples: ESP-IDF 5.5.5's `i2c_master_transmit_receive`, which Arduino-ESP32
3.3.11 also uses, returns `ESP_ERR_INVALID_STATE` for a NACK as for a timeout.
Detail is the raw error: 259 from ESP-IDF 5.5, the code of Wire on Arduino.
`probe`, `scan` and `init` can prove the NACK.

If a board stays silent after flashing, reset it with the port open and read the
ROM banner. `boot:0x0 (DOWNLOAD(USB/UART0))` after
`rst:0x15 (USB_UART_CHIP_RESET)` means the USB reset started the ROM download
mode. Normally that happens only when the host asserts DTR. On the bench board
it happened on every USB reset, and the cause was not isolated: it may be the
board's GPIO0 circuit or the host's control-line handling. Starting the
firmware with `--after watchdog_reset` worked on both sessions. That option is
listed from esptool 4.9.0; PlatformIO's bundled 4.8.9 already has it. The Arduino
builds produce a single image for it:

```powershell
python -m esptool --chip esp32s3 --port COM5 --after watchdog_reset write_flash 0x0 .pio/build/esp32s3dev/firmware.factory.bin
```

`idf.py build` prints the command for its three images, replace the
`--after hard_reset` in it. Set `PYTHONIOENCODING=utf-8` if the output of esptool
5 goes into a file on Windows: on 2026-12-07 it stopped at its progress bar after
it had erased the region, and the board then started with
`invalid header: 0xffffffff`.

## Bench coverage

1. Confirm ZD24C02B-MAGMT marking/package, A0/A1/A2 straps, WP state and supply.
   Check pin assignments against the archived exact Zetta datasheet. Use correct
   pull-ups and board-specific SDA/SCL configuration.
2. Build and flash the selected Arduino or native IDF example. Capture
   `version`, `help`, `settings`, `scan` and `status`. Confirm startup leaves
   contents unchanged against an independent programmer dump.
3. Read the full 256-byte device and validate pointer/repeated-START/STOP behavior
   with a logic analyzer. Probe all strapped addresses on separate test setups.
4. On an explicitly disposable region, program known data starting near an 8-byte
   page boundary and verify neighboring bytes are unchanged. Capture STOP,
   programming interval and optional ACK-poll NACK/ACK transitions.
5. Assert WP and repeat a verified write using data different from existing
   contents. Confirm a mismatch is reported even if the bus write acknowledges.
6. On each other fitted family layout, test pointer 0xFF/0x100, page boundaries,
   last valid byte and (where present) 0xFFFF/0x10000 bank transitions. Never use
   destructive alias tests to auto-detect an unknown chip containing useful data.
7. Inject disconnects and transfer failures. Check partial accepted/verified
   counts, retained results, no automatic replay, and bounded recovery. Cancel
   immediately after a page write and confirm the programming barrier remains.
8. Use a second bus peripheral to verify that EEPROM programming waits release
   the shared bus. Test actual adapter locking and timeout behavior in the target
   application. Record firmware, board, chip, voltage, pull-ups and bus speed.
9. Seed the pointer with an addressed read, then use `current` and inspect a pure
   SLA+R transaction without a pointer write. Test the exact Zetta last-byte read
   wrap and page-write pointer behavior separately from generic profiles.
10. On a disposable region, run `test write`, `test page` (on a part that has the
    page), `put` and `get`. Compare dumps and CRC of before and after
    independently, then cancel a test, disconnect the memory during one and use
    `restore confirm`. Keep an external backup: the bytes that a test saves in
    RAM do not survive a reset or power loss.
11. Issue an equal `update` and confirm zero physical writes using `stats` or
    a logic analyzer. Change one bounded chunk and verify only that chunk programs.
    Repeat with WP high using `uverify` and observe separate comparison/readback
    evidence rather than interpreting an ACK as successful storage.
12. Where the optional WP GPIO is wired, confirm startup asserts it before output
    enable and `wp off`/`wp on` control the physical pin. Measure at least 1.2 us WP
    setup/hold at <=400 kHz (0.6 us at 1 MHz); the examples request 5 us settling
    on both sides of each GPIO change. Exercise `busreset` on idle, recoverable
    and stuck buses. Capture up to nine recovery clocks, SDA high with SCL high,
    START and the final STOP. Verify bounded failure, pointer invalidation and
    the post-STOP wait before subsequent I2C access on both frameworks.
13. On a memory that you can lose, first choice a ZD24C32A, run `state` of the
    [permanent lock example](../examples/permanent_lock/README.md). It must say
    `locked=no`, `page_open=3` and `memory_open=3`: then a repeated START after a
    data byte begins no write cycle, or the next transfer would have failed.
    Then lock the page with `tools/run_24cxx_permanent.py`.

The table summarizes the December 4–5, 2026 serial sessions on the ESP32-S3
bench board and the operator's December 8 identification notes. The runner and
the bench tool of release 1.1.1 made these results, it has the words of that time.

| Item | Covered | Still open |
| --- | --- | --- |
| 1 | Supply: 3.3 V confirmed by the operator, matching the board schematic. Straps per the schematic (base 0x54), consistent with the ACK. Top marking read by the operator as `ZD24C02` / `01GE60` (2026-12-08); it omits the `B-MAGMT` suffix. WP tied low through R23 (0 Ω) per the schematic | Measured WP level (only inferred from successful writes), pull-ups |
| 2 | Both examples built, flashed and run; the runner campaign, with `help` and `discover`, on the Arduino example | ESP32-S2; an independent programmer dump |
| 3 | Full 256-byte reads, both examples | Logic-analyzer captures; other address straps |
| 4 | Page-crossing verified writes with neighbour checks, both examples | Captures of STOP, programming interval and ACK polling |
| 5 | — | All |
| 6 | — | All: no other family was fitted |
| 7 | Absent-address NACK leading to OFFLINE; cancel and owner timeout after page writes with no further programming, both examples | Disconnects, injected transfer faults, a capture of the programming barrier |
| 8 | — | All |
| 9 | Current read after a seed and the Zetta last-byte wrap, both examples; page-write pointer, Arduino | Capture of a pure SLA+R; generic profiles |
| 10 | All five suites, both examples; interrupted programming then `restore confirm`, both examples; interrupted restoration, Arduino | Interrupted restoration on the native example |
| 11 | Equal update with zero writes and a one-chunk change, WP low, both examples | WP high: needs R23 removed so R22 (10 kΩ) pulls WP high; deferred |
| 12 | `iface_reset` on an idle bus, both examples | WP GPIO; recoverable and stuck buses; recovery captures |
| 13 | — | All: the ZD24C02B has no Identification Page |

Long-run checks: mixed write/read soaks of 1 h at 1 MHz and 8 h and 8 h 51 min
at 400 kHz, and the runner's 24-hour read-only soak at 100 kHz (2026-12-08), ran
on the Arduino example only. The native example, other bus clocks, and the USB
pause, disconnect and control-line trials in the
[long-run procedure](hardware-validation.md#usb-and-console-settings) have not been run.

Any power-loss, long-term retention or endurance qualification requires its own
controlled test and evidence; a successful readback is not that qualification.
