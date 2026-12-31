# Chip coverage and field helpers

The exact default is Zetta ZD24C02B-MAGMT, using its
[revision 1.1 datasheet](reference/datasheets/zetta-zd24c02b.pdf).
The following covers every documented function of that chip and of the parts with
a preset. Page references are PDF pages of the ZD24C02B where no other part is
named, not the inconsistent printed labels.

| Chip function | Library/API support | Shared example CLI |
| --- | --- | --- |
| Byte, partial-page and page writes (pp. 7-8) | `startWrite`/`requestWrite`/`requestVerifiedWrite`, `startFill`/`requestFill`/`requestVerifiedFill`, `startUpdate`/`requestUpdate`, page/bank/transport splitting; blocking `writeByte`, `writeOnce`, `write`, `fill`, `update` | `write`, `writebyte`, `wverify`, `fill`, `fillverify`, `update`, `uverify`, explicit scratch tests |
| ACK polling after STOP (p. 8) | Optional address-only probe; bounded write-cycle state and conservative timed fallback | All programming commands use the driver scheduler; `ackpoll`, `writecycle`, `job step` expose both paths |
| Random and sequential reads (pp. 9-10) | `startRead`/`requestRead`, `startVerify`/`requestVerify`; synchronous `readByte`, `readOnce`, `read` | `read`/`dump`, `readbyte`, `text`, `strings`, `crc`, `verify`, `watch`, full-array `selftest` |
| Current-address reads (p. 9) | `startCurrentRead`/`requestCurrentRead`, `readCurrentAddress`; explicit transport capability and known pointer required | `current`/`cur` after seeding a known pointer |
| Identification Page, read and write (ZD24C32A pp. 7, 9; M24M01-D pp. 17, 20) | `startReadIdentificationPage`/`requestReadIdentificationPage`, `startWriteIdentificationPage`/`requestWriteIdentificationPage`; blocking `readIdentificationPage`, `writeIdentificationPage`, `writeVerifyIdentificationPage` | None yet |
| Read-only unique ID (ZD24C32A pp. 1, 9) | `startReadUniqueId`/`requestReadUniqueId`; blocking `readUniqueId` | None yet |
| Lock state of the Identification Page (M24M01-D p. 21) | `startReadIdentificationLock`/`requestReadIdentificationLock`; blocking `readIdentificationLock`. The Zetta sheets give no way to read it: UNSUPPORTED | None yet |
| Permanent lock of the Identification Page (ZD24C32A p. 9; M24M01-D p. 17) | `startLockIdentificationPagePermanently`/`requestLockIdentificationPagePermanently`; blocking `lockIdentificationPagePermanently` | Never here, see [its own example](field-helpers.md#example-for-the-permanent-lock) |
| Identification Page as an ordering option (ZD24C64A) | No call: the sheet names the option, but gives no command for it | None |
| Hardware write protection (pp. 2-3, 13) | Application GPIO policy and explicit setup/hold settling. Readback detects differing contents but cannot identify WP as the cause. | Optional `wp`, `wp 0`, `wp 1` with a configured GPIO that starts high |
| Standby (p. 4) | Automatic after STOP/programming; no software sleep instruction | No extra command is needed |
| Protocol recovery (p. 4) | Up to nine clocks, SDA high with SCL high, then START; application adds STOP to return idle and invalidates the pointer | Explicit `iface_reset`, followed by a conservative programming wait |
| Address pins and bus rate (pp. 2, 6, 13) | Validated base address and geometry; application configures bus clock | `init [address]`, `bus`, model/settings diagnostics; board clock configuration |

On hardware, the 2026-12-04 and 2026-12-05 bench sessions exercised byte and
page writes, ACK polling, random, sequential and current-address reads
(including the array wrap and the page-write pointer) and `iface_reset` on an
idle bus, using serial evidence only. WP, standby, electrical timing and
recovery of a stuck bus remain untested; see
[validation results](validation.md).

The default chip has no identity register, register map, erase opcode or software lock.
Filling with `0xFF` is ordinary programming and consumes endurance. The
[Identification Page](field-helpers.md#identification-page-unique-id-and-permanent-lock) of other
parts is used only by the calls that name it. Device presence does not establish
its identity or geometry.

The shared ESP32 examples wait 5 us before and after WP changes, covering the
datasheet's 1.2 us setup/hold requirement at up to 400 kHz and 0.6 us at 1 MHz.
WP changes are admitted only while transfers and programming waits are idle.
Failed WP initialization leaves that control unavailable. Both frameworks use
the same electrical recovery helper; native IDF detaches/recreates its bus and
device handles explicitly so a controller-only reset cannot substitute for the
chip's required START sequence. Failed recovery disables I/O until a subsequent
successful explicit recovery, and the CLI preserves its post-recovery tWR wait.

The [detailed audit](audit-2026-09-26.md#datasheet-and-structure-recheck) records
the remaining electrical limits and inconsistencies checked against the source.
The [CLI comparison](library-comparison.md#cli-and-procedure-audit-2026-10-11)
maps the sibling libraries' procedures to this EEPROM. The shared CLI exercises
cooperative ownership and all typed codecs, while the
[hardware runner](hardware-validation.md#serial-qualification-runner) captures
command evidence and checks restored bytes independently.

## Identification Page, unique ID and permanent lock

Some parts have one extra page beside the main memory. Choose the preset of the
exact part to use it. `identificationPageFor()` and `identificationPage()` give
its data; other presets and CUSTOM answer UNSUPPORTED. These calls are tested
with a chip model made from the data sheets, not yet on hardware.

| Preset | Page | Unique ID | Lock state |
| --- | ---: | --- | --- |
| `ZETTA_ZD24C32A` | 32 | 8 bytes, read-only | Not readable |
| `ZETTA_ZD24C128A`, `ZETTA_ZD24C256A` | 64 | none | Not readable |
| `ZETTA_ZD24C512A` | 128 | none | Not readable |
| `ZETTA_ZD24C1MA` | 256 | none | Not readable |
| `ST_M24M01_D` (order codes M24M01-D only) | 256 | none | Readable |

Reads and writes work like those of the main memory: the same admission,
buffers, deadlines, write-cycle wait and evidence. A range past the end of the
page is refused before the bus. The page and the main memory share the chip's
address pointer, so a read of the page discards the tracked current address.

The lock makes the page read-only **for ever**. Neither the driver nor the chip
can undo it. The main memory stays writable. The lock is a separate call with a
named consent; no write, fill or update can reach it:

```cpp
using EEPROM24Cxx::PermanentLock;
memory.lockIdentificationPagePermanently(PermanentLock::LOCK_IDENTIFICATION_PAGE_FOREVER);
```

The driver sends the command once and never repeats it. Read `lastResult()`:

| Result | Meaning |
| --- | --- |
| OK, `writeCommit` VERIFIED, `identificationLock` LOCKED | The chip confirmed the lock (`ST_M24M01_D`) |
| OK, `writeCommit` ACCEPTED, `identificationLock` UNKNOWN | The chip accepted the command (Zetta). Only a later page write that it refuses shows the lock |
| VERIFY_MISMATCH, `identificationLock` UNLOCKED | The chip accepted the command, but the page is still open |
| Error, `writeStatus` OK, `identificationLock` UNKNOWN | The chip accepted the command, but the state was not proven: the transport cannot name the refused byte (ESP32, see below), or the deadline came first |
| TIMEOUT, `writeCommit` ACCEPTED, `identificationLock` LOCKED | The chip confirmed the lock, but after the deadline |
| TIMEOUT, `writeCommit` NOT_APPLICABLE | The deadline came first, nothing was sent |
| Error, `writeCommit` NOT_COMMITTED | This command did not take effect. The page can be locked since an earlier time |
| Error, `writeStatus` not OK, `writeCommit` INDETERMINATE or ACCEPTED | The answer got lost: the page can be locked |

After a command that went out, the driver refuses the call with ALREADY_SENT.
`lastResult()` then belongs to an earlier request.
It allows a second one only when the chip has shown that the page is open: by
the lock state UNLOCKED, or by a page write that it accepted. `bind()` also
allows it, because the new binding can be another chip. A restart of the host
forgets everything. Read the state first then.

A locked page acknowledges its address but no data byte. A page write then fails
with the NACK of the transport and `bytesAccepted` stays 0. An open page with WP
high answers in the same way on some parts, so keep WP low for these calls.

The state LOCKED needs a transport that proves the refusal of exactly the data
byte. The I2C drivers of the ESP32 (ESP-IDF 5.5 to 6.1 and Arduino) report a NACK
without its byte. There a read of the state can prove UNLOCKED, but with a locked
page it fails and the state stays UNKNOWN. An application can find out with a real
write: write other data to the page, wait for the write cycle and read the page.
Unchanged content means that the page is locked or WP is high. An open page now
holds the other data.

## Example for the permanent lock

The normal examples and the test runner never lock the page. The lock gets its
own example for Arduino and ESP-IDF and its own runner script later. They must:

- have "permanent" in their names and share no command with the normal console,
  and never be part of the normal runner or its long runs;
- change nothing at the start, and show the part, the address and what will be
  permanent;
- ask for the number of the chip on the command line: the unique ID of a
  ZD24C32A, or a number that the operator gave to another part;
- save the plan, the page and, where possible, the lock state on disk first;
- lock only after a typed confirmation that names this chip;
- send the command once. After a lost answer they only read and report;
- prove the result: the lock state where the part can show it, on every part a
  page write that the chip refuses, then the unchanged page and a main memory
  that still takes writes;
- end with one clear line: locked, not locked, or not known.

## Synchronous access and typed storage

The core provides `begin`/`init`, `bind`, `end`/`unbind`, `readByte`, `readOnce`,
`read` and `readCurrentAddress` with familiar sibling names. Direct reads perform
bounded synchronous callbacks, reject pending work/write barriers, and never
wait or secretly retry. `readOnce` requires a nonempty range fitting one bank
and RX transfer. A larger `read` can return a successful prefix before a later
failure; typed and single-byte helper outputs change only on complete success.

`BlockingMemory.h` adds optional synchronous programming and typed helpers over
the same cooperative driver. It owns neither the bus nor the driver. Supply an
advancing `Config::nowMs` clock and an application wait/yield callback, and call
the facade from the same serialized owner as the driver:

```cpp
#include <EEPROM24Cxx/BlockingMemory.h>

EEPROM24Cxx::EEPROM24Cxx device;
void applicationWait(uint32_t milliseconds, void* user); // Implement in the app.
EEPROM24Cxx::BlockingMemory memory(device, applicationWait);

EEPROM24Cxx::Status programCounter(uint32_t value) {
  uint8_t encoded[4];
  EEPROM24Cxx::memory::encodeUint32Le(value, encoded);
  return memory.update(16, encoded, sizeof(encoded), true, 1000);
}
```

Bind or begin `device` with the application callbacks before calling this
explicit programming function; the facade's `bind`, `begin`/`init` and `end`
forward to the driver, and `driver()` returns it. The facade offers `read`,
`write`, `fill`, `verify`, `writeVerify`, `fillVerify`, `update`,
`readCurrentAddress`, the byte methods `readByte`, `writeByte` and
`updateByte`, and single-chunk `readOnce`/`writeOnce`/`verifyOnce`, which reject
an empty range or one needing more than one bank-local data transaction.
`writeOnce` must also fit a single page and can issue separate readiness
probes after the write. The default deadline is
`BlockingMemory::DEFAULT_TIMEOUT_MS` (1000 ms); pass a positive deadline below
2^31 ms suited to the range. Each admitted memory call
finishes and consumes its own result before returning, releasing borrowed buffers on failure
as well as success. `lastResult()` retains accepted/completed/verified bytes and
phase statuses. Preflight failures do not replace that evidence.

Non-template execution and deadline logic live in `src/BlockingMemory.cpp`;
the public header retains declarations and typed template wrappers. Normal
CMake, PlatformIO and ESP-IDF library builds include it automatically. Custom
builds that list source files explicitly must compile both library `.cpp` files.

An application wait must return and must not re-enter the driver. The facade
terminates after 1024 consecutive returned waits without clock advancement;
neither a deadline nor this guard can preempt a blocked callback.

After a failed or timed-out write the chip can still be busy. The next facade
call then waits for the end of that write cycle inside its own deadline, without
bus traffic, and uses the rest of the time for its transfer. If the deadline
comes first, it returns TIMEOUT with the detail `BusyDetail::WRITE_CYCLE`.
Nothing was sent then, and `lastResult()` still belongs to the earlier request.
`begin()` and `bind()` have no deadline and answer BUSY. An active transfer or an
unconsumed result also gives BUSY, because time alone does not end it.
`waitUntilReady()` waits for the same end without a transfer behind it. It never
repeats a write.

Typed methods include `read`/`write` pairs for `Uint8`, `Bool`, `Uint16Le`,
`Uint32Le`, `Uint64Le`, their `Be` counterparts, `Int32Le`, `Int64Le`,
`FloatLe`/`Float32Le`, and `DoubleLe`/`Float64Le`. Floating-point storage requires
IEEE binary32/binary64. Methods encode defined byte layouts, not native struct
padding. Plain typed writes complete the programming wait; use explicit
verified operations when proof of stored content is required.

`MemoryHelpers.h` (namespace `EEPROM24Cxx::memory`) is header-only and needs no
driver. It contains allocation-free `encode*`/`decode*` codecs for `Uint16`,
`Uint32` and `Uint64` in `Le` and `Be` order, `Int32Le`, `Int64Le`, `FloatLe`
and `DoubleLe`; the geometry helpers `fitsRange`, `pageStart`, `pageRemaining`
and `bankRemaining`; and CRC-32/ISO-HDLC through `crc32(data, length)` or
`crc32Update`. Streaming CRC starts with `0xFFFFFFFF`, calls `crc32Update` for
each chunk, and XORs the final state with `0xFFFFFFFF`. CRC32 detects errors; it
is not a security measure. `BlockingMemory::crc32` streams a full range through
fixed storage under one overall deadline and updates its output only on
complete success.
Its `lastResult()` describes the most recent read chunk; the returned Status
also accounts for the overall deadline.

## Wear-saving updates

`startUpdate`/`requestUpdate` and `BlockingMemory::update` compare each bounded
chunk before deciding whether to program it. Chunks respect page, bank, TX and
RX limits. Equal chunks are skipped; differing chunks are written once. This
reduces wear but is not an atomic record update or a guarantee against another
bus owner's changes. Applications still own serialization and power-loss policy.

- `bytesCompared` counts bytes from successful initial comparison reads,
  whether matching or different. `compareStatus` describes the most recent
  comparison attempt and is meaningful only when `comparisonAttempted` is true.
- `bytesSkipped` counts bytes in wholly matching chunks for which no write was
  issued; matching bytes within a differing chunk are programmed with that chunk.
- `bytesAccepted` counts only acknowledged programming payloads; with skipped
  chunks this is a total, not an address-prefix length.
- `bytesCompleted` includes skipped bytes and programming-completed chunks.
- `bytesVerified` counts the successful prefix of a separate full-range readback
  pass when verification was requested, including skipped chunks.

Core updates default to no post-write verification, consistent with core writes.
The convenience facade defaults to verified updates. Comparison failure ends
the operation before programming that chunk. Failed/uncertain writes are never
automatically replayed. Inspection, settling and recovery remain explicit.

## Current-address reads

Set `Config::supportsCurrentAddressRead` only when `i2cWriteRead` supports
`tx == nullptr, txLen == 0`: it must then issue a pure read, without a pointer
write. Both example adapters implement this contract. The opt-in defaults off
for compatibility with existing application adapters.

The driver requires a known pointer before admitting a current-address
operation, including a zero-length request. Seed it with a successful
nonempty addressed read within a bank. The exact Zetta profile
tracks read wrap at capacity and write wrap within a physical page after the
programming wait. Generic/custom profiles conservatively invalidate at uncertain
bank/array boundaries and after writes. Current-read requests cannot cross a
bank or wrap at capacity. Successful bind, end, transport faults and
pointer-changing fallback probes invalidate the pointer; a rejected bind leaves
the previous binding and pointer intact. Call `invalidateDeviceState()` after
external bus access, physical recovery or a power loss of the chip.
`invalidateCurrentAddress()` does the same, also while a transfer runs. This also discards a pending write's
candidate pointer without discarding its write-cycle barrier.

The 2026-12-05 bench session checked the Zetta tracking on hardware: after each
write, the next pure read continued after the last byte written, rolled to the
start of the same page after the page's last byte, and followed the last of the
driver's split page writes. See
[validation results](validation.md#interrupted-restoration-and-page-write-pointer).
