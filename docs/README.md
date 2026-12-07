# Documentation

Current guides:

- [Integration and ownership](integration.md): `Config`, transport contract,
  scheduling, results, status codes, health and device presets
- [Chip coverage and field helpers](field-helpers.md): Zetta functions, blocking
  facade, typed storage, updates and current-address reads
- [Example CLI](../examples/README.md): build, flash, commands and safety rules
- [Hardware validation](hardware-validation.md): serial runner, bench tools,
  USB settings, board notes and remaining bench work
- [Validation results](validation.md): recorded host, build and bench results
- [EEPROM datasheets, protocol and source inventory](reference/README.md)
- [Source provenance](provenance.md)
- [Changelog](../CHANGELOG.md)

Dated records, not refreshed for each release:

- [2026-09-26 audit findings and parity matrix](audit-2026-09-26.md)
- [Local I2C library comparison, 2026-10-11](library-comparison.md)

The complete checkout includes vendor reference material, host tools (`tools/`)
and tests. Release packages omit them, together with vendor binaries and the
archived documentation from the former sensor request.
