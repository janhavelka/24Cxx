# Review of audit findings, 2026-12-29

**None of the reported EEPROM driver defects remained open at `d298f17`.**
The review found one related issue in the Python qualification runner.
The runner could accept an “unchanged update” as passing even when the
transfer reported a write. The reproduction and resolution follow below.

The original [September audit](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/docs/audit-2026-09-26.md#findings-and-fixes) and
[October CLI audit](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/docs/library-comparison.md#cli-and-procedure-audit-2026-10-11)
contain 26 table entries. Eight describe defects that were fixed, including one
in a diagnostic procedure. The other 18 concern additional capabilities, test
coverage or automation. The follow-up findings in prose are reviewed separately
below. The [December functional audit](functional-audit-2026-12-25.md) listed
no defects.

The review compares the code before each change with the change itself and
with [the reviewed tree](https://github.com/janhavelka/24Cxx/tree/d298f177022b581d4babe24a6fd042a9d8c8a3a4).
The review covers findings about this repository. Sibling version lists
and bench logs were not independently reconstructed.
Numbers follow each original table in order. **Fixed** means the old failure
has a concrete cause and the current code addresses it. **Added** covers
capabilities or checks that the old implementation never promised. **Narrowed**
and **rejected** identify claims that go beyond the evidence.

<a id="open-issue-in-scratch-validation"></a>

## Scratch validation defect and resolution

[The host parser](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/tools/hil_runner.py#L370-L451)
at the reviewed revision counted named checks and transfer kinds separately.
It validated each update as a general update, for which a write is legal. The
[firmware check](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/examples/common/Eeprom24CxxCli.cpp#L623-L636)
requires zero accepted bytes and a full skip for `unchanged-update`.

Reproduced offline with [the modeled CLI](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/tools/test_cli_transcript.py#L12-L26)
and `hil_runner.validate_output` for both `rw_suite 4 8 confirm` and
`stress_mix 4 8 1 confirm`. Only the captured text was changed.

| Evidence for the second verified update | Original | Altered |
| --- | --- | --- |
| Accepted bytes | 0 | 8 |
| Last chunk commit | `NOT_APPLICABLE` | `ACCEPTED` |
| Skipped bytes out of 8 | 8 | 0 |
| Named check | `unchanged-update` PASS | `unchanged-update` PASS |
| Host verdict at `d298f17` | Accepted | Accepted in error |

The [original synthetic fixture](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/tools/test_hil_runner.py#L39-L58)
also reported two fully written updates. These replays establish a host
validation gap. They provide no evidence of an unwanted EEPROM write or an
incorrect result on a particular board.

### Resolved on 2026-12-29

Commits `198acd5` and `5ce24f3` tied each update check to its own full-window
transfer in firmware order within the command session.
The clean modeled responses above pass, including the mixed
update that accepted four bytes and skipped four. The runner rejects both
altered responses and separate replays that change only the second or
third mixed round. It also rejects transfers outside the command session,
a comparison before the first transfer and an update check separated from
readback by the next probe's status. The corrected fixture reports a full
skip on the unchanged update. The offline plan test verifies that the
contradictory reply fails the step and no subsequent command is sent.

## September findings

Rows 1–12 compare `8d02ca7` with `5526bb5`. Rows 13–19 compare `5526bb5`
with `864cd84`. Evidence includes the
[core](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/test/test_core/test_core.cpp),
[CLI](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/test/test_cli/test_cli.cpp),
[transport](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/test/test_transport/test_transport.cpp)
and [helper](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/test/test_helpers/test_helpers.cpp) tests.

| No. | Finding | Verdict and evidence |
| --- | --- | --- |
| 1 | Unknown write outcome | **Fixed.** Injecting code 255 with `NOT_COMMITTED` left the old model busy with no driver wait. `writeEvidence` now requires a recognized failure and consistent counts. The uncertain write keeps its wait without replay. |
| 2 | Premature success | **Fixed, narrowed.** Before the first callback only `writeStatus` was incorrectly OK. The overall status was already pending and a mismatch offset existed. `verificationEvidenceAndLifecycle` checks the pending field and separate readback evidence through cancellation and timeout. |
| 3 | Missing diagnostics | **Added.** `state()` and `settingsSnapshot()` already exposed telemetry. The aliases, individual getters and names improve compatibility. See `cachedDiagnosticsAndErrorVocabulary`. |
| 4 | Request correlation and timeout | **Added, narrowed.** Clocked deadlines existed. ID-qualified calls reject a different request ID and `timeoutTransfer` lets an owner declare a timeout without a clock. Unqualified calls and reused IDs offer no stale-action protection. |
| 5 | Geometry after teardown | **Fixed.** Ending a C16 binding left 2,048 bytes paired with the default variant. The snapshot now shows the unbound defaults of 256 bytes and last address 255. `bankAckAndEndedBarrier` also verifies the pending wait survives. |
| 6 | Read-only CLI tools | **Added, narrowed.** The 256-byte dump covered the default part and `model` listed names. Streaming now covers larger arrays. ASCII, text, strings, CRC, profile details and heap output extend the old tools. |
| 7 | Direct command input | **Fixed.** A vertical tab before `+9` in a direct `writebyte` operand led to a modeled write. `processCommand` now rejects it before parsing. The serial feeder already filtered that character and both paths already bounded input length. |
| 8 | Staged and active settings | **Added, narrowed.** Old output already labeled both settings and named commit states. `printSettings` and `printProgress` now distinguish inactive geometry and show effective timing, symbolic transfer kind and state, request IDs and phase results. |
| 9 | ESP-IDF NACK mapping | **Fixed, narrowed.** `IdfResultMapper` preserves ordinary `ESP_ERR_INVALID_RESPONSE` and `ESP_ERR_NOT_FOUND` as unspecified NACKs and removes write uncertainty from failed reads. Probes already distinguished address NACKs. The [December bench](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/docs/validation.md#bench-procedures-and-timeouts) still saw `ESP_ERR_INVALID_STATE` as generic I/O on absent-address reads. |
| 10 | Wire timeout and buffers | **Fixed, narrowed.** Short sends and receive counts were already checked. The adapter now checks capacity, restores the timeout and rejects missing bytes from `read()`. `discard` disables the adapter on transmit buffering or deferred setup failures. Ordinary short reads return an error. |
| 11 | CLI tests silently skipped | **Narrowed to PlatformIO coverage.** The [old native configuration](https://github.com/janhavelka/24Cxx/blob/8d02ca7f494c00d286716df6f3ead5c34a93f986/platformio.ini) explicitly ignored `cli`. CTest ran it. The revised native target compiles the shared CLI and discovers the `test_*` suites. |
| 12 | Irreproducible package check | **Rejected as stated.** The [earlier validation](https://github.com/janhavelka/24Cxx/blob/8d02ca7f494c00d286716df6f3ead5c34a93f986/docs/validation.md) recorded an export and successful extracted build. The missing piece was repeatable automation. CI now runs `check_package_contents.py` and builds the extracted library. |
| 13 | Current-address read | **Added.** Previous reads sent a word address. `validateCurrentRead` now gates a pure receive on capability, a known pointer and a bank-local range. Both adapters support this path. |
| 14 | Unchanged writes | **Added, narrowed.** `startUpdate` skips equal chunks. One differing byte can still cause the whole chunk to be written. Ordinary writes remain unconditional. Actual wear was never measured by this audit. |
| 15 | Typed field access | **Added.** The raw cooperative API worked. `BlockingMemory` and `MemoryHelpers` supply scheduling, codecs, CRC and bounds checks. Blocking operations still need an application clock and wait function. |
| 16 | Programming diagnostics | **Added, narrowed.** Verified writes existed. Five scratch procedures added backup and restoration. `abortScratch` retains a valid backup after a mutation is admitted. Cancellation before that point can leave nothing to restore. |
| 17 | Startup and self-test | **Added.** Startup already checked presence via an untracked probe. `Cli::setup` now binds and calls tracked `recover()`. The old self-test deliberately read up to 16 bytes. The new one reads the configured range without establishing physical capacity. |
| 18 | WP and recovery controls | **Added.** Optional GPIO protection starts high when configured. `iface_reset` adds electrical recovery, pointer invalidation and a settling wait. The original `recover()` remains a tracked presence check. |
| 19 | Scan after cancelled write | **Fixed, narrowed.** The model issued a raw probe during the wait at `5526bb5` and none at `864cd84`. Admission checks both waits. `advance` ticks the core and gates reset settling. Serialized ownership prevents a new write during a scan. |

### September follow-up

The [datasheet recheck](audit-2026-09-26.md)
used [ZD24C02B revision 1.1, 2023-01-02](reference/README.md).
The archived text confirms the revision on PDF page 19. The GPIO and CLI
changes below compare `7924df7` with `9fa2093`.

| Finding | Verdict and evidence |
| --- | --- |
| Recovery omitted START | **Fixed.** Arduino ended with STOP and IDF reset the controller. Neither established the START required by “Memory Reset” on page 4. `recoverOpenDrainBus` checks SDA with SCL high, uses up to nine clearing clocks, generates START and adds STOP to return idle. The transport fixture covers release on clock nine and stuck lines. |
| WP timing and readiness | **Narrowed.** Protection was already preloaded. Explicit timing and readiness after readback were missing. `WriteProtectControl` waits 5 µs on each side and checks the initial level before becoming ready. Section 9, page 13 specifies 1.2 µs at 400 kHz and 0.6 µs at 1 MHz. No previous electrical violation was measured. |
| Addressing prose | **Ambiguous source.** The page-bit wording conflicts with tables 4-1 and 4-2 on page 6. The tables support three address straps and an eight-bit word address. Sections 5.2 and 6.1 distinguish write rollover within an eight-byte page from read rollover across the array. |
| Supply and bus speed | **Qualified by suffix.** The 1.6 V figure on page 1 does not establish operation of the M suffix there. Sections 9 and 10 support 1.7–5.5 V at 400 kHz and 2.5–5.5 V at 1 MHz. These limits apply to the EEPROM alone. |
| Endurance | **Qualified by test conditions.** The page 14 reliability table specifies one million write cycles at 25 °C, 3.3 V in page mode. The host checks cannot establish service life. |
| Package drawing | **Supported.** Section 10 lists MA as 2 × 3 mm UDFN. Section 11 lists drawings for SOP8, TSSOP and SOT23-5L only. The ordering entry cannot validate a land pattern. |
| IDF teardown | **Supported by source.** `releaseInterface` disables I/O first and clears only successfully released handles. `resetInterface` rebuilds after release and GPIO recovery succeed. SDK teardown faults were not injected. |
| Reusing CLI setup | **Fixed.** Replacing callbacks before validating a new binding could redirect a retained restore or change the clock under active work. `Cli::setup` now guards active work, backups and waits before replacing the context. |
| Scratch results overwritten | **Fixed, narrowed.** Separate status codes already existed. One shared last result could lose counts and write effects. `completeScratch` keeps the latest terminal transfer for each phase across later reads and restoration. |
| Linux integer conversions | **Fixed in tests.** `7924df7` gives bank calculations explicit 32-bit operands in the CLI and core fixtures. The portability problem affected the strict host build. |
| Arduino `HEX` collision | **Covered.** The committed CLI uses `HEX_DUMP` and the CLI test defines `HEX` before including the header. The reported intermediate failing build is absent from the committed snapshots. |

## October CLI findings

The [seven procedure findings](library-comparison.md)
compare `c74c1c6` with `b6ddbc9`. The
[diagnostic tests](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/test/test_diagnostics/test_diagnostics.cpp#L13-L99)
exercise all five scratch modes and inject neighboring-byte corruption.

| No. | Finding | Verdict and evidence |
| --- | --- | --- |
| 1 | Prompt mistaken for completion | **Added, narrowed.** Earlier commands printed human-readable results after the prompt. They lacked one correlated terminal record for a whole job. `beginSession` and `finishSession` pair admission and completion. The runner rejects a prompt alone. |
| 2 | No physical test collector | **Added.** The repository lacked an EEPROM serial runner. `hil_runner.py` now defaults to read-only work and gates programming on explicit opt-in and saved data. A collector alone establishes no board result. |
| 3 | `stress_mix` coverage | **Added.** The old suite alternated verified patterns with backup and restore. `scheduleScratch` now mixes nine steps per round and reports an addressed fallback when a current read is unsuitable. |
| 4 | `randbench` missed collateral damage | **Fixed, narrowed.** Checking just the written byte could miss a damaged neighbor before restoration. Independent reads and a final comparison now check the scratch window. A change outside it needs the separate full-array comparison. |
| 5 | `typed_demo` coverage | **Added.** The old demo verified encoded bytes for three unsigned values. The new one decodes and checks two 28-byte layouts, including signed, floating-point and boolean values. |
| 6 | `xfer_demo` coverage | **Added, narrowed.** The old verified write already had backup and restore. The demo now checks zero budget, busy admission, stale owners, retained results and one-time consumption. |
| 7 | Bench inspection prevented | **Rejected as stated.** Progress inspection and stopping existed. `job auto` and `job step` added deterministic control over when the next transaction runs. |

### Maintenance, console and long runs

The [maintenance audit](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/docs/validation.md#maintenance-audit-2026-10-11) led to
`c74c1c6`. The [console follow-up](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/docs/validation.md#detection-console-and-long-run-re-audit-2026-10-11)
compares `b6ddbc9` with `f7f898d`.

| Finding | Verdict and evidence |
| --- | --- |
| Late `waitUntilReady` success | **Fixed.** With a 2 ms budget and 10 ms extra wait, the helper regression fails on `9fa2093` and passes on `c74c1c6`. The helper retires the elapsed physical wait but checks the logical deadline before returning success. |
| Scan timeout counted as absence | **Fixed in the fixture.** The old test mapped every failed probe to address NACK. The shared `probeStatus` preserves timeout. The CLI test checks one scan error and unchanged tracked health. |
| Help indexing | **Added.** Basic help existed. `printHelp` now supports topics and command aliases. The console test checks that requesting help causes no transfer. |
| Detection | **Added.** Scans existed. `printDetectionSummary` distinguishes absence and errors and reports coverage of configured banks. Even full coverage cannot establish chip identity. |
| Read stress | **Added.** The prior test repeatedly read a fixed prefix. The CLI now rotates through the array and compares paired reads. Two equal reads can both contain unexpected data. |
| Timed soak | **Added.** `run_soak` compares rotating reads and whole-array CRCs against a saved baseline. It measures read stability over the run and provides no write endurance measurement. |
| S3 Arduino writer | **Supported risk.** Arduino-ESP32 3.3.11 `HWCDC::write` can wait repeatedly and replace queued bytes on the disconnect path. The example uses the USB Serial/JTAG driver directly. This source behavior cannot explain a particular lost reply by itself. |
| S2 Arduino defaults | **Supported risk.** The same release's `USBCDC` defaults allow waiting and reboot triggers. The S2 example disables reboot and sets zero transmit timeout. No unintended board reset was demonstrated by the audit. |
| IDF USB input | **Narrowed.** ESP-IDF 6.0.1 `esp_stdio/Kconfig` makes the secondary USB console output-only. This restriction is specific to the secondary channel. The examples explicitly select their input backend. |
| Output stalls | **Narrowed.** While the owner calls `Cli::tick`, deadlines and passive settling continue. An active ACK-polled write still needs a successful probe after output resumes. The console test checks deadline expiry under backpressure. |
| Session history | **Fixed scaling issue.** The runner previously kept every completed session ID. `Session.command` keeps the last one and checks modular order, including rollover. |
| Rescanning replies | **Fixed scaling issue.** The old runner repeatedly processed the accumulated response. Incremental framing now limits lines to 4 KiB and responses to 8 MiB by default. The former response already had a size limit. |

### Python qualification runner

The [Python re-audit](https://github.com/janhavelka/24Cxx/blob/d298f177022b581d4babe24a6fd042a9d8c8a3a4/docs/library-comparison.md#python-hil-re-audit-2026-10-11)
led to `0ec2f4f`. The replay compared the previous parser at `a318ee5` with
the reviewed parser at `d298f17` using modeled CLI output, with one difference
introduced at a time.

| Finding | Verdict and evidence |
| --- | --- |
| Duplicate keys concealed failures | **Fixed.** The earlier parser accepted `status=TIMEOUT status=OK` on read and scratch transfers. `fields` now rejects duplicates and associates the two legitimate scratch detail values with their respective statuses. |
| Contradictory transfer evidence | **Fixed for the reported cases.** The earlier parser accepted a read with one accepted write byte and a verified scratch write with an indeterminate commit. `validate_transfer_record` and `validate_stage_records` reject both. The December fix above checks consistency across update records. |
| Backup checks | **Narrowed.** `run_plan` checks the saved image before each programming command. It cannot recheck the file between page writes inside that command. `run_soak` checks the baseline hash. |
| Completion reports | **Supported.** Cleanup sets `finalized`. Read the outcome separately. A finalized report can still record failure or a skipped run. |

## December audit and verification

The [December report](functional-audit-2026-12-25.md) made a limited negative
finding. Between `defd015` and `d298f17` only the report and repository guidance
changed. The seven C++ suites it describes are distinct from the two Python
CTest entries. Its conclusion holds for the reviewed paths. The Python runner
was outside its stated execution scope.

For this review, all nine CTest entries passed on Windows with GCC 15.2,
C++17 and the CI warning flags. The core reported 24 passing groups. PlatformIO
6.1.19 discovered all seven native suites including the CLI and passed all 30
cases. The framework and archive checks passed. Temporary host builds reproduced the
before-and-after behavior for September rows 1, 2, 5, 7 and 19 and the October
deadline issue. Other verdicts use source comparisons and the current tests.
There were no new firmware builds, Linux sanitizer runs or physical trials.
