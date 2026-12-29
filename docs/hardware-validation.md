# Hardware validation

Use this guide to plan a serial qualification run or a manual fault test.
The [validation results](validation.md#summary) cover a single ESP32-S3 board
with a ZD24C02B-MAGMT. Bench tests on December 4–5, 2026 exercised both
examples. On December 7–8 the Arduino example also completed a 24-hour
read-only soak. All observations came from the serial console.
The [bench checklist](hardware-validation.md#bench-coverage) identifies the electrical, WP,
power-loss and other trials that still need separate hardware evidence.

| Tool | Use |
| --- | --- |
| `tools/hil_runner.py` | Qualification campaign: read-only by default, with an optional rejection matrix and scratch suites, then an optional timed read-only soak |
| `tools/hil_bench.py` | Longer bench runs: benchmark, fault procedures, mixed write/read soak and timeout sweep |
| `tools/hil_flash.py` | Writes one image with esptool |

Each tool needs an explicit port for live use and never guesses one. Live runs need
`pyserial` in the host Python environment; flashing needs esptool. Close other
serial monitors first.

## Serial qualification runner

`tools/hil_runner.py` runs the shared Arduino/native-IDF CLI with bounded serial
deadlines and records a transcript, machine-readable `report.json` and readable
`report.md` in a new output directory. It requires an explicit model and strapped
address and checks these against the active firmware configuration; it never
identifies an unknown chip by writing. Review the procedure without opening a
port:

```powershell
python tools/hil_runner.py --dry-run --model zetta --address 0x50 --out build-hil
```

For a live run, flash the appropriate example separately, confirm the
configured model/pins, and leave the CLI idle with `job auto 1` and
`deadline 0`. The runner has no bind option and the examples start at 0x50: on
a board strapped elsewhere, first stage the target with `end`, `model <name>`,
`addr <base>` and `begin` in a terminal, or run a `tools/hil_bench.py` mode with
`--bind`, after every reset. Substitute the actual port and board metadata:

```powershell
python tools/hil_runner.py --port COM5 --model zetta --address 0x50 --out build-hil --board ESP32-S3 --chip ZD24C02B-MAGMT --voltage 3.3 --bus-hz 100000 --firmware YOUR_FLASHED_COMMIT
```

The default campaign reads the full array, saves `array-before.bin`, compares
firmware CRC/selftest results against those independently captured bytes, and
exercises discovery, presence, current-address access, read stress and watch.
It finishes with another independent full-array comparison, including in the
read-only campaign, and records heap/console telemetry where available.
It does not program EEPROM or change WP, reset the bus, upload firmware or
deliberately pulse DTR/RTS for a reset. Control-line states are set before opening
the port: DTR defaults to zero (`--dtr 1` for Arduino S2), RTS stays zero. Drivers
or USB-UART hardware may still glitch these lines during open; check the board.
Current reads are skipped only when the adapter explicitly reports that capability
unavailable. `--board`, `--chip`, `--voltage` and `--firmware` are operator
records; `--bus-hz` is compared with the configured frequency that `bus`
reports, not measured. Separate optional requirements compare the actual
`version` response before device tests:

```powershell
python tools/hil_runner.py --port COM5 --model zetta --address 0x50 --out build-hil --include-guards --expect-version 1.1.1 --expect-target esp32s3 --expect-framework Arduino-ESP32 --require-run
```

Use the version/framework/target emitted by the intended build (`Arduino-ESP32`
or `native-esp-idf`). `--expect-commit` accepts 7..40 hex digits and compares
their common prefix with the reported SHA; it cannot prove digits absent from an
abbreviated firmware SHA. `--expect-clean` requires a reported clean source tree.
Unknown identity never satisfies an explicit requirement. Builds without
injected Git metadata, such as the native IDF example built with `idf.py`,
report unknown and cannot satisfy those Git requirements. These checks compare firmware
declarations; they do not independently inspect flash contents or certify
physical part markings.

`--include-guards` adds 30 invalid read-only commands covering parser, argument
count and range boundaries. Each must report the expected rejection; settings,
health and physical transfer counters must remain exactly unchanged across the
matrix. No programming or configuration command is included. Help and size/page
diagnostics are also checked for their required content and selected geometry.

Programming requires a separate explicit opt-in and a scratch window of
1..256 bytes inside the configured array. Choose disposable contents, make WP
writable explicitly, and retain an independent programmer dump. This example
crosses several Zetta eight-byte page boundaries:

```powershell
python tools/hil_runner.py --port COM5 --model zetta --address 0x50 --out build-hil --allow-write --scratch-address 7 --scratch-length 64 --scratch-rounds 3
```

Before the first write, the runner verifies the scratch preimage against the
full-array capture and flushes `scratch-preimage.bin` and its metadata to disk.
It rechecks that saved byte image before every programming procedure.
It runs `rw_suite`, `xfer_demo`, `stress_mix`, `randbench` and `typed_demo`,
requiring every named check, expected operation count, correlated completion,
coherent accepted/completed/verified counts, write-commit and stage evidence,
and verified restoration. Duplicate evidence fields are rejected.

The runner checks one `changed-update` followed by one `unchanged-update` in
`rw_suite` and in each round of `stress_mix`. Each update must cover the full
scratch window. Its write, comparison, verification and named check must
follow the transfer in sequence within the same command session. A changed
update can skip matching chunks. An unchanged update must compare, skip and
verify every byte with zero bytes accepted for writing. Contradictory evidence
fails the step and stops the campaign. See the
[offline reproduction and fix](audit-review-2026-12-29.md).

Typed testing requires at least 28 authorized bytes;
smaller windows explicitly report it as skipped. Each suite is followed by an
independent scratch comparison; a final full-array comparison detects changes
outside the selected window. The default random/mixed repetition count is
three; increase `--scratch-rounds` deliberately because every write consumes
endurance. `--long-timeout` (default 180 s) bounds each complete asynchronous
host command and must suit the fitted geometry, serial speed and chosen
repetition counts. With `--include-guards`, a whole-array window gives the
81-step campaign recorded on 2026-12-04.

Any failure stops the campaign without retry or automatic restoration.
If the host cannot establish a complete response because of a missing
completion, reset or serial failure, the outcome is `INCONCLUSIVE`.
A complete response with missing or contradictory evidence, or an explicit
firmware failure, produces `FAIL`. `PASS`
means the recorded serial procedure met its checks. It does not establish
electrical timing, retention, endurance or power-cut behavior. Dry runs are
`NOT_RUN`, and reports retain skipped/not-run procedures. Exit codes are zero
for PASS/NOT_RUN, one for FAIL and two for INCONCLUSIVE. `--require-run` returns
two for NOT_RUN as well, so automation cannot mistake a dry run for execution.

Reports use schema version 2 and record effective options, exact argument vector,
Python/OS/pyserial versions, host checkout commit/tree, runner/helper SHA-256
hashes, observed firmware identity, and start/finish times. Host provenance is
separate from firmware identity. Results are atomically checkpointed before and
after each finite command; capture failure prevents the next command. JSON is
authoritative if its Markdown summary is stale. Accept a completed qualification
only when `outcome` is `PASS` **and** `finalized` is true, with the requested scope
and any soak duration satisfied. An interrupted process can leave an earlier
phase's PASS checkpoint with `finalized: false`. Skipped scratch tests and separate
physical WP, electrical, power-cut/retention and USB/stuck-bus trials remain
explicitly SKIPPED/NOT_RUN; a serial PASS does not turn them into hardware evidence.

After an interrupted scratch procedure, inspect `job`, `scratch`, `health` and
the affected bytes before explicitly choosing `restore confirm`. Retained RAM
backup is lost on reset; the saved external preimage remains available for
operator-directed recovery. Never send further commands while another tool
owns the serial port or the previous line may be only partly transmitted.

## Timed read-only soak

After a successful finite campaign, `--soak-hours` (or `--soak-seconds`) starts
a timed read-only phase. Maximum duration is seven days; `--soak-interval`
sets the positive pause between cycles, default one second. Preview first:

```powershell
python tools/hil_runner.py --dry-run --model zetta --address 0x50 --out build-hil --soak-hours 24
python tools/hil_runner.py --port COM5 --model zetta --address 0x50 --out build-hil --soak-hours 24 --board ESP32-S3 --firmware YOUR_FLASHED_COMMIT
```

Each cycle compares a rotating up-to-256-byte read with `array-before.bin`,
checks a whole-array CRC against that same preimage, and samples idle job state,
health, heap, physical transfer counters and console. Newly tracked bus failures,
unexpected physical writes, content mismatch, console loss or counter regression
stop the run. The saved baseline's SHA-256 must still match the finite campaign
before the soak starts. Optional heap/console data are skipped
only on an explicit `UNSUPPORTED` reply; disappearing supported telemetry fails.
Heap samples record initial, lowest and last free space plus minimum-free and
largest-block values; they do not automatically classify every allocation as a
leak. Optional `--min-free-heap BYTES` and `--max-heap-drop BYTES` enforce a minimum
current free heap and maximum drop from the first preflight sample, during both
finite and soak phases. Choose limits for the application. Requesting either
limit makes unavailable heap telemetry a
failure. Minimum-ever-free remains separate evidence. A stall counter is recorded
separately from actual dropped bytes.

The soak phase never writes, even if the preceding finite campaign was authorized
with `--allow-write`. There is one in-flight command, no automatic reconnect,
reset, replay or post-failure cleanup. A cycle admitted before the duration ends
finishes under the per-command deadlines; actual elapsed time and overrun are
reported. Choose `--long-timeout` for the fitted capacity and serial throughput.

`report.json` contains fixed-size aggregates (cycles, bytes, latency for each of
the seven command families, the slowest command, heap, console and failure
evidence). It records requested duration, elapsed time and `duration_met`, and is
atomically checkpointed at startup, after a cycle when 30 seconds have elapsed
since the last checkpoint, and on exit. A killed process may leave
`RUNNING` or an unfinalized checkpoint; neither is a completed pass. Finite steps
and soak checkpoints print progress unless `--quiet` is selected.
`soak-events.jsonl` and `soak-transcript.txt` each
retain current and previous 8 MiB segments, bounding soak logs to 32 MiB total.
Rotation deliberately discards older detailed records; the finite campaign,
preimages and aggregate report remain separate. Disk/capture/close errors make
the run inconclusive unless a failure was already established, in which case
`FAIL` is preserved. A 24-hour run passed on the Arduino S3 example at 100 kHz
on 2026-12-08 (see [validation results](validation.md#runners-24-hour-read-only-soak-2026-12-07-to-2026-12-08)).
The 8-hour bench soaks used the separate, programming `hil_bench.py soak` mode.

## USB and console settings

| Example | Runtime console | Host control lines | Settings |
| --- | --- | --- | --- |
| Arduino S3 | Direct IDF USB Serial/JTAG driver, native USB connector | DTR=0, RTS=0 | USB mode 1, automatic CDC-on-boot disabled; 1024-byte RX/TX driver buffers; ROM and core log output on UART0 (GPIO43), see the [board notes](hardware-validation.md#bus-clock-timeout-and-board-notes) |
| Arduino S2 | Explicitly initialized TinyUSB CDC, native USB connector | DTR=1, RTS=0 (`--dtr 1`) | USB mode 0, CDC-on-boot disabled; 1024-byte RX, zero TX wait, runtime USB reboot triggers disabled |
| Native IDF S3 | Direct USB Serial/JTAG driver, native USB connector | DTR=0, RTS=0 | 1024-byte RX/TX driver buffers; primary and secondary SDK consoles disabled |
| Native IDF S2 | UART0 via a USB-UART adapter, not the native USB connector | DTR=0, RTS=0 | 115200 8N1, no flow control; GPIO43 TX / GPIO44 RX by default, 1024-byte RX, direct FIFO TX |

Override native S2 pins through `EEPROM24CXX_SERIAL_TX` and
`EEPROM24CXX_SERIAL_RX` in `BoardConfig.h`/build defines. The native IDF defaults
disable power management and tickless idle; the application does not enter sleep.
Do not enable light/deep sleep during a connected USB qualification run. Existing
generated sdkconfig files retain old choices: regenerate those generated files
or set both SDK console channels to NONE. Build guards reject competing console
owners. Arduino S2 no longer treats a 1200-baud/control-line sequence as a reboot
request; subsequent flashing may require the board's manual BOOT/RESET sequence.

The shared output ring retains ordered data when the host pauses and records
queue pressure. At an 8 KiB reserve threshold it pauses command intake and
automatic bus scheduling, while tWR and whole-job deadlines still advance.
Zero-wait driver calls keep output backpressure out of the EEPROM owner loop;
`write-timeouts` counts episodes with at least one second without output progress.
An SDK accepting bytes is not proof that the terminal received them: on
2026-12-05, 64 bytes accepted by the S3 driver never reached the host (see
[validation results](validation.md#soaks-at-400-khz)). Native S2 UART cannot
detect whether the USB-UART host is present. S3 connection telemetry observes
USB host activity, not whether a terminal has the port open. ESP-IDF's
`usb_serial_jtag_is_connected()` can report a one-tick false disconnect after
hours of uptime, so the S3 examples report `connected=0` only after it stays
false for 250 ms (`examples/common/HostPresence.h`).

TinyUSB and UART expose receive overflow events, which invalidate queued input
before accepting another line. Native UART also treats a full event queue as
possible loss and rechecks errors before submitting a line. S3's public USB driver exposes no RX overflow
counter; `rx-loss-observable=no` reports that limitation explicitly. Zero reported
overflow on that backend cannot establish zero RX loss. Send one bounded command
at a time and wait for correlated completion; do not flood or paste batches of
programming commands. The runner follows this rule.

For a physical long-run qualification:

1. Use stable board power and a known data cable, record the USB topology and
   port, and close every other serial monitor. Record the host's suspend and USB
   power-saving settings; keep it awake for the planned run. The runner does not
   modify OS power policy.
2. Run a finite read-only campaign and inspect `console`, `heap`, `detect` and
   `help tests`. Confirm the expected backend, geometry, bank ACKs and no loss.
3. Run a 24-hour read-only soak, then inspect baseline integrity, heap trend,
   latency, loss counters, resets, completed cycles and actual duration. Repeat
   on each intended framework/board, bus speed and hub/cable setup.
4. Separately pause host reads during a long read and confirm ordered continuation
   and bounded owner activity. Test disconnect/reconnect and control-line changes
   while observing power, resets and a bus trace. A disconnected runner must stop;
   resuming qualification requires a new operator-started campaign.
5. With an external backup and disposable scratch region, separately test a
   disconnect after physical programming starts. Check retained evidence and
   tWR, then inspect contents before explicitly choosing restoration. Do not
   interpret a surviving USB session as power-loss or endurance qualification.

The transport choices were checked against the installed Arduino 3.3.11 and IDF
sources, including the [IDF USB driver contract](https://github.com/espressif/esp-idf/blob/v5.3.2/components/esp_driver_usb_serial_jtag/include/driver/usb_serial_jtag.h)
and [SDK console configuration](https://github.com/espressif/esp-idf/blob/v5.3.2/components/esp_system/Kconfig).

## Manual scheduler and fault procedures

Run these on the same disposable region with an external backup. Capture
terminal results and physical bus traces together; these deliberately failing
procedures are separate from the runner's successful campaign.
`tools/hil_bench.py procedures` automates the scheduler and recovery checks
on a working bus. The `bench` mode also exercises the Zetta pointer wrap
when the entire chip is authorized for programming. WP, disconnects, injected
faults and recovery from stuck lines require separate trials. Neither mode
captures bus traces.

| Procedure | Commands/actions | Required observation |
| --- | --- | --- |
| Admission and one-step scheduling | `job auto 0`, `xfer_reset`, `read 0 16`, `job step 0`, `xfer_assert 0`, `job step 1`, `job`, then `job auto 1` | Admission/zero-budget step issue no transaction; each positive step issues at most one. The final session ID matches admission. |
| Physical write wait after cancellation | Start a confirmed scratch suite with automatic polling off; step through the backup and first program transaction, then `job cancel` | No later programming is scheduled. Scratch backup remains; pending tWR still blocks new bus work until settled. Then explicitly `restore confirm` and resume polling. |
| Owner timeout and full-command deadline | `deadline 1`, `job auto 0`, admit a read, allow time to pass; later restore `deadline 0`/`job auto 1`. Also exercise `job timeout` during a scratch program | CLI reports TIMED_OUT, with separate physical transfer evidence. No implicit replay/restoration; retain backup after possible writes. A callback exceeding the deadline cannot be interrupted. |
| Timed fallback and chunk limits | While idle: `end`, `ackpoll 0`, `limits 4 3`, `writecycle 10`, `begin`; run a confirmed scratch suite | No address-only ACK polling; page and small transport boundaries remain respected. Wait is at least the configured tWR. Restore intended limits/preset/ACK selection while ended. |
| Hardware WP | Assert `wp 1` where wired, read a scratch byte, then `wverify` a different value | Acknowledgement may succeed; readback reports VERIFY_MISMATCH and old contents remain. Reconcile actual bytes before making WP writable. Restore any changed bytes from external backup. |
| Disconnect/partial transport fault | Disconnect/inject failure during a stepped read, page write and restoration in separate trials | Terminal failure preserves accepted/completed/verified counts and primary/restore status; no automatic write retry. Restore only after connection and observed state are understood. |
| Equal update | Read a page, `xfer_reset`, issue `uverify` with exactly those bytes, then `xfer_stats` | Compared/skipped counts cover the range; physical write attempts are zero. Change one chunk and confirm only it programs. |
| Pure current-address read | Addressed read to seed the pointer, then `current 1`; separately read the last Zetta byte then `current 1` | Pure SLA+R with no pointer prefix; exact Zetta array wrap, invalidation after `iface_reset`, and generic bank restrictions match the configured profile. `recover` is only a presence check; with an address-only probe it keeps a known pointer. |
| Explicit interface recovery | `iface_reset` on idle, recoverable and stuck buses | Up to nine clocks, START then STOP, bounded failure and post-STOP settling; inspect the physical lines. |

`limits` can never exceed the original adapter capacities, and `writecycle`
cannot shorten the geometry's required wait. GPIO pins and bus frequency are
application configuration; `bus` reports them without reconfiguring the shared
controller. Repeat a campaign after each intentional clock/adapter change.

## Bench tools

`tools/hil_bench.py` runs longer bench checks with the runner's serial framing
and evidence checks. It has four modes:

| Mode | What it does |
| --- | --- |
| `bench` | Scans, full reads, selftests, supported current reads and read stress. A write window adds verified fills, `wverify` (which can cross pages), equal and one-byte-change `uverify`, and scratch suites followed by full reads. The Zetta pointer wrap requires the whole array and current-read support. `typed_demo` runs for windows of at least 28 bytes, at both ends if distinct. |
| `procedures` | The [manual procedures](hardware-validation.md#manual-scheduler-and-fault-procedures) without WP and disconnects: admission and stepping, cancel and owner timeout during programming, deadline, timed wait and chunk limits, equal update, command coverage, `stop`, `recover` and `iface_reset`. `--absent-address`, `--tight-timeout-ms` and `--alt-model` add the absent-target NACK/OFFLINE, tight-timeout and same-capacity profile procedures. |
| `soak` | A seeded random mix of fills, writes, updates, scratch suites, stress, selftests and partial reads for `--seconds` or `--hours`. A full read follows every programming step. Scan, health and counters are checked every `--scan-interval` seconds (default 300). |
| `timeouts` | For each `--timeouts` value (default 1,2,3,5), rebinds with that transaction timeout and runs selftests and a read stress, counting failures and framework core logs such as `[E][esp32-hal-i2c-ng.c:372]`. With a write window it also runs a verified fill. Then restores the original timeout. |

Every mode needs `--port`, `--model`, `--address` and `--out`; nothing is
guessed. The CLI must already be bound to that model and address, or `--bind`
stages them and runs `begin` first. `--expect-acks` gives the exact full-scan
ACK set; without it, every scan must match the first. `--bus-hz` checks the
configured `bus` frequency.

Programming uses the runner's opt-in: `--allow-write` with `--scratch-address`
and `--scratch-length` (1..256 bytes). Without it, `bench`, `procedures` and
`timeouts` skip their programming steps, the tool refuses any programming
command before sending it, and the final `xfer_stats` must show no physical
write. `soak` always needs the opt-in. Every mode saves the whole array as
`array-before.bin` right after its preflight checks, before any programming.
After a completed run that sent programming commands, the tool uses
`uverify` if its expected window contents differ from the original. It then
reads and compares the entire array with the saved image. Read-only runs
finish by checking idle state, health, counters and available telemetry.

A failed check normally stops the run without retry or automatic restoration.
The timeout sweep records selftest and stress failures and continues collecting
measurements, but the final outcome is still `FAIL`. A failed verified fill
stops the sweep immediately. An interrupted procedure can leave automatic
polling disabled, a deadline, changed limits, timeout, address or model, or
a retained backup. Inspect `job`, `deadline`, `settings` and `scratch` before
continuing.

These commands follow the 2026-12-05 runs on the bench board, a ZD24C02B
strapped at 0x54 on a bus shared with devices at 0x2A, 0x3C, 0x4B, 0x50 and
0x51, without the operator labels and with the default 100 kHz build in
`--bus-hz` (the Arduino runs used a 400 kHz build). Use your own port, address,
clock and ACK set. The examples start at the driver default 0x50, so `--bind`
is needed once after each reset:

```powershell
python tools/hil_bench.py bench --port COM5 --model zetta --address 0x54 --bind --expect-acks 0x2A,0x3C,0x4B,0x50,0x51,0x54 --bus-hz 100000 --out build-hil
python tools/hil_bench.py bench --port COM5 --model zetta --address 0x54 --expect-acks 0x2A,0x3C,0x4B,0x50,0x51,0x54 --bus-hz 100000 --out build-hil --allow-write --scratch-address 0 --scratch-length 256 --scratch-rounds 10
python tools/hil_bench.py procedures --port COM5 --model zetta --address 0x54 --expect-acks 0x2A,0x3C,0x4B,0x50,0x51,0x54 --bus-hz 100000 --out build-hil --allow-write --scratch-address 0 --scratch-length 256 --absent-address 0x55 --alt-model 24c02 --tight-timeout-ms 1
python tools/hil_bench.py timeouts --port COM5 --model zetta --address 0x54 --expect-acks 0x2A,0x3C,0x4B,0x50,0x51,0x54 --bus-hz 100000 --out build-hil --allow-write --scratch-address 0 --scratch-length 256 --timeouts 1,2,3,5,10
python tools/hil_bench.py soak --port COM5 --model zetta --address 0x54 --expect-acks 0x2A,0x3C,0x4B,0x50,0x51,0x54 --bus-hz 100000 --out build-hil --allow-write --scratch-address 0 --scratch-length 256 --hours 8
```

Each run creates a new `bench-<mode>-<time>-<id>` directory under `--out` with
`report.json` (checks, metrics, failure, host provenance), `transcript.txt` and
`array-before.bin`; `soak` keeps rotating `soak-transcript.txt` and
`soak-events.jsonl` instead of a transcript. There is no Markdown report or dry
run. Exit codes match the runner: 0 PASS, 1 FAIL, 2 INCONCLUSIVE. The results are
serial evidence only; they do not measure bus timing, WP, retention or
endurance.

`tools/hil_flash.py` writes one image with esptool `write_flash` at `--offset`
(default 0x0) on an explicit port, and returns esptool's exit status, or 2 if
esptool cannot be started. It runs `python -m esptool` with the current
interpreter or the one given by `--python`; `--esptool` names an esptool script
(run with that interpreter) or executable instead. `--after` defaults to
esptool's `hard_reset`; use `watchdog_reset` only for a board that a USB reset
leaves in download mode (see the [board notes](hardware-validation.md#bus-clock-timeout-and-board-notes)).
esptool runs with `PYTHONIOENCODING=utf-8`: on 2026-12-07, esptool 5.3.0 (as
installed by a newer PlatformIO platform) crashed on its Unicode progress bar
when its output was piped on Windows. It had already erased the region, so the
board then boot-looped with `invalid header: 0xffffffff` until it was flashed
again.
`--dry-run` prints the command. With PlatformIO's bundled esptool:

```powershell
python tools/hil_flash.py --port COM5 --chip esp32s3 --after watchdog_reset --python $env:USERPROFILE\.platformio\penv\Scripts\python.exe --esptool $env:USERPROFILE\.platformio\packages\tool-esptoolpy\esptool.py .pio\build\esp32s3dev\firmware.factory.bin
```

The Arduino builds produce that single `firmware.factory.bin`. A native IDF
build produces separate bootloader, partition-table and application images;
write those with the esptool command that `idf.py build` prints. On such a
board, replace its `--after hard_reset` with `--after watchdog_reset`, as on
2026-12-05.

The offline tests (`python -m unittest discover -s tools -p "test_*.py"`) cover
argument checks, the programming guard and the parsers. With
`EEPROM24CXX_CLI_HOST` set to a built `eeprom24cxx_cli_host`, they also run
each mode against the host CLI and its modeled EEPROM; CTest sets it, so CI
runs these flows. That is not hardware evidence.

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

The examples now round each timeout up with `rtosTimeoutMs()` in
`examples/common/RtosTimeout.h`, so no ESP-IDF wait is shorter than requested.
Each wait can last up to two ticks longer: 51 ms for the default 50 ms at
1 kHz, and 60 ms at 100 Hz. ESP-IDF applies the timeout to every wait inside
one call (bus lock, each chunk, completion), so a whole call could already run
past it. The timeout must still cover the transaction itself; at 100 kHz a
32-byte chunk takes about 3.2 ms on the wire. On the 2026-12-05 bench, the
Arduino S3 build at 400 kHz passed `timeout` 1, 2, 3 and 5, and the native IDF
S3 build at 100 kHz passed 1, 2, 3, 5 and 10: each value 30 of 30 selftests, a
read stress and a verified fill. The fix has not been retried at 1 MHz.

The ESP32-S3 Arduino example now sends ROM printf output to UART0 (GPIO43)
only, so Arduino core logs no longer interleave with CLI output on the USB
Serial/JTAG console. It installs the ROM console as print channel 1, removes
channel 2 and clears the S3 ROM `g_usb_print` flag, which ESP-IDF sets during
startup and which makes the ROM copy its output to USB. Removing the channels
alone was not enough: on the 2026-12-05 bench the absent-address test still
printed `[E][esp32-hal-i2c-ng.c:372]` lines on USB until the flag was cleared,
and none after. The same routing applies to early SDK logs and task-watchdog and
brownout messages: use a USB-serial adapter on GPIO43 to see them. Panic output
still reaches USB. SDK `ESP_LOG` output still uses the SDK console and could
still appear on USB; Arduino already silences `i2c.master`.

A read from an absent address fails as I2C_ERROR, not I2C_NACK_ADDR, on both S3
examples: ESP-IDF 5.5.5's `i2c_master_transmit_receive`, which Arduino-ESP32
3.3.11 also uses, returns `ESP_ERR_INVALID_STATE` for a NACK as for a timeout.
The native example reports it as detail 259. Probes and `begin` keep the NACK
classification.

If a board stays silent after flashing, reset it with the port open and read the
ROM banner. `boot:0x0 (DOWNLOAD(USB/UART0))` after
`rst:0x15 (USB_UART_CHIP_RESET)` means the USB reset started the ROM download
mode. Normally that happens only when the host asserts DTR. On the bench board
it happened on every USB reset, and the cause was not isolated: it may be the
board's GPIO0 circuit or the host's control-line handling. Starting the
firmware with `--after watchdog_reset` worked on both sessions. That option is
listed from esptool 4.9.0; PlatformIO's bundled 4.8.9 already has it. Use
`tools/hil_flash.py --after watchdog_reset` as shown under
[bench tools](hardware-validation.md#bench-tools), or esptool directly:

```powershell
python -m esptool --chip esp32s3 --port COM5 --after watchdog_reset write_flash 0x0 .pio/build/esp32s3dev/firmware.factory.bin
```

## Bench coverage

1. Confirm ZD24C02B-MAGMT marking/package, A0/A1/A2 straps, WP state and supply.
   Check pin assignments against the archived exact Zetta datasheet. Use correct
   pull-ups and board-specific SDA/SCL configuration.
2. Build and flash the selected Arduino or native IDF CLI. Capture version,
   help, model, settings, discover and health. Confirm startup leaves contents
   unchanged against an independent programmer dump.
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
10. On a disposable scratch region, run `rw_suite`, `xfer_demo`, `stress_mix`,
    `randbench` and `typed_demo` using their documented `confirm` forms. Compare
    pre/post dumps and CRC independently, inspect separate primary/restoration
    results, then interrupt programming/restoration and exercise `restore confirm`.
    Keep an external backup: the CLI's RAM backup does not survive reset/power loss.
11. Issue an equal `update` and confirm zero physical writes using `xfer_stats` or
    a logic analyzer. Change one bounded chunk and verify only that chunk programs.
    Repeat with WP high using `uverify` and observe separate comparison/readback
    evidence rather than interpreting an ACK as successful storage.
12. Where the optional WP GPIO is wired, confirm startup asserts it before output
    enable and `wp 0`/`wp 1` control the physical pin. Measure at least 1.2 us WP
    setup/hold at <=400 kHz (0.6 us at 1 MHz); the examples request 5 us settling
    on both sides of each GPIO change. Exercise `iface_reset` on idle, recoverable
    and stuck buses. Capture up to nine recovery clocks, SDA high with SCL high,
    START and the final STOP. Verify bounded failure, pointer invalidation and
    the post-STOP wait before subsequent I2C access on both frameworks.

The table summarizes the December 4–5, 2026 serial sessions on the ESP32-S3
bench board and the operator's December 8 identification notes.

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

Long-run checks: mixed write/read soaks of 1 h at 1 MHz and 8 h and 8 h 51 min
at 400 kHz, and the runner's 24-hour read-only soak at 100 kHz (2026-12-08), ran
on the Arduino example only. The native example, other bus clocks, and the USB
pause, disconnect and control-line trials in the
[long-run procedure](hardware-validation.md#usb-and-console-settings) have not been run.

Any power-loss, long-term retention or endurance qualification requires its own
controlled test and evidence; a successful readback is not that qualification.
