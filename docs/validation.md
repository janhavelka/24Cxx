# Validation results

The [summary](validation.md#summary) lists what was observed on the bench. The dated
records identify the builds used in those sessions. See [software verification](validation.md#software-verification)
for the scope of the automated tests and builds.

## Summary

Physical results come from one board: the Likal_coils ESP32-S3 head board with
one ZD24C02B-MAGMT at 0x54, on an I2C bus shared with five other devices. They
are serial evidence from the example CLI only. Nothing was captured or measured
on the bus, and WP was neither driven nor measured.

| Area | Result | Sessions |
| --- | --- | --- |
| Arduino example, ESP32-S3 | Qualification campaign with rejection matrix and whole-array scratch suites: 81 of 81 steps at 100 kHz, 400 kHz, 800 kHz and 1 MHz; a 27-check benchmark at each clock. Procedures at 1 MHz (65 of 68 checks: two script errors and the `timeout 1` limit) and at 400 kHz (70 of 70) | 2026-12-04, 2026-12-05 |
| Native ESP-IDF example, ESP32-S3 | Bench (48 of 48), procedures (70 of 70) and timeout sweep at 100 kHz | 2026-12-05 |
| Scheduler and fault procedures | Stepping, cancel and owner timeout during programming, interrupted restoration (Arduino), deadlines, timed write wait and chunk limits, absent target, `stop`, `recover`, `iface_reset` on an idle bus | 2026-12-04, 2026-12-05 |
| Zetta pointer behaviour | Current-address read and last-byte wrap (both examples), page-write pointer (Arduino) | 2026-12-04, 2026-12-05 |
| Timeout rounding fix | Timeouts from 1 ms pass on both examples, at 400 kHz (Arduino) and 100 kHz (native) | 2026-12-05 |
| Mixed write/read soaks, Arduino | 1 h at 1 MHz; 8 h and 8 h 51 min back to back at 400 kHz with no failure. An earlier 7 h 8 min run stopped when 64 bytes were missing from a console response. No EEPROM fault was observed | 2026-12-04, 2026-12-05 |
| Runner's 24-hour read-only soak, Arduino | 24 h at 100 kHz, 52 367 cycles, every read and CRC equal to the saved image, no failed driver transfer, flat heap, no dropped console bytes. A first attempt stopped after 2 h 38 min on a false USB disconnect reading, fixed in the examples before the rerun | 2026-12-07 to 2026-12-08 |

Hardware work still open includes WP behaviour and the optional WP GPIO, bus
captures, SCL rate, electrical timing and margins, ESP32-S2, other straps and
EEPROM families, recovery from bus faults, injected transfer failures,
shared-bus release during programming waits, host pauses, USB disconnects,
power-cut, retention and endurance qualification, and an independent
programmer dump. See
[bench coverage](hardware-validation.md#bench-coverage). WP high needs board
rework: the schematic ties WP low through R23 (0 Ω), and removing R23 lets R22
(10 kΩ) pull it high. That rework and the extra bench setups are deferred.

On 2026-12-08 the operator read the chip's top marking as `ZD24C02` over
`01GE60`. The marking does not show the ordering code's `B-MAGMT` suffix, so
the exact variant still rests on the schematic and BOM.

The 2026-12-04 and 2026-12-05 firmware reported library version 1.0.0. Release
1.1.0 (commit 170f988) differs from the soak firmware commit 4a333ff only in
version metadata and documentation. The 24-hour soak ran on 5824747; release
1.1.1 differs from it only in version metadata and documentation.

## Runner's 24-hour read-only soak: 2026-12-07 to 2026-12-08

Same board, chip and bus as the earlier sessions. Firmware: `esp32s3dev`,
Arduino-ESP32 3.3.11, default 100 kHz build. Each attempt was preceded by a
read-only `hil_bench.py bench --bind` (31 of 31 PASS, programming skipped)
and then ran `tools/hil_runner.py --soak-hours 24 --include-guards` with the
firmware identity checks (version 1.1.0, commit, `esp32s3`, Arduino-ESP32,
clean build). Both finite campaigns passed 70 of 70 steps. During the soak
each cycle compares a rotating read and a whole-array CRC with
`array-before.bin` and samples job state, health, heap, transfer counters and
console; it never writes. Evidence is serial only.

| Measure | Attempt 1 (cf641e5) | Attempt 2 (5824747) |
| --- | ---: | ---: |
| Outcome | FAIL (false disconnect reading, see below) | PASS, `duration_met` |
| Duration | 9 470 s (2 h 38 min) of 24 h | 86 400 s, 0.11 s overrun |
| Cycles | 5 740 | 52 367 |
| CLI commands | 40 187 | 366 569 |
| Bytes read, plus the same again by CRC | 1 469 696 | 13 405 952 |
| Driver health at the end | READY, 96 108 ok, 0 failed | READY, 842 124 ok, 0 failed |
| Physical writes | 0 | 0 |
| Console sent since boot | 20.0 MB, 0 dropped | 182.6 MB, 0 dropped, 0 write timeouts |
| Free heap (initial, lowest, last) | 2 428 644 each | 2 428 636 each |

All 323 failed bus transfers in both attempts are the finite campaign's probes of
empty addresses; the count did not change during either soak. The array's CRC
stayed 0xFEA8A821 throughout (baseline SHA-256 `3d6876a0...4584546`).

In attempt 2, reads took 109 to 282 ms (mean 129 ms) and CRCs 109 to 157 ms.
The slowest command was one `console` reply at 7.39 s, around 04:00 local time,
while Windows Update and Store installs ran on the host. The firmware counted no
write timeout. The detailed event logs for that cycle had already rotated
out, so the cause of the delay could not be established.

Attempt 1 found no EEPROM fault. It stopped because one `console` reply said
`connected=0` while the host was receiving that same reply. The examples took
the flag from ESP-IDF's `usb_serial_jtag_is_connected()`. Its tick hook starts
with a three-tick tolerance for ticks without a USB start-of-frame. It refills
the tolerance only after reporting a disconnect, never while connected (the same
code in ESP-IDF 5.4.4, 5.5.5, 6.0.1 and 6.1). After a few late or back-to-back
tick hooks, any one such tick reads as a disconnect for about one tick. Commit
5824747 added `examples/common/HostPresence.h`: the S3 examples report
`connected=0` only after the flag stays false for 250 ms and sample it on every
loop pass. The runner's check is unchanged. Attempt 2 read `connected=1` in all
52 367 samples. That is consistent with the fix but does not prove a blip
occurred and was bridged; the filter keeps no count.

## Physical bench validation: 2026-12-05

Second session on the 2026-12-04 board and chip (same supply, bus and six ACKs),
now with both examples. Each step except the manual checks below was a
`tools/hil_bench.py` run with a `report.json` under the ignored `build-hil/`
folder. Evidence is serial only; nothing was captured on the bus.

| Item | Recorded value |
| --- | --- |
| Arduino firmware | `esp32s3dev`, Arduino-ESP32 3.3.11, 400 kHz build. Commit 0994280 for `bench` and `procedures`; 0994280 plus the `g_usb_print` change (committed as 8301361) for the timeout sweep and manual checks; 4a333ff for a read-only `bench` rerun and the soaks |
| Native IDF firmware | `examples/esp_idf/basic` at commit 8301361, built with `idf.py` from ESP-IDF 5.5.5 for ESP32-S3, default 100 kHz. This `idf.py` build reported its commit as `unknown`. The revision comes from the host checkout. |
| Scratch window | the whole array (0..255); each completed run restored and compared it with `array-before.bin` |

### Bench, procedures and timeouts

| Run | Arduino, 400 kHz | Native IDF, 100 kHz |
| --- | --- | --- |
| `bench`, read-only | 31 of 31 PASS, programming skipped; the same on 4a333ff before the soaks | not run |
| `bench` with writes | 48 of 48 PASS | 48 of 48 PASS |
| `procedures` | 70 of 70 PASS | 70 of 70 PASS |
| `timeouts` | 1, 2, 3 and 5 ms: each 30 of 30 selftests, a 1000-round read stress and a verified 256-byte fill; health READY; 0 core logs on USB | 1, 2, 3, 5 and 10 ms: the same |

| Measure | Arduino, 400 kHz | Native IDF, 100 kHz |
| --- | ---: | ---: |
| 256-byte read | 17 ms | 36 ms |
| Selftest | 15–16 ms | 33 ms |
| 256-byte `fillverify` | 112 ms, 32 busy polls | 672 ms, 0 busy polls |
| 2000 stress rounds | 7 998 ms | 39 992 ms |
| `rw_suite` primary | 613 ms | 3 592 ms |

The Arduino figures match the 2026-12-04 run at 400 kHz. The native example
runs a 100 Hz RTOS tick and issues one transaction per tick, so its times are
tick-bound: a stress round takes two ticks, and the first ready poll after a
page write comes after the 5 ms write cycle has ended, hence no busy polls.

The timeout sweep confirms the rounding fix on both builds; it ran at 400 kHz
and 100 kHz, not the 1 MHz where `timeout 1` failed on 2026-12-04.

In `procedures`, reads from the absent address 0x55 failed as I2C_ERROR on both
builds, while `begin` there reported I2C_NACK_ADDR. The native build passed
ESP-IDF 5.5.5's code through as detail 259 (`ESP_ERR_INVALID_STATE`), the code
the Arduino core logs for the same read, so this limit is not specific to the
Arduino core. On the 0994280 Arduino firmware the same procedure printed four
`[E][esp32-hal-i2c-ng.c:372]` core logs on the USB console. After the
`g_usb_print` change, a repeat of the absent-address reads printed none, and
neither did any later run.

### Interrupted restoration and page-write pointer

An ad-hoc script on the Arduino build covered two items the tools do not. It ran
twice; its results are under `build-hil/` with the other runs.

- **Interrupted restoration** (both runs): with `job auto 0`, `rw_suite 0x40 64
  confirm` was stepped until its restoration had issued a page write, then
  cancelled. The suite ended CANCELLED, the backup stayed retained with
  restore-required, no programming followed, other writes were refused with
  BUSY, and `restore confirm` returned the original bytes. The whole array then
  matched the pre-test read.
- **Page-write pointer** (second run; the first used uniform data, which cannot
  show the position): with a distinct pattern in 0x00..0x3F, each `write` was
  followed by `current 2`. The bytes read back show where the chip's pointer
  was:
  - 3 bytes at 0x10: the read continued at 0x13, the byte after the last one
    written;
  - 3 bytes at 0x1D, ending on the page's last byte: it continued at 0x18, the
    start of the same page, not 0x20;
  - 8 bytes at 0x22, which the driver splits at 0x28: it continued at 0x2A,
    after the second page write. The script had expected 0x22 and recorded a
    failure; 0x2A is the datasheet behaviour applied to the second write.

  The driver's tracked pointer matched the chip in all three cases.

### Soaks at 400 kHz

The `soak` mode runs a seeded random mix of fills, writes, updates, scratch
suites, stress, selftests and partial reads, with a full read after every
programming step and a scan, health and counter checkpoint every 300 s. Three
runs used the 4a333ff Arduino firmware with the whole array as the window:

| Measure | Run 1 | Run 2 | Run 3 (extension) |
| --- | ---: | ---: | ---: |
| Outcome | FAIL (console record, see below) | PASS | PASS |
| Duration | 25 702 s (7 h 8 min) of 8 h | 28 800 s (8 h) | 31 887 s (8 h 51 min) |
| Cycles | 51 393 | 57 526 | 63 946 |
| Bytes programmed by direct commands | 762 098 | 841 598 | 942 056 |
| Scratch-suite checks passed | 1 112 945 | 1 202 552 | 1 387 224 |
| Stress rounds | 2 382 920 | 2 741 451 | 2 960 645 |
| Bytes read in total | 87.5 MB | 100.3 MB | 108.7 MB |
| Physical transfers | 10 187 901 | 11 437 408 | 12 674 977 |
| Read / write / probe | 6 876 495 / 1 093 240 / 2 218 166 | 7 822 748 / 1 193 023 / 2 421 637 | 8 580 750 / 1 351 465 / 2 742 762 |
| Transport NACKs | not totalled | 1 213 925 = 1 203 749 busy polls + 10 176 empty scan addresses | 1 374 769 = 1 363 427 + 11 342 |
| Checkpoints, each with the same six ACKs and no new driver-tracked failures | 86 | 96 | 107 |

Run 1 stopped before its final counter check, so its transfers are counted
from its first to its last checkpoint. Runs 2 and 3 ran back to back and
together cover 16 h 51 min with no failure; each restored the array, compared
it with `array-before.bin`, and ended with the free heap it started with
(2 428 644 bytes). The console sent 1.42 GB from boot to the end of run 3 with
`tx-dropped=0`; the since-boot write-timeout counter stayed at 1, set before
the soaks.

Run 1 found no EEPROM fault. One CLI transfer record reached the host with
64 bytes missing from the middle of the line, and the tool rejects incomplete
evidence:

```text
Transfer: kind=READ state=SUCCEEDEDommit=NOT_APPLICABLE last-chunk-commit=NOT_APPLICABLE status=OK detail=0 request-id=2153426495
```

The missing text (` address=... verified=0 c`) was 64 bytes, the size of one
full-speed USB data packet. The firmware reported `tx-dropped=0`. The console
log alone cannot locate the loss along the path from the ESP32 USB driver to
the host. It did not recur in runs 2 and 3. Run 1 overlapped PlatformIO builds of sibling
repositories on the same host. The rest of that command, a `randbench` of 381
checks, reported SUCCESS with no failures. Run 1 did not restore the array
after the failure, by design; it was restored afterwards with `uverify` and
read back equal.

With the 2026-12-04 soak, these runs issued about 3.8 million page writes,
about 119 000 per 8-byte page on average (random placement, so some pages
received more), about 12% of the datasheet
figure for page-mode writes at 25 °C and 3.3 V ([reliability table, p. 14](reference/README.md)).
This average cannot establish wear on a particular page or remaining service life.

## Physical bench validation: 2026-12-04

First run of the shared CLI against a fitted ZD24C02B-MAGMT. Every result below
is serial evidence from the Arduino S3 example. No oscilloscope or logic analyzer
was attached, so bus timing, SCL rate and electrical margins are not measured.

| Item | Recorded value |
| --- | --- |
| Board | ESP32-S3 (QFN56, revision v0.2, 4 MB flash, 2 MB PSRAM) head board; native USB Serial/JTAG console |
| EEPROM | ZD24C02B-MAGMT per the board schematic (marking not inspected); A2 high, A1/A0 low, so base address 0x54. WP not measured; writes were accepted and verified, so it did not block them |
| Supply | 3.3 V, confirmed by the operator; the Likal_coils schematic feeds EEPROM VCC (and A2) from the switched +3V3_HEAD_SW rail. Not measured on the bench |
| Bus | SDA GPIO8, SCL GPIO9; pull-ups not inspected. Shared with five other devices that ACK at 0x2A, 0x3C, 0x4B (a TMP112A per the schematic), 0x50 and 0x51 |
| Firmware | `esp32s3dev` Arduino-ESP32 3.3.11 example from commit 139e76c: the default 100 kHz build, plus 400 kHz, 800 kHz and 1 MHz builds through `EEPROM24CXX_I2C_FREQUENCY_HZ` |

Identification: `discover` found ACKs at 0x50, 0x51 and 0x54. Only 0x54 matches
the EEPROM's straps. 0x51 returned changing BCD time registers (a real-time clock)
and 0x50 is a different device, so an ACK in 0x50..0x57 alone did not identify
the EEPROM. The blank array read 0xFF (CRC32 0xFEA8A821). After testing it was
refilled with 0xFF, and a verified fill plus a selftest CRC of 0xFEA8A821
confirmed that state.

### Clock sweep

At each clock, `tools/hil_runner.py --include-guards --allow-write` with the
whole array (0..255) as the scratch window passed 81 of 81 steps and finalized
(3 scratch rounds at 100 kHz, 10 at the other clocks). An additional host
benchmark (27 checks) also passed at every clock:

- three full-bus scans with the same six ACKs and no transport errors;
- 20 full reads, three selftests and 2000 paired-read stress rounds;
- a current-address read after a seed (the data there was uniform, so it did
  not prove the pointer position), and the exact 0xFF to 0x00 wrap with distinct
  end bytes;
- five full-array verified fills;
- a 32-byte verified write across five pages, with neighbouring bytes checked;
- an equal `uverify` (0 page writes) and a one-chunk change (1 page write);
- `rw_suite`, `xfer_demo`, `stress_mix`, `randbench` and `typed_demo`, each
  followed by an independent full read confirming restoration.

| Clock | 256-byte read | Selftest | 256-byte `fillverify` | 2000 stress rounds | `rw_suite` primary |
| --- | ---: | ---: | ---: | ---: | ---: |
| 100 kHz | 34 ms | 32 ms | 159 ms | 11 998 ms | 973 ms |
| 400 kHz | 17 ms | 16 ms | 112 ms | 7 998 ms | 614 ms |
| 800 kHz | 16 ms | 15 ms | 111 ms | 6 000 ms | 611 ms |
| 1 MHz | 11 ms | 12 ms | 105 ms | 5 999 ms | 555 ms |

Times are the firmware's `elapsed-ms` (1 ms resolution). They include the example
loop's one-transaction-per-tick scheduling, so they are not bus measurements. At
800 kHz, reads and fills timed close to 400 kHz while the stress run matched
1 MHz; the actual SCL rate was not measured. A full-array fill took 32 page
writes with 31 or 32 busy-poll NACKs in total. These aggregate counts do
not measure the programming time of individual pages.

### Procedures at 1 MHz

The [manual procedures](hardware-validation.md#manual-scheduler-and-fault-procedures)
were run on 64-byte and whole-array windows, with a host copy of the array
checked after each procedure. The procedure script recorded 68 checks. 65
passed; the other three are explained below: two were wrong expectations in the
script and one is a real limit.

- **Admission and stepping:** an admitted read issued no transfer, a zero-budget
  step issued none, and each positive step issued exactly one until completion.
  The final session ID matched admission and the read SUCCEEDED. The script
  looked for a different result word and recorded this as a failure.
- **Cancel during programming:** after the first page write of `rw_suite`,
  `job cancel` stopped further programming. The backup was retained, other
  writes were refused, and `restore confirm` returned the exact original array.
- **Deadlines:** `deadline 1` ended a read as TIMED_OUT. `job timeout` during
  scratch programming retained the backup, and restoration was verified.
- **Timed fallback and limits:** with `ackpoll 0`, `limits 4 3` and
  `writecycle 10`, a 64-byte verified fill used 24 writes of at most three data
  bytes and no probes. The total time was at least 24 × 10 ms; individual waits
  were not measured. `writecycle 3` was rejected.
- **Equal update:** an unverified `update` with identical bytes issued no write.
- **Command coverage:** `writebyte`, `write`, `fill`, `readbyte`, `text`,
  `strings`, `verify` (match and mismatch), `crc` and `watch` matched the host
  copy, and `page` reported the expected boundaries for 0x07 and 0xFF. `wp`
  reported UNSUPPORTED because no WP GPIO is configured.
- **Stop:** `stop` ended a 10 000-round stress after 205 rounds, with no later
  transfers.
- **Recovery:** `recover` (a presence check) left the pointer marked as known
  and the next `current` succeeded. The script expected invalidation and recorded
  a failure. The data around the pointer was uniform, so that read did not
  confirm the position. `iface_reset` on the idle bus invalidated the pointer;
  contents and all six bus devices were intact afterwards.
- **Absent target:** with `offline 3`, `begin` at 0x55 reported I2C_NACK_ADDR.
  The following reads failed as I2C_ERROR (see observed limits) and health
  reached OFFLINE. Rebinding 0x54 returned READY.
- **Transaction timeout:** `timeout 1` failed a selftest; see observed limits.
- **Generic profile:** model `24c02` at 0x54 produced the same selftest CRC and
  a correct page-crossing verified write.

### One-hour soak at 1 MHz

A seeded random mix of `fillverify`, `wverify`, `write`, `uverify`, scratch
suites, read stress, selftests and partial reads ran for 3601.6 s. After every
programming step, a full 256-byte read matched the host copy, and every selftest
CRC matched. Outcome: PASS.

| Measure | Value |
| --- | ---: |
| Cycles / commands | 8556 / 14 966 |
| Bytes programmed by direct commands | 125 841 |
| Scratch-suite checks passed | 177 242 |
| Stress rounds | 405 019 (12.96 MB) |
| Bytes read in total, including verification reads | 14.6 MB |
| Physical transfers (read / write / probe) | 1 755 508 (1 150 819 / 173 659 / 431 030) |
| Driver-tracked failures | 0 (state READY) |
| Transport NACKs | 255 275 = 254 003 busy polls + 1272 empty addresses in 12 scans |
| Bus scans | 12, each with the same six ACKs and no errors |
| Console | 0 dropped bytes; the since-boot write-timeout counter stayed at 1 (set before the soak). RX loss is not observable on the S3 backend |

The soak's 173 659 page writes average about 5400 per 8-byte page (random
placement, so some pages received more). The [combined estimate](validation.md#soaks-at-400-khz)
includes this run.

### Observed limits

- **Very short transaction timeouts fail.** On the Arduino build (1 kHz RTOS
  tick) at 1 MHz, `timeout 1` failed 13 of 30 selftests:
  `i2c_master_transmit_receive` returned `ESP_ERR_INVALID_STATE`, the CLI
  reported I2C_ERROR and health became DEGRADED. 2, 3 and 5 ms each passed
  30 of 30 selftests and 1000 stress rounds.
  - ESP-IDF converts the timeout to whole RTOS ticks, so it must cover the
    longest transaction plus one tick. At 100 kHz a 32-byte chunk alone takes
    about 3.2 ms.
  - With a 100 Hz tick, the original native IDF example rounded values below
    10 ms down to zero ticks. The first hardware test of that example on
    2026-12-05 used the rounding fix and passed at 1, 2, 3, 5 and 10 ms at 100 kHz.
  - The default 50 ms covers both builds.
- **Read NACKs surface as generic errors on Arduino.** For an absent address,
  Arduino-ESP32 3.3.11's read path returned `ESP_ERR_INVALID_STATE`, the same
  code as a timeout, so the CLI reported I2C_ERROR. Probes and `begin` kept
  I2C_NACK_ADDR. (On 2026-12-05 the native IDF example showed the same.)
- **Core logs on the S3 Arduino console.** Arduino core errors such as
  `[E][esp32-hal-i2c-ng.c:372] ...` appeared in the middle of CLI output on the
  USB Serial/JTAG console.
- **USB resets started the ROM download mode.** On this board and host, every
  USB Serial/JTAG chip reset printed
  `rst:0x15 (USB_UART_CHIP_RESET),boot:0x0 (DOWNLOAD(USB/UART0))`. This covered
  esptool, PlatformIO and direct RTS pulses with DTR deasserted. An RTC watchdog
  reset (`--after watchdog_reset`) started the firmware. The cause was not
  isolated: it may be the board's GPIO0 circuit or the host's control-line
  handling.
- **Shared-bus ratings.** The TMP112A at 0x4B is rated to 400 kHz unless the
  controller first sends the high-speed master code, which the examples do not.
  At 800 kHz and 1 MHz the bus therefore ran above its rating, and the scans
  addressed it. The 1 MHz result applies to the EEPROM only.
- **Full rebuilds.** An upload right after a completed build restarted a full
  Arduino framework compile; a full build took about 10 minutes on this host.
  At the time, the build script appended metadata defines to the global
  build environment.

Follow-up: the examples now round I2C timeouts up to whole RTOS ticks, and the
S3 Arduino example keeps core logs on UART0. The 2026-12-05 bench verified the
rounding on both S3 examples and the log routing on the Arduino one; see
[bus clock, timeout and board notes](hardware-validation.md#bus-clock-timeout-and-board-notes).
The build metadata defines now reach only project sources, so repeat builds
reuse the framework: on 2026-12-04 a framework rebuild took 152 s and the
following S3 build 39 s (as PlatformIO reported them), recompiling only the four
project files.

Not covered: WP behavior, interrupting a restoration, electrical timing and
margins, power-cut, retention, endurance qualification, USB disconnect,
stuck-bus recovery, ESP32-S2, the native ESP-IDF example on hardware and other
address straps. The 2026-12-05 session later covered interrupting a restoration
and the native ESP-IDF example on the S3.

The benchmark, procedure, timeout and soak drivers were ad-hoc host scripts
that issued only documented CLI commands; they became `tools/hil_bench.py` in
commit 0994280. The scripts, their logs and the runner reports are local ignored
artifacts under `build-hil/`; the soak kept aggregate results and events, not a
full transcript. Clock variants were built without editing files, with a
separate build directory and a source-only define, as shown in the
[board notes](hardware-validation.md#bus-clock-timeout-and-board-notes).

## Software verification

The [CI run for `5ce24f3`](https://github.com/janhavelka/24Cxx/actions/runs/52506555161)
passed all 11 jobs on 2026-12-29. It covered nine CTest entries on Linux
with AddressSanitizer and UndefinedBehaviorSanitizer, release and framework
checks, archive integrity, Doxygen, and a build of the extracted PlatformIO
package. Firmware builds covered Arduino and native ESP-IDF 5.3.2, 5.5.1 and
6.0.1 on both ESP32-S2 and ESP32-S3. This run applies to that commit only.

The ten C++ suites exercise the driver, CLI, transport, helpers, diagnostics,
detection, console, data-sheet values, Identification Page and shared driver
rules. CTest also runs Python test discovery and the CLI transcript test. It supplies the host CLI executable so the bench tests run
against the EEPROM model. See [build and test](../README.md#build-and-test)
to reproduce the local checks.

### Modeled campaigns

On 2026-12-29 the host tests at `5ce24f3` passed 136 Python cases and
18 CLI transcript checks. The guarded campaigns completed 70 read-only
steps and 81 scratch-enabled steps, including independent full-array
comparisons. The transcript test also ran two simulated soak cycles.
Separate bench tests cover read-only operation, whole-array restoration,
procedures, timeout sweeps and a short mixed soak.

The [scratch update regression](audit-review-2026-12-29.md#resolved-on-2026-12-29)
uses captured model output. A contradictory unchanged update fails the step
after a durable backup and stops the plan without sending another command.
These replays do not establish that a physical EEPROM was programmed.

### Regression coverage

The core model emulates page wrapping, bank-local reads, write-cycle NACKs and
write protection. Regressions cover every preset, page and bank boundaries,
invalid geometry/ranges, fixed-buffer limits, exact completion counts, partial
reads/writes, ambiguous effects, no replay, readback mismatch, retained results,
cancellation/end barriers, ACK faults, callback budgets, clockless operation,
post-callback deadlines and uint32_t rollover. Health tests distinguish expected
busy polling and logical/content failures from physical transport failures.
Tests also cover unknown transport codes falsely claiming no write,
retained write/readback statuses, bank-specific ACK polling, repeated teardown,
bus-silent diagnostic getters, explicit/automatic request IDs, stale owner
actions and owner-declared timeouts that preserve programming barriers.
Current-address tests cover pure-read opt-in, exact Zetta page/array pointer
wrap, conservative generic invalidation, transport faults, barriers and callback
budgets. Update tests cover all-equal skips, changed chunks, comparison failure,
WP mismatch, cancellation, retained evidence and deadlines.

CLI regressions cover startup without programming, ANSI colors/help columns,
read-only diagnostics/stress, strict decimal/hex parsing (including leading
zeros), malformed/overlong/control-character input, borrowed-buffer protection,
page-split programming, write protection, partial-write effect reporting,
bank selection and cancellation. Checks cover full-range hex/ASCII views,
escaped text, strings crossing buffers/banks, CRC32 reference vectors, partial
CRC suppression, stable range IDs, staged/active settings and direct-input
control characters. The full Arduino builds caught a HEX macro collision in
the view enum; it was fixed and a header regression was added. Expanded tests
cover tracked startup and failed presence, full-array selftest across banks,
current/update/watch, counters/assertions, WP/reset hooks and post-reset settling.
Scratch suites test distinct patterns and typed layouts, backup and restoration
failures, WP suppression, cancellation before backup/during programming/during
restoration, end/rebind retention, mutation gates, and scan blocking during a
cancelled write's remaining programming cycle.
Setup and reconfiguration tests cover active operations,
retained backups, physical/reset barriers, invalid replacement and stale input,
and preservation of independent primary/restore terminal evidence after reads.

Field-helper tests cover explicit endian/IEEE encodings, signed extrema, CRC
reference and split-update vectors, failed-output preservation, page-crossing
typed writes, range/single-chunk validation, current reads, skipped updates,
WP and ambiguous-write evidence, stalled clocks, logical deadlines including a
compound CRC deadline, foreign active-request preservation and explicit idle
barrier settling without replay.

The dedicated transport suite checks the same Wire/IDF helper implementations
used by firmware: readiness/argument validation, timeout restoration, deferred
repeated START, short/absent buffers, unsent-data cleanup, missing received bytes,
ambiguous NACK mapping and write-effect evidence. Pure reads check zero pointer
traffic and exact received counts. GPIO recovery tests cover bounded clock
pulses, the required START then STOP, SDA release on the ninth pulse/stuck low,
SCL timeout and timer rollover. WP tests check protected preload before output
enable, explicit setup/hold settling, level mismatch, failed GPIO setup and
unavailable control after failed initialization. These tests do not emulate
electrical bus timing or prove SDK/controller behavior on hardware.

Detection tests check the configured bank addresses, absent targets, transport
errors and cancellation. Console tests exercise bounded output, partial writes,
queue pressure, input loss and deadlines. These fixtures cannot establish USB
delivery, physical bus timing or electrical margins.

### Earlier software runs

The [September and October test records](https://github.com/janhavelka/24Cxx/blob/5ce24f3ac5364ea19aa1a05edc94cdcd23c27c5d/docs/validation.md#python-hil-re-audit-2026-10-11)
retain the intermediate suite counts, package inventories and build results
for those revisions. The [December review](audit-review-2026-12-29.md)
traces individual fixes to their original findings and tests.
