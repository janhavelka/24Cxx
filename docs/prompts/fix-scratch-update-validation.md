# Fix false passes for unchanged EEPROM updates

Implement, test, audit, commit and push this correction in one pass on the
existing branch of EEPROM24Cxx. Start from the current checkout. The baseline
review is [Open issue in scratch validation](../audit-review-2026-12-29.md#open-issue-in-scratch-validation)
at `72b0230`. It identified one unresolved host validation issue affecting
`rw_suite` and `stress_mix`. Leave previously fixed defects and feature requests
closed. Check whether intervening commits have already addressed any part.

## Ownership and subagents

Read [AGENTS.md](../../AGENTS.md), any applicable nested instructions,
[CI](../../.github/workflows/ci.yml) and [CTest registration](../../CMakeLists.txt)
before editing. Fetch and inspect the branch, upstream and worktree. Fast-forward
only when safe. Preserve concurrent changes. Keep one shared checkout. The lead
alone stages, commits and pushes.

1. Spawn a subagent to trace the scratch protocol in
   [Eeprom24CxxCli.cpp](../../examples/common/Eeprom24CxxCli.cpp), especially
   `scheduleScratch`, `completeScratch`, `printProgress` and `scratchCheck`.
   Have it report actual ordering, legal counts and exceptions, read-only.
2. Spawn a second subagent to own the fixture and regression tests in
   [test_hil_runner.py](../../tools/test_hil_runner.py) and
   [test_cli_transcript.py](../../tools/test_cli_transcript.py). Coordinate a
   baseline run before changing the parser. Require the precise failing case
   and the passing unmodified control for each command.
3. As lead, reproduce the bug yourself, implement the validator and update
   the docs. Review the test changes. Once integrated, assign a fresh read-only
   subagent to audit the complete diff independently against the firmware and
   this prompt. Give each agent explicit file ownership and no Git mutations.

Use the offline CLI model for all device tests. Do not open serial ports, flash a board,
run a live campaign or send these commands to hardware. Keep the public API,
driver, firmware output, dependencies, release version and CI configuration
unchanged.

## Reproduce the false pass

Build `eeprom24cxx_cli_host` using the commands below. Use
`test_cli_transcript.capture` to obtain clean responses for
`rw_suite 4 8 confirm` and `stress_mix 4 8 1 confirm`. Validate each clean
response with `hil_runner.validate_output`. In a copy, change only the
`VERIFIED_UPDATE` stage ending in `Scratch check: name=unchanged-update result=PASS`.

| Field | Clean | Altered |
| --- | --- | --- |
| `accepted` | 0 | 8 |
| `last-chunk-commit` | `NOT_APPLICABLE` | `ACCEPTED` |
| `skipped` in `Update comparison:` | 8 | 0 |

Keep `requested=8`, `completed=8`, `compared=8`, `verified=8`, `commit=VERIFIED`,
the PASS label, session, other transfers and restoration unchanged. Assert
the edit hit exactly the intended stage. The altered record is internally
consistent for a general update. At baseline the host accepts both responses.
The corrected host must raise `EvidenceError` on the altered one, with a reason
identifying the contradictory check and enough context to locate the stage.

## Correct the shared parser

In [hil_runner.py](../../tools/hil_runner.py), inspect `validate_output` under
`head in SCRATCH`, `validate_transfer_record`, `validate_stage_records` and
`run_plan`. Also inspect the shared caller in [hil_bench.py](../../tools/hil_bench.py).
The current independent counts of check names and transfer kinds lose the
association between them.

- Use the existing normalized response and transfer blocks. Associate each
  update label with exactly one preceding `VERIFIED_UPDATE` and its own write,
  comparison and verification records before the next transfer. Enforce one
  changed-then-unchanged pair in `rw_suite` and one per requested `stress_mix`
  round, in order. Both updates cover the requested scratch address and length.
  Reject missing, duplicated, detached, misplaced or swapped update labels
  even if the global counts still match. Never borrow evidence from another
  round, the backup or the restoration.
- In the existing loop over stages, extract the update check from that
  stage only. A small ordered list of update roles or a per-round index
  can verify the sequence. Keep the aggregate checks as independent guards.
  Avoid pairing two global lists by position, which loses record boundaries.
- For every `unchanged-update`, require zero accepted bytes, full comparison
  and full skip, `last-chunk-commit=NOT_APPLICABLE`, aggregate `commit=VERIFIED`
  and successful full completion and readback. Reuse the existing field,
  numeric and stage validators. Keep role-specific checks local to scratch
  procedures. Preserve ordinary update semantics, including zero, partial
  and full acceptance with coherent evidence.
- The model's `rw_suite 4 8 confirm` changes the full window. In
  `stress_mix 4 8 1 confirm` the changed update can report four accepted
  and four skipped bytes because only the first byte changes and the window
  crosses a page. Do not hard-code these numbers or a page size.
- Account for checks without a transfer. The bounds check can precede
  admission. A `presence-probe` check can follow the unchanged check in the
  same block. The final restoration has its own verified write. Preserve
  `current-fallback-read` and the extra checks in `xfer_demo`.
- Retain all existing duplicate-field, session, request ID, bounds, counts,
  phase, verification, restoration and backup checks. Keep processing bounded.
  Preserve the response schema and the existing failure path. A contradictory
  response must fail the step and stop the plan without retry or automatic
  recovery.

## Regression criteria

- Rebuild `rw_evidence()` in firmware order. It currently puts all names first
  and reports two fully written updates. Use distinct request IDs, the correct
  skipped update and the final restore. Preserve existing negative tests and
  verify their mutations still change the intended fields.
- Test both altered responses above using captured C++ output. Corrupt only a
  later round of `stress_mix 4 8 3 confirm` as a separate case. Test swapped
  labels, a label moved to a read, and two labels in one block with none in
  the next. Keep aggregate counts valid where possible. Check that the new
  assertions fail for the intended reason before the fix and pass afterward.
- Keep clean single- and multi-round cases, partial changed updates,
  `stress_mix 255 1 1 confirm` with fallback, all five scratch suites, ordinary
  update tests in [test_hil_transfer.py](../../tools/test_hil_transfer.py),
  and modeled bench and runner campaigns passing. Include an offline plan test
  confirming a contradictory response produces `FAIL` and no further commands.
  Supply a valid baseline and saved scratch image first so the test reaches
  the parser. Check the recorded failure reason and commands sent.

## Verification and closeout

Use the repository's existing toolchain. From the root on Windows, run these
commands, checking each exit code. Use equivalent paths on other platforms and
the workflow sanitizer flags where supported.

```powershell
cmake -S . -B build-scratch-validation -G Ninja -DEEPROM24CXX_BUILD_TESTS=ON '-DCMAKE_CXX_FLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror'
cmake --build build-scratch-validation --parallel
ctest --test-dir build-scratch-validation -R '^(hil_runner|cli_transcript)$' --output-on-failure
ctest --test-dir build-scratch-validation --output-on-failure
python tools/check_contracts.py
python tools/check_reference_archive.py
New-Item -ItemType Directory -Force -Path build/doxygen | Out-Null
doxygen Doxyfile
git diff --check
```

CTest supplies `EEPROM24CXX_CLI_HOST` to Python discovery. Verify the modeled
flows actually ran. Keep the existing read-only and scratch campaigns and
whole-array restoration checks intact. Follow repository rules for any other
relevant checks, including Windows `scripts/pio.cmd` and exact-commit CI when
the impact warrants it.

Update [hardware validation](../hardware-validation.md) and any current
open-issue wording in [the docs index](../README.md) and
[the comparison](../library-comparison.md). Add a dated resolution to the
[audit review](../audit-review-2026-12-29.md), preserving its historical
reproduction and anchor. Add a concise `Fixed` entry under `Unreleased` in
[CHANGELOG.md](../../CHANGELOG.md). Describe only what the tests establish.

Audit your own final diff against every criterion above. Trace a clean pair
and a corrupted later pair through the parser. Check for false positives,
weakened tests, unintended file changes and any new way to pass contradictory
evidence. Reconcile the independent review, fix confirmed issues and rerun
affected checks before committing. Stage only owned hunks, check the staged
diff, commit and push per `AGENTS.md`, and confirm upstream synchronization.
Report the before/after evidence for both commands, review findings and their
disposition, tests and skips, commit and CI status, and remaining limitations.
Distinguish host-model evidence from physical testing.
