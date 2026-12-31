# Integration and ownership

The core is standard C++17 without platform headers, RTOS services, logging or
heap allocation. `Config` injects synchronous I2C callbacks and opaque contexts.
The application creates and owns the bus, pins, speed, WP pin, serialization,
timeouts and recovery policy. Driver instances and their physical devices must
have one serialized owner; methods are not ISR-safe or reentrant.

## Configuration

`bind()` copies `Config`. Callback contexts stay application-owned and must
remain valid until `end()` or a successful replacement `bind()`.

| Field | Default | Meaning and accepted range |
| --- | --- | --- |
| `i2cWrite` | `nullptr` | Required. Pointer byte(s), data, STOP |
| `i2cWriteRead` | `nullptr` | Required. Pointer write, repeated START, read, STOP; a pure read when TX is null/zero and current reads are enabled |
| `i2cProbe` | `nullptr` | Optional address-only SLA+W/ACK/STOP; enables ACK polling and is the presence check when set |
| `i2cUser` | `nullptr` | Context passed to the three I2C callbacks |
| `nowMs`, `timeUser` | `nullptr` | Optional wrapping millisecond clock and its context; required for nonzero logical deadlines and `BlockingMemory` |
| `i2cAddress` | `0x50` | Strapped base address, `0x50..0x57`, with the preset's bank bits clear |
| `i2cTimeoutMs` | 50 | Per-callback timeout passed to the callbacks, 1..1000 ms |
| `maxTxBytes` | 128 | Largest write transaction including pointer bytes; must exceed the pointer width |
| `maxRxBytes` | 128 | Largest read payload, at least 1 |
| `variant` | `ZETTA_ZD24C02B` | A [preset](integration.md#presets-and-custom-geometry), or `CUSTOM` |
| `customGeometry` | Zetta layout | Used only with `DeviceVariant::CUSTOM` |
| `writeCycleMs` | 0 | 0 uses the preset tWR; otherwise at least the preset tWR and at most 1000 ms |
| `offlineThreshold` | 0 | Consecutive tracked failures that report OFFLINE; 0 disables OFFLINE |
| `supportsCurrentAddressRead` | `false` | Opt in only if `i2cWriteRead` implements pure reads |
| `clockStepMs` | 1 | Step of the clock behind `nowMs`, `tick` and `poll`, 1..1000 ms. A clock made of 10 ms scheduler ticks needs 10 |

Whatever the limits, one write chunk carries at most 128 data bytes
(`cmd::MAX_WRITE_DATA_BYTES`) and one read chunk at most 128 bytes
(`cmd::MAX_READ_CHUNK`). An invalid configuration returns INVALID_CONFIG and
leaves any existing binding unchanged. `bind()` returns BUSY while a transfer or
an unconsumed result is pending, and while the clock shows that a physical write
cycle is still running.

## Transport

`i2cWrite` transfers pointer byte(s) followed by data and STOP. `i2cWriteRead`
performs pointer write, repeated START, data read and STOP. A two-byte pointer
is big-endian. Callbacks perform exactly one terminal transaction, do not hide
retries and do not retain stack-buffer pointers. Their timeout includes acquiring
the bus lock and completing the transaction. Release the lock before returning;
never hold it across an EEPROM programming wait.

If the platform counts timeouts in scheduler ticks and rounds down, as ESP-IDF's
`i2c_master` does with `pdMS_TO_TICKS`, a raw timeout can expire before the
requested time. A sub-tick value can even become zero ticks. Round it up so the
platform never gives up early; the ESP32 examples use `rtosTimeoutMs()` from
`examples/common/RtosTimeout.h`. Each rounded wait can last up to two ticks
longer than `Config::i2cTimeoutMs`. ESP-IDF also applies the timeout to every
wait inside one call (bus lock, each chunk, completion). An ESP32 callback is
therefore not strictly bounded by that value.

With `Config::nowMs`, the driver starts the programming wait at the time that it
reads after the write callback returns. Without a clock hook, it does not know
when the write ended: the time given to `poll` is older than the write, and a
task can be stopped for any time in between. The wait then starts with the next
time given to `poll()` or `tick()` that is later. Supply the hook, as the
examples do, for the shortest safe wait.

The [Identification Page](field-helpers.md#identification-page-unique-id-and-permanent-lock)
answers at `0x58..0x5F`: the base address plus 8. For these presets the callbacks
must accept that range too. The read of the lock state calls `i2cWriteRead` with
three TX bytes, two pointer bytes and one data byte. A locked page refuses the
data byte. Report this as NACK_DATA with two completed TX bytes and no RX byte, but
only if the controller proves it. With any other code or count the state stays
UNKNOWN and the call fails with that code. ACK probes always go to the base address.

Current-address access requires explicit `supportsCurrentAddressRead = true`.
Then `i2cWriteRead` must also accept a null TX pointer with zero TX length and
issue a pure read. Existing adapters can leave this capability disabled. The
core admits current reads only while its pointer is known; external bus access
or recovery must call `invalidateDeviceState()`.

`TransportResult` contains a typed transport code, numeric detail, TX/RX completion
counts and write-effect evidence. Successful callbacks must report exact counts.
Failure RX data is discarded. If the controller cannot prove whether a failed
write reached memory, report INDETERMINATE. A generic NACK is not proof of an
address NACK or proof that no data reached the device. If the callback refuses
before any bus traffic, for example because the bus lock was not free, report
NOT_STARTED with zero counts. The driver then ends the call with I2C_ERROR, but
does not count a transport failure, and a write is NOT_COMMITTED.

Optional `i2cProbe` is an address-only SLA+W/ACK/STOP transaction with zero data
bytes. It supports EEPROM ACK polling. It must not send a dummy memory byte or
perform a read. Only a proven address NACK during a known write-cycle window is
an expected busy observation; unrelated errors remain errors.

`maxTxBytes` includes pointer overhead; `maxRxBytes` is payload capacity. The
core clamps those limits to its fixed buffers and splits writes again at the
physical EEPROM page and address-bank boundaries. It rejects overflowing ranges
before bus traffic rather than silently wrapping at the chip's capacity.

## Lifecycle and scheduling

`bind()` validates a profile and stores transport without I2C. It is not chip
identification. `begin()` is a compatibility bind plus one tracked presence
operation. `probe()` checks reachability without driver-health effects;
`recover()` performs a tracked presence check and does not reset the device,
replay a write or repair the bus. A presence check uses `i2cProbe` when it is
set; otherwise it reads one byte at offset 0 and invalidates pointer knowledge.
A failed `begin()` presence check keeps the valid binding so the owner can
diagnose or recover later.

`init()` aliases `begin()` and `unbind()` aliases `end()`. Direct synchronous
`readByte`, `readOnce`, `read` and `readCurrentAddress` reject active work, retained
results and programming barriers. They neither wait nor retry. `readOnce` requires
a nonempty range fitting one bank and RX transaction. The optional
[blocking facade and typed helpers](field-helpers.md) provide synchronous writes
using an application-owned wait callback.

`startRead`, `startCurrentRead`, `startWrite`, `startFill`, `startUpdate` and
`startVerify` admit one operation without I2C. An OK admission does not mean
the transfer completed. `poll(nowMs, budget)`
performs at most the given number of physical callbacks. The owner schedules
polling and consumes the retained terminal result once with `takeResult()`.
New work cannot overwrite an active request or an unconsumed terminal result.
Keep buffers valid throughout the operation and leave write, update and
verification inputs unchanged. Addressed zero-length requests are valid no-ops at an
address up to and including capacity. Zero-length current reads still require
the pure-read transport capability and a known pointer.

The sibling-compatible `requestRead`, `requestWrite`, `requestFill`,
`requestVerify`, `requestCurrentRead` and `requestUpdate` names use the same
scheduler. Explicit-ID overloads accept
`1..0x7FFFFFFF`; `start*` and unqualified requests allocate upper-half IDs.
`requestVerifiedWrite` and `requestVerifiedFill` accept explicit IDs and can
span multiple physical pages. The calls for the Identification Page, the unique
ID and the permanent lock have `start*` and `request*` forms with the same rules. Inspect `TransferResult::requestId`, or pass the
ID to `pollTransfer`, `cancelTransfer`, `timeoutTransfer` and
`takeTransferResult`. A mismatched ID returns BUSY with
`BusyDetail::REQUEST_ID_MISMATCH` without consuming a result, advancing the
write-cycle barrier or accessing the bus. Keep explicit IDs unique while old
owner messages can still arrive. Automatic IDs survive bind/end and wrap within
their reserved half after exhausting that range; they are correlation tokens,
not globally unique identities.

Logical deadlines start at first poll, those of `BlockingMemory` with the call.
Zero disables the logical deadline. A nonzero deadline requires `Config::nowMs`; admission rejects it without that
hook. Deadlines are checked between callbacks, so an admitted callback can
overrun the logical deadline by its own bounded timeout. A clockless owner can
use a zero logical deadline and cancel at its own policy deadline. Pass monotonic
wrapping uint32_t milliseconds. The clock hook must use the same domain as
`poll`/`tick`. A deadline or programming wait that has expired stays expired,
whatever time comes later. The driver sees the expiry if the next `poll()` or
`tick()` comes at most 49.7 days (4294907295 ms) after the start. A time up to
60 s older than the start counts as zero elapsed time.

Clockless owners can also call `timeoutTransfer(requestId)` to retain a
TIMED_OUT/TIMEOUT result instead of CANCELLED. This call performs no I2C and
preserves accepted bytes and the physical write-cycle barrier. The existing
`poll`/`cancel`/`takeResult` methods remain available to a serialized owner
that does not need ID checks.

STOP starts the physical programming cycle. The timed wait is the configured
maximum, rounded up to steps of `Config::clockStepMs`, plus one step. The extra
step is needed because the first step can be almost over when the wait starts.
An active write using ACK polling can finish earlier on ACK. Only an address
NACK with zero transferred bytes from a probe that starts before the deadline
counts as busy, also if the callback returns after it. A NACK from a probe that
starts at or after the deadline fails the operation. Cancellation or timeout cannot undo an
already accepted page. `cancel()` and `end()` are bus-silent and preserve that
pending physical-cycle barrier. A terminal or ended operation's barrier can
expire by time alone. `end()` releases callback contexts and retains the terminal
result for consumption. Do not destroy/recreate a driver or access the same chip
through another instance to bypass a pending write cycle. A new object, also
after a restart of the host, knows nothing about it: wait the maximum tWR first.

The next call after such a write depends on the clock:

- With `Config::nowMs`, each call reads the clock itself. It answers BUSY
  (`BusyDetail::WRITE_CYCLE`) only while the write cycle really lasts. After
  `end()`, `bind()` uses the clock of the new configuration and its `clockStepMs`,
  which can extend the wait but never shorten it. That clock must count from the
  same zero point as the times given before, otherwise the wait can end too early
  or last up to about a minute. The `BlockingMemory` methods
  with a deadline wait for the end instead of answering BUSY.
- Without a clock, `bind`, `start*` and `request*` are taken and the first
  transfer waits in `poll()`. Calls that need the chip at once (`begin`, `probe`,
  `recover`, the synchronous reads and current-address reads) answer BUSY until
  `tick()` or `poll()` brings the time.

Call `invalidateDeviceState()` when the chip may have restarted or changed its
state without the driver: after a power loss of the chip, a bus recovery or
access by another bus owner. It sends nothing. The driver forgets the chip's
internal read pointer, the only volatile state that it tracks. Memory contents
and a pending write-cycle barrier stay.

## Results

| Field | Meaning |
| --- | --- |
| requestId | Correlation token retained through terminal completion and end |
| bytesAccepted | Payload bytes in fully accepted write chunks, including a failed callback that supplied conclusive acceptance evidence |
| bytesCompleted | Successful read/work prefix; writes count programming-completed chunks and updates also count skipped chunks |
| bytesVerified | Prefix read back equal to the requested contents |
| bytesCompared / bytesSkipped | Successful comparison bytes and bytes in wholly matching chunks skipped by an update |
| comparisonAttempted / compareStatus | Whether an update comparison ran and its latest transport outcome |
| writeCommit | Aggregate NOT_APPLICABLE, NOT_COMMITTED, ACCEPTED, INDETERMINATE or VERIFIED effect evidence |
| lastChunkCommit | Effect evidence for the most recent physical write chunk |
| identificationLock | Lock state that the chip showed: UNKNOWN, UNLOCKED or LOCKED. A read gives LOCKED also while write protect is high |
| failedChunkOffset / failedChunkLength | Request-relative failed read/write chunk or mismatch; cancellation/deadline uses phase progress (verification prefix during readback), with pending-write length when applicable |
| status / writeStatus | Overall completion versus the most recent physical write result |
| verificationAttempted / verifyStatus | Whether readback was attempted and its most recent transport/content outcome |

A failed transaction can leave earlier writes accepted and the current page
uncertain. A callback can also report a timeout, bus error or I/O error after
the entire payload was accepted. Check the overall status even when
`bytesAccepted` equals the requested length.
Never retry the entire request automatically. Read back after settling, reconcile
with the intended data and let the application decide whether to program again.
Verify mismatch is not proof that WP is asserted: wiring, faults and other owners
can also cause it. Verification proves the requested bytes are present, not that
a particular write was responsible for creating them.

An admitted nonempty write has `writeStatus == IN_PROGRESS` until its first
physical write. An update that skips every chunk changes this to OK when its
comparison phase completes, without issuing a write. A cancelled-before-start
write has NOT_APPLICABLE effect and
zero accepted bytes. `verifyStatus` is meaningful only when
`verificationAttempted` is true. A later cancellation or owner timeout does not
erase the last physical write/readback evidence; overall `status` is the
authority for logical success. A mismatch also reports its request-relative
offset in `Status::detail`.

Updates compare bounded page/bank/transport chunks and program only differing
chunks. Their `bytesAccepted` is a payload total rather than an address prefix
because earlier chunks may have been skipped. `bytesCompleted` remains a
contiguous work prefix. Verified updates perform a separate full-range readback,
including skipped chunks; initial comparisons do not increment `bytesVerified`.
An all-equal update performs no write; a successful separate verification pass
can still report VERIFIED because it proves the requested content is present.
Without that separate pass, its effect remains NOT_APPLICABLE. `bytesCompared`
counts successful comparison reads, including differing chunks; `bytesSkipped`
counts only wholly matching chunks. See the
[field helper guide](field-helpers.md) for the complete update contract.

Possibly accepted failed writes terminate without automatic replay or
automatic reconciliation reads. Consume the result, allow the write barrier to
settle, make the bus usable through application policy, and explicitly admit a
new verification request if desired. This keeps failed-write evidence available
while giving the owner control of readback timing.

## Status codes

Operations return a `Status` with an `Err` code, a numeric `detail` and a
static message. `errorName()`/`toString()` give the symbolic name.

| `Err` | Produced when |
| --- | --- |
| OK | Success; for `start*`/`request*`, admission only |
| IN_PROGRESS | `poll()` returned while the operation continues |
| NOT_INITIALIZED | No binding |
| INVALID_CONFIG | Bind validation failed; a nonzero deadline without `nowMs`; `BlockingMemory` without a clock or wait callback; unique ID with `maxRxBytes` below 32 |
| INVALID_PARAM | Null buffer, unique ID length other than 8, permanent lock without the named consent, owner request ID outside `1..0x7FFFFFFF`, deadline of 2^31 ms or more, `readOnce` not fitting one transaction, unknown or invalidated current pointer |
| ADDRESS_OUT_OF_RANGE | Range beyond the selected capacity or the Identification Page, or a current read crossing a bank |
| BUSY | Active work, an unconsumed result, a pending write cycle or a mismatched request ID; `detail` is a `BusyDetail`: TRANSFER_ACTIVE (2), RESULT_PENDING (7), REQUEST_ID_MISMATCH (8), WRITE_CYCLE (10) |
| NO_RESULT | No transfer to poll, cancel or time out, or no terminal result to take |
| CANCELLED | `cancel()`/`cancelTransfer()`, or `end()` during active work |
| TIMEOUT | Logical or owner deadline (`timeoutMs`, `timeoutTransfer()`); not a bus timeout. From `BlockingMemory` with `detail` WRITE_CYCLE (10): an earlier write cycle outlasted the deadline, nothing was sent |
| VERIFY_MISMATCH | Readback differs; `detail` is the request-relative offset. After the permanent lock: the page is still open |
| UNSUPPORTED | Current-address read without `supportsCurrentAddressRead`; Identification Page, unique ID or lock state on a part that does not have it |
| ALREADY_SENT | A second permanent lock before the chip showed that the page is open. A successful `bind()` also allows a second one, because the new binding can be another chip |
| I2C_NACK_ADDR, I2C_NACK_DATA, I2C_NACK | Transport NACK_ADDRESS, NACK_DATA, NACK_UNSPECIFIED |
| I2C_TIMEOUT | Transport TIMEOUT (callback or controller) |
| I2C_BUS | Transport BUS_ERROR |
| I2C_ERROR | Transport IO_ERROR, NOT_STARTED, an unknown code, or completion counts that differ from the request |
| WRITE_PROTECTED | Reserved; the driver never returns it, because an ACK or a mismatch cannot establish the WP state |

For the I2C codes, `detail` carries the callback's `TransportResult::detail`.

## Health and diagnostics

Health is passive transport telemetry: UNINIT, READY, DEGRADED and OFFLINE.
OFFLINE never suppresses explicit owner work. Counters saturate; successful tracked
transport clears consecutive failures. Validation, cancellation, logical deadline
expiry and content mismatch are separate from physical transport failures.
Known write-busy address NACKs have their own counter. Cached settings/health do
no I2C; adapter counters include traffic excluded from driver health.

`state()`/`driverState()`, `getConfig()`, `getSettings()` (including the output
overload), `getSettingsSnapshot()`/`settingsSnapshot()`, and the health counter,
timestamp and last-error getters are bus-silent. `isOnline()` follows MB85RC's
binding shorthand, including DEGRADED/OFFLINE; use `state()` to assess health.
Both successful bind and end reset per-binding health. `lastError` remains the
last tracked fault after subsequent successes, while the failure streak resets.
`capacityBytes()`, `maxAddress()`, `maxWriteDataBytes()`, `maxReadDataBytes()`,
`pageSizeBytes()` and `pageRemaining(address)` return zero when unbound, and
`variantName()` returns `unbound`; snapshot geometry fields are meaningful as a
selected layout only when `bound` is true. `currentAddressKnown()` and
`currentAddress()` report pointer knowledge. `isTransferBusy()`,
`transferSnapshot()`, `getTransferStatus()` and `getTransferProgress()` (NO_RESULT
when idle) inspect the active or retained transfer without consuming it. All of
these are bus-silent. The free functions `geometryFor()`, `variantName()`,
`errorName()`, `transportCodeName()`, `writeCommitName()`, `driverStateName()`,
`transferKindName()`, `transferStateName()`, `identificationLockName()`,
`identificationPageFor()` and the `toString()` overloads return preset layouts
and static names for diagnostics.

## Family and platform boundaries

Zetta ZD24C02B-MAGMT is the default: 256 bytes, 8-byte page, one pointer byte,
A2:A0 at 0x50 through 0x57, maximum tWR 5 ms. Generic profiles express documented
common/conservative layouts; they cannot identify manufacturers or package pins.
ST/onsemi 24C02 parts may use larger pages, and some Microchip parts ignore address
pins. The 1-Mbit Microchip 24LC1025 and ST M24M01-R/-DF use different bank bits and
pages; the ST profile does not cover M24M01E-F. Microchip 24LC1025 requires its
physical A2 pin tied high while the software base address leaves bank bit 2
clear. Select the exact layout or provide validated custom geometry.

### Presets and custom geometry

| `DeviceVariant` | CLI `model` | Bytes | Page | Pointer bytes | Bank bits (shift) | Legal base addresses |
| --- | --- | ---: | ---: | ---: | --- | --- |
| `ZETTA_ZD24C02B` (default) | `zetta` | 256 | 8 | 1 | none | 0x50..0x57 |
| `C01` | `24c01` | 128 | 8 | 1 | none | 0x50..0x57 |
| `C02` | `24c02` | 256 | 8 | 1 | none | 0x50..0x57 |
| `C04` | `24c04` | 512 | 16 | 1 | 1 (0) | 0x50, 0x52, 0x54, 0x56 |
| `C08` | `24c08` | 1,024 | 16 | 1 | 2 (0) | 0x50, 0x54 |
| `C16` | `24c16` | 2,048 | 16 | 1 | 3 (0) | 0x50 |
| `C32` | `24c32` | 4,096 | 32 | 2 | none | 0x50..0x57 |
| `C64` | `24c64` | 8,192 | 32 | 2 | none | 0x50..0x57 |
| `C128` | `24c128` | 16,384 | 64 | 2 | none | 0x50..0x57 |
| `C256` | `24c256` | 32,768 | 64 | 2 | none | 0x50..0x57 |
| `C512` | `24c512` | 65,536 | 128 | 2 | none | 0x50..0x57 |
| `MICROCHIP_24LC1025` | `24lc1025` | 131,072 | 128 | 2 | 1 (2) | 0x50..0x53 |
| `ST_M24M01` | `m24m01` | 131,072 | 256 | 2 | 1 (0) | 0x50, 0x52, 0x54, 0x56 |
| `ZETTA_ZD24C32A` | none yet | 4,096 | 32 | 2 | none | 0x50..0x57 |
| `ZETTA_ZD24C128A` | none yet | 16,384 | 64 | 2 | none | 0x50..0x57 |
| `ZETTA_ZD24C256A` | none yet | 32,768 | 64 | 2 | none | 0x50..0x57 |
| `ZETTA_ZD24C512A` | none yet | 65,536 | 128 | 2 | none | 0x50..0x57 |
| `ZETTA_ZD24C1MA` | none yet | 131,072 | 256 | 2 | 1 (0) | 0x50, 0x52, 0x54, 0x56 |
| `ST_M24M01_D` | none yet | 131,072 | 256 | 2 | 1 (0) | 0x50, 0x52, 0x54, 0x56 |

The last six add the [Identification Page](field-helpers.md#identification-page-unique-id-and-permanent-lock)
to the layout of `C32`, `C128`, `C256`, `C512` and `ST_M24M01`. Every preset uses
a 5 ms tWR, only `ZETTA_ZD24C32A` 3 ms; raise `Config::writeCycleMs` if the
fitted part needs longer. A smaller preset page remains safe on a part whose page size it
divides (for example the 8-byte `C02` page on a 16-byte-page 24C02), at the cost
of more write cycles. `C02` has the Zetta geometry but uses the generic pointer
tracking described in the [field helper guide](field-helpers.md#current-address-reads).
The CLI `variants` command lists the presets and legal bases. The `model`
command without an argument also prints staged and active settings.

For other confirmed layouts, set `variant = DeviceVariant::CUSTOM` and fill
`Config::customGeometry`. `bind()` accepts it only when capacity and page size
are powers of two, the page fits within capacity and within one bank (256 bytes
for one pointer byte, 64 KiB for two), `bankAddressBits` is 0..3,
`bankAddressShift` is 0..2 with their sum at most 3, the capacity needs exactly
2^`bankAddressBits` banks, and `writeCycleMs` is 1..1000. Validation cannot
confirm that the geometry matches the fitted chip.

The common driver covers the main EEPROM array and the Identification Page of
the presets that have one. Security registers, proprietary reset and high-speed
protocols of other parts are outside the common API. WP GPIO control, record formats, journaling and
power-failure recovery belong to the application.
Optional endian/CRC codecs and WP/recovery example hooks assist that policy
without placing pins, allocation or platform delays in the core.

## FieldCore-node integration

The repository is named `24Cxx`; its package, namespace and public include
directory are `EEPROM24Cxx`. Keep the dependency exact-pinned behind the firmware's
I2C module. Use the cooperative driver from `I2cTask`; the example CLI and
`BlockingMemory` facade are optional and need not enter the firmware adapter.
The example console follows FieldCore's direct-driver and bounded-output pattern,
but it is a standalone console owner. Keep FieldCore's existing `SerialCli` in
charge when integrating; do not install another USB driver or copy standalone
USB/UART initialization into the EEPROM module. The neutral CLI can receive
application output/backpressure hooks without introducing console policy into
the memory driver.

For multiplexed heads, keep one driver and stable request buffers per physical
EEPROM. Select and validate the route before each physical callback, including
ACK probes and verification reads. Release the bus while waiting for programming
to finish, and reselect the route before resuming. A driver's retained result
and write-cycle barrier belong to that head even after cancellation or removal.
Do not recreate the instance to accept new work sooner.

Use explicit request IDs with `requestRead`, `requestVerifiedWrite`,
`pollTransfer`, `timeoutTransfer` and `takeTransferResult` to reject stale owner
actions. The owner deadline must include queue and route time; the driver's
relative logical timeout starts on first poll. Clip each callback's timeout to
the remaining owner budget, and retain write-effect evidence if a callback
finishes late. Normal production reads and fixture programming remain separate
application policies.

Convert the owner's monotonic clock to wrapping `uint32_t` milliseconds for both
`Config::nowMs` and `poll`. To use `settingsSnapshot().writeReadyAtMs` as a wait
hint in a wider owner clock, first compute the bounded relative delay in the
wrapping domain. Never zero-extend that absolute timestamp into a 64-bit deadline.
An active ACK-polling write still needs its readiness callback after the wait.

Choose the strapped EEPROM address from the complete board address map; a mux
does not isolate a downstream device from an upstream device at the same address.
Keep calibration layout, versioning, CRC coverage, commit/election rules and
power-loss recovery in the firmware. The library provides byte operations and
codecs, not an atomic record store. Physical timing, WP and power-cut behavior
still require hardware validation.

## Example adapters

For the default Zetta chip, WP setup/hold is at least 1.2 us at up to 400 kHz
or 0.6 us at 1 MHz. Applications changing WP must enforce these times around
bus activity and keep WP stable during programming. Example GPIO policy waits
5 us before/after each change. The chip's documented protocol reset requires
up to nine clocks until SDA is high with SCL high, followed by START. Example
recovery adds a final STOP, invalidates pointer knowledge and retains a full
post-recovery write-cycle wait even on failure. Ordinary `recover()` is still
only a presence check; GPIO recovery is an explicit application operation.

The Arduino and native ESP-IDF examples own their bus and adapt errors to the
same typed transport. One loop/task alone runs the CLI, driver and bounded console
polling. A fixed output queue preserves partial writes; output pressure pauses
new command intake and automatic I2C scheduling, while passive tWR and command
deadlines still advance. Neither adapter creates a second owner of the chip.

The Wire example requires Arduino-ESP32 3.3.11 or newer and explicitly reserves
its controller for each complete callback: Wire mutex acquisition is not bounded
by its transaction timeout. It establishes buffer capacity before enabling the
adapter and restores the previous timeout after each callback. A missing or
short TX buffer is discarded without sending memory data and disables the
adapter until application reinitialization; the driver cannot repair framework
state. The native IDF adapter keeps ordinary NACKs unspecified when the SDK
cannot prove the failing byte. Only an address-only probe can establish the
address NACK used for expected EEPROM busy polling. On the 2026-12-05 bench,
ESP-IDF 5.5.5 returned `ESP_ERR_INVALID_STATE` for a read from an absent
address, so both examples report that case as I2C_ERROR; probes and `begin`
report I2C_NACK_ADDR.
