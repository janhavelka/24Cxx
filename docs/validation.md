# Validation results

Sections are newest first. Each dated section records what was run on that
date; later sections can close the items it left open.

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
| Mixed write/read soaks, Arduino | 1 h at 1 MHz; 8 h and 8 h 51 min back to back at 400 kHz with no failure. An earlier 7 h 8 min run stopped when 64 bytes of console output were lost on the USB link, with no EEPROM fault | 2026-12-04, 2026-12-05 |
| Runner's 24-hour read-only soak, Arduino | 24 h at 100 kHz, 52 367 cycles, every read and CRC equal to the saved image, no failed driver transfer, flat heap, no dropped console bytes. A first attempt stopped after 2 h 38 min on a false USB disconnect reading, fixed in the examples before the rerun | 2026-12-07 to 2026-12-08 |
| Host tests and firmware builds | Strict C++17 host tests, PlatformIO native tests, Python tool tests; Arduino-ESP32 3.3.11 and native ESP-IDF 5.5.5 builds for S2 and S3 | 2026-09-26 to 2026-10-11 audits |

Still open on hardware: WP behaviour and the optional WP GPIO; bus captures,
SCL rate, electrical timing and margins; ESP32-S2; other address straps and
EEPROM families; recoverable and stuck-bus recovery; USB disconnect and
injected transfer faults; shared-bus release during programming waits; host
pause and USB disconnect trials; power-cut, retention and endurance
qualification; an independent programmer dump. See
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
write timeout, so its output did not stall for a second; the delay was on the
host side. The detailed event logs for that cycle had already rotated out.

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
| Native IDF firmware | `examples/esp_idf/basic` at commit 8301361, built with `idf.py` from ESP-IDF 5.5.5 for ESP32-S3, default 100 kHz. Native builds report their commit as `unknown`; the commit is the host checkout's |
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

The missing text (` address=... verified=0 c`) is exactly 64 bytes, one USB
full-speed packet. The firmware's console counters showed `tx-dropped=0`, and
the ESP-IDF USB Serial/JTAG driver accepts each write whole, so the bytes were
lost after the driver took them: between its buffer and the S3's USB FIFO, on
the bus or in the Windows serial driver. It was not narrowed further and did
not recur in runs 2 and 3. Run 1 overlapped PlatformIO builds of sibling
repositories on the same host. The rest of that command, a `randbench` of 381
checks, reported SUCCESS with no failures. Run 1 did not restore the array
after the failure, by design; it was restored afterwards with `uverify` and
read back equal.

With the 2026-12-04 soak, these runs issued about 3.8 million page writes,
about 119 000 per 8-byte page on average (random placement, so some pages
received more), roughly 12% of the rated 1 000 000-cycle endurance. This bench
chip is not a fresh part for endurance purposes.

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
writes with 31 or 32 busy-poll NACKs in total, so the programming time stayed
well below the 5 ms preset.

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
placement, so some pages received more), roughly 0.5% of the rated
1 000 000-cycle endurance.

### Observed limits

- **Very short transaction timeouts fail.** On the Arduino build (1 kHz RTOS
  tick) at 1 MHz, `timeout 1` failed 13 of 30 selftests:
  `i2c_master_transmit_receive` returned `ESP_ERR_INVALID_STATE`, the CLI
  reported I2C_ERROR and health became DEGRADED. 2, 3 and 5 ms each passed
  30 of 30 selftests and 1000 stress rounds.
  - ESP-IDF converts the timeout to whole RTOS ticks, so it must cover the
    longest transaction plus one tick. At 100 kHz a 32-byte chunk alone takes
    about 3.2 ms.
  - The native IDF example runs a 100 Hz tick, where anything below 10 ms rounds
    to zero ticks. It was not tested on hardware. (After the rounding fix, the
    2026-12-05 bench passed 1, 2, 3, 5 and 10 ms on it at 100 kHz.)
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
  The build script appends build-time metadata defines to the global build
  environment.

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

## Python HIL re-audit: 2026-10-11

The [Python sibling review](library-comparison.md#python-hil-re-audit-2026-10-11)
added firmware requirements, host provenance, readable reports, rejection checks,
heap limits and stronger transfer evidence. This pass changes host tooling and
its test discovery; embedded source and public APIs are unchanged.

- All 91 offline Python tests pass. New cases cover identity mismatches, unknown
  metadata, duplicate fields hiding failures, inconsistent write effects/stages,
  guard state changes, per-step checkpoints, report I/O failure, tampered backup
  and baseline files, heap limits, unexpected writes, bounded progress/timing,
  Markdown escaping and `--require-run` exit behavior.
- The actual modeled C++ CLI passes 18 targeted transcript checks, a complete
  70-command read-only campaign, an 81-command scratch campaign, and two soak
  cycles. Both full campaigns include all 30 read-only rejection cases and
  before/after state/counter comparisons. Scratch coverage exercises all nine
  transfer kinds and independent array restoration checks.
- Strict GCC 15.1.0 C++17 CMake/Ninja: all nine CTest entries pass, including all
  Python helper tests and modeled CLI campaigns. Release/framework contracts
  and vendor reference integrity checks pass.
- Read-only and scratch-enabled 24-hour soak dry runs produce schema-v2
  NOT_RUN reports with JSON/Markdown, effective settings and host provenance.
  They open no serial port; `--require-run` makes NOT_RUN nonzero.
- An independent final code review checked failure preservation, backup ordering,
  identity/heap requirements, counter continuity and report finalization.

Artifacts are ignored under `build-cli-audit/`. No board was flashed, no port was
opened and no physical soak, retention, WP or FieldCore-node test was performed.
The [hardware guide](hardware-validation.md) records the remaining procedures.

## Detection, console and long-run re-audit: 2026-10-11

The follow-up [sibling comparison](library-comparison.md) covered indexed help,
bank-aware detection, stress coverage, Python soak runners and USB ownership.
The core API and driver implementation remain unchanged. New behavior lives in
the example CLI/adapters and repository host tooling.

- Strict GCC 15.1.0 C++17 CMake/Ninja: all nine CTest entries pass, including new
  detection and console suites. Detection tests cover all eight EEPROM addresses,
  the 112-address scan, explicit probe state preservation, bank maps, transport
  errors, cancellation and tWR. Console tests cover ring wrap, partial writes,
  bounded drain, stalls across clock rollover, response reserve, invalidated
  input, paired rotating stress, partial cancellation bytes and paused deadlines.
- Managed PlatformIO native: seven suites, 30 passing cases; the framework-free
  core target also builds.
- Python runner: 49 offline tests pass, including bounded soak aggregates,
  corruption/disconnect stop behavior, log rotation, explicit telemetry skips,
  bank coverage, session rollover, control-line arguments and failure preservation
  when logging or serial close fails.
- Actual C++ CLI transcripts pass 18 targeted checks, a complete 43-command
  scratch-enabled campaign and two read-only soak cycles, including checkpoint
  artifacts. A fake clock exercises over 900 soak cycles with a fixed-size report;
  this is an offline boundedness check, not a physical endurance or duration test.
- Full Arduino 3.3.11 and native IDF 5.5.5 firmware builds pass for S2 and S3.
  Native generated configurations were checked for disabled default consoles and
  power management. Runtime transport behavior still requires a connected board.
- Release/framework contracts and reference checksums pass. The exported package
  contains 43 validated files and its extracted standalone CMake library builds
  with strict warnings. Read-only and scratch-enabled 24-hour soak dry runs both
  produce `NOT_RUN` reports without opening a port.

The [hardware procedure](hardware-validation.md) supplies explicit console
selection/control lines and the 24-hour, host-backpressure, disconnect and
programming-interruption trials. No port was opened and no board was flashed.
S3 receive-loss observability remains limited by the public SDK; reporting zero
overflows is not a physical proof that every received byte was retained.

## CLI procedure audit: 2026-10-11

The [sixteen-library CLI comparison](library-comparison.md#cli-and-procedure-audit-2026-10-11)
led to deeper scratch procedures, correlated whole-command results, manual
owner controls, conservative runtime protocol settings and a serial runner.
The framework-neutral core API and implementation are unchanged by this pass.

Local checks after these changes:

- Strict GCC 15.1.0 C++17 CMake/Ninja build with conversion warnings treated as
  errors: all seven CTest entries pass (core, CLI, transport, helpers, scratch
  diagnostics, Python runner and real CLI transcripts).
- Managed PlatformIO native: all five suites discovered, all 28 cases pass.
  The separate framework-free core compile/link target passes.
- Runner: 36 offline tests cover complete byte evidence, CRC, all scratch
  checks/counts, partial replies/writes, early prompts, missing/mismatched/reused
  completion IDs, resets, foreign active work, strict arguments and durable
  backup ordering. No failure cleanup sends bytes to a possibly partial command
  or cancels another owner's job.
- The actual shared C++ CLI, connected to a host EEPROM fixture, passes 18
  targeted transcript checks plus a complete runner campaign. This exercises
  the runner's real plan and preimage files, and independently compares the full
  modeled array before/after all scratch procedures.
- New scratch fault injection corrupts a neighboring byte while the addressed
  write verifies successfully. Independent shadow comparison detects the
  corruption before restoration, retains the backup, and explicit restoration
  succeeds without erasing the original failure. Every owner tick is checked
  for at most one physical callback.
- Runtime-control regressions cover adapter capacity limits, unavailable probe
  callbacks/counters, timed fallback, paused deadline expiry, uint32_t clock
  rollover and physical callback success after the CLI deadline has elapsed.
- ESP32-S2 and S3: full Arduino 3.3.11 and native ESP-IDF 5.5.5 compile/link and
  binary generation pass. These are firmware builds, not physical trials.
- Release/framework contracts and all reference checksums pass. Package export
  validates 42 files, and the extracted standalone library builds with strict
  warnings. Read-only and write-enabled runner dry runs produce `NOT_RUN`
  artifacts without opening a serial port.

Build logs, package checks and dry-run artifacts are ignored under
`build-cli-audit/`. The runner is repository tooling, not part of the embedded
package. Python 3.10+ is required for host tests; only live serial campaigns
require `pyserial`. The [bench procedure](hardware-validation.md) distinguishes
successful serial evidence from electrical, WP, retention and power-cut tests.
No firmware was flashed and no real EEPROM or FieldCore hardware was exercised.

## Maintenance audit: 2026-10-11

The audit simplified private driver state, shared staged read transactions and
write-effect validation, blocking completion, CLI aliases and adapter diagnostics.
The public core API and snapshot fields remain unchanged. On the host x64 GCC
build, `sizeof(EEPROM24Cxx)` decreased from 816 to 704 bytes; this is a host ABI
measurement, not an ESP32 RAM measurement.

A new regression reproduced `BlockingMemory::waitUntilReady()` returning success
after an application wait overshot the caller's deadline. The corrected helper
returns TIMEOUT while allowing an elapsed physical barrier to retire, preserving
the prior transfer result and issuing no I2C. Tests also cover active/retained
foreign requests and stalled clocks. The CLI scan fixture now
preserves timeout classification and checks that scans do not alter driver health.

Checks run after the cleanup:

- Strict GCC 15.1.0 C++17 CMake/Ninja build: all four CTest suites passed.
- Managed PlatformIO native tests: all 27 cases passed; the framework-free
  compile/link target also passed.
- ESP32-S2 and S3: full Arduino 3.3.11 and native ESP-IDF 5.5.5 builds passed.
- Release/framework contracts, generated-version checks and reference checksums
  passed. The version script also passed standalone import/bump smoke checks.
- Exported package: 42 files validated, including the shared transport diagnostics
  header; the extracted CMake library compiled with strict warnings.
- Independent review checked read staging, callback budgets, timing, passive
  health, write-effect normalization and retained physical barriers.

Build artifacts and PlatformIO logs are ignored under `build-maintenance/`.
The old syntax-only IDF checker was removed because full native builds now cover
that path. GitHub Actions supplies the Linux sanitizer and IDF version matrix
for each pushed revision. No board was flashed; no electrical, WP, power-cut or
FieldCore firmware integration result is claimed. The FieldCore adapter contract
is documented in [integration](integration.md#fieldcore-node-integration).

## Previous validation: 2026-09-26

Validated on 2026-09-26 after the [sibling-library audit](audit-2026-09-26.md)
and fixes. No board was flashed and no physical EEPROM/WP result is claimed.

### Host and package checks

- GCC 15.1.0, C++17, CMake/Ninja: core and shared CLI compile with
  `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror`.
- CTest: all four executables pass (core, shared CLI, transport and field helpers).
  CTest has since grown to nine entries; see the 2026-10-11 sections.
  The core has 24 regression groups; the CLI suite exercises command processing
  against an EEPROM model, transport tests exercise the firmware helpers, and
  field helpers exercise typed storage, CRC, update and bounded blocking waits.
- Managed PlatformIO `test -e native`: all four suites are discovered and pass,
  reporting 27 test cases (24 core groups, CLI, transport and helpers). The
  earlier PlatformIO configuration explicitly ignored `cli` while CTest ran it.
  All suites now use `test_*` directories.
- Managed PlatformIO `run -e native_core_no_arduino`: strict compile/link passes
  with no Arduino, Wire or ESP-IDF include paths or dependencies.
- `python tools/check_contracts.py`: release metadata and framework boundaries pass.
- `python tools/check_reference_archive.py`: 15 document artifacts (14 PDFs and
  the catalogue), 28 source/license artifacts and 66 archive checksums pass.
- PlatformIO package export: 41 files, expected public/core/example files
  present, vendor source/PDFs and generated build artifacts excluded.
  `tools/check_package_contents.py` validates the actual archive and documents
  eight intentionally repository-only reference links. The freshly extracted
  package builds as a standalone CMake C++17 library with strict warnings;
  a separate consumer links and executes the public blocking helper API.

The subsequent GitHub native run on commit `864cd84` exposed test-model integer
portability errors under Linux GCC 13.3.0: shifting uint8_t values promoted them
to signed int, while unsigned-long masks/minimums depended on Windows' narrower
long type. Bank calculations now use explicit uint32_t operands throughout.
After the fix, all four strict local CTest suites and all 27 PlatformIO native
cases pass again, as do contract/reference checks. The two changed fixtures also
pass local syntax checks with the workflow's warning and sanitizer flags.
The [subsequent GitHub run](https://github.com/janhavelka/24Cxx/actions/runs/36258748517)
passed all jobs, including Linux ASan/UBSan tests. The second datasheet/structure
review changes are validated locally as listed here; that older CI run does not
validate the new unpushed GPIO, CLI or source-layout changes.

The core model emulates page wrapping, bank-local reads, write-cycle NACKs and
write protection. Regressions cover every preset, page and bank boundaries,
invalid geometry/ranges, fixed-buffer limits, exact completion counts, partial
reads/writes, ambiguous effects, no replay, readback mismatch, retained results,
cancellation/end barriers, ACK faults, callback budgets, clockless operation,
post-callback deadlines and uint32_t rollover. Health tests distinguish expected
busy polling and logical/content failures from physical transport failures.
Added coverage includes unknown transport codes falsely claiming no write,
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
bank selection and cancellation. New checks cover full-range hex/ASCII views,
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
The second review added setup/reconfiguration regressions for active operations,
retained backups, physical/reset barriers, invalid replacement and stale input,
plus preservation of independent primary/restore terminal evidence after reads.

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

### Firmware builds

The repository wrapper uses the existing VS Code-managed PlatformIO Core. The
platform is pinned to pioarduino Espressif32 55.03.311. Both examples use a 4 MB
flash layout; generated SDK configurations confirm that choice for S2 and S3.

| Framework | Local version | ESP32-S3 | ESP32-S2 |
| --- | --- | --- | --- |
| Arduino-ESP32 | 3.3.11 | Compile/link and binary generation passed | Compile/link and binary generation passed |
| Native ESP-IDF | 5.5.5 | Compile/link, bootloader and binary generation passed | Compile/link, bootloader and binary generation passed |

Commands:

```powershell
.\scripts\pio.cmd run -e esp32s3dev -e esp32s2dev
.\scripts\pio.cmd run --project-dir examples/esp_idf/basic -e esp32s3 -e esp32s2
```

These are full native ESP-IDF component/application builds, not an Arduino
compatibility build or syntax-only check. The separate `idf.py` front end was
not run locally (`idf.py` with ESP-IDF 5.5.5 later built the native firmware
for the 2026-12-05 bench).
The successful GitHub run linked above passed native IDF 5.3.2,
5.5.1 and 6.0.1 on both targets, both Arduino builds, native sanitizer tests and
package validation. After the second review's edits, local S2/S3 Arduino 3.3.11
and native IDF 5.5.5 builds pass again. The new revision's complete Linux/SDK
matrix still requires CI after pushing; sanitizers were not run on Windows.

The Arduino platform emits a host Windows long-path-support warning, and the
tooling prints a console-codepage metrics notice; all four builds complete.
Build logs and the package smoke workspace are local ignored files under
`build-audit/`. Physical electrical/timing/WP validation remains the
[bench procedure](hardware-validation.md), not a result established by mocks.

Additional reproducible checks:

```powershell
cmake -S . -B build-audit -G Ninja -DEEPROM24CXX_BUILD_TESTS=ON '-DCMAKE_CXX_FLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror'
cmake --build build-audit --parallel
ctest --test-dir build-audit --output-on-failure
.\scripts\pio.cmd test -e native
.\scripts\pio.cmd run -e native_core_no_arduino
python tools/check_contracts.py
python tools/check_reference_archive.py
.\scripts\pio.cmd pkg pack --output build-audit/EEPROM24Cxx.tar.gz
python tools/check_package_contents.py build-audit/EEPROM24Cxx.tar.gz
```
