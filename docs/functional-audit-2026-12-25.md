# 24Cxx functional bug audit

2026-12-25 · [`main` at `defd015903d4`](https://github.com/janhavelka/24Cxx/commit/defd015903d41a90ebb8d25bd5487ad20eb045e3)

The audit found no confirmed functional defect in the C++ paths reviewed.
The [December 29 review](audit-review-2026-12-29.md) covers a separate
finding in the Python qualification runner.

## Scope and evidence

The review covered the cooperative driver, blocking facade, geometry and
typed helpers, shared CLI, Wire and ESP-IDF transport and recovery helpers,
registered native suites, repository guidance and CI workflow. It traced
write-cycle waits, cancellation, write effects, ranges, buffer limits,
verification, update iterations, CLI admission and completion, and scratch
backup retention against their documented contracts.

All seven native C++ suites passed with GCC on Windows in an external
build directory. The core suite passed 24 groups covering geometry, banks,
pages, timing and rollover, transport failure, effect evidence, cancellation,
verification, request IDs, current-address reads and updates. Its compiler
flags included `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror`.
Helpers, CLI, transport, diagnostics, detection and console suites also passed.

The ESP32 framework review was static. This audit did not run SDK builds,
hardware tests, Python qualification sessions or remote CI.

## Source locations at the reviewed revision

- [`src/EEPROM24Cxx.cpp:104-134`](https://github.com/janhavelka/24Cxx/blob/defd015903d41a90ebb8d25bd5487ad20eb045e3/src/EEPROM24Cxx.cpp#L104-L134)
- [`src/EEPROM24Cxx.cpp:203-221`](https://github.com/janhavelka/24Cxx/blob/defd015903d41a90ebb8d25bd5487ad20eb045e3/src/EEPROM24Cxx.cpp#L203-L221)
- [`src/EEPROM24Cxx.cpp:508-668`](https://github.com/janhavelka/24Cxx/blob/defd015903d41a90ebb8d25bd5487ad20eb045e3/src/EEPROM24Cxx.cpp#L508-L668)
- [`src/BlockingMemory.cpp:76-119`](https://github.com/janhavelka/24Cxx/blob/defd015903d41a90ebb8d25bd5487ad20eb045e3/src/BlockingMemory.cpp#L76-L119)
- [`src/BlockingMemory.cpp:158-175`](https://github.com/janhavelka/24Cxx/blob/defd015903d41a90ebb8d25bd5487ad20eb045e3/src/BlockingMemory.cpp#L158-L175)
- [`examples/common/Eeprom24CxxCli.cpp:582-687`](https://github.com/janhavelka/24Cxx/blob/defd015903d41a90ebb8d25bd5487ad20eb045e3/examples/common/Eeprom24CxxCli.cpp#L582-L687)
- [`examples/common/Eeprom24CxxCli.cpp:941-1009`](https://github.com/janhavelka/24Cxx/blob/defd015903d41a90ebb8d25bd5487ad20eb045e3/examples/common/Eeprom24CxxCli.cpp#L941-L1009)
- [`examples/common/WireTransportHelpers.h:56-121`](https://github.com/janhavelka/24Cxx/blob/defd015903d41a90ebb8d25bd5487ad20eb045e3/examples/common/WireTransportHelpers.h#L56-L121)
- [`examples/common/IdfTransportHelpers.h:23-45`](https://github.com/janhavelka/24Cxx/blob/defd015903d41a90ebb8d25bd5487ad20eb045e3/examples/common/IdfTransportHelpers.h#L23-L45)
- [`test/test_core/test_core.cpp:655-673`](https://github.com/janhavelka/24Cxx/blob/defd015903d41a90ebb8d25bd5487ad20eb045e3/test/test_core/test_core.cpp#L655-L673)
- [`CMakeLists.txt:12-42`](https://github.com/janhavelka/24Cxx/blob/defd015903d41a90ebb8d25bd5487ad20eb045e3/CMakeLists.txt#L12-L42)
