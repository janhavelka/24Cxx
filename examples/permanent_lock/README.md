# Permanent lock of the Identification Page

**This program can change a chip for ever.** `lock` makes the Identification
Page read-only. No command, driver or supply voltage opens it again. The main
memory stays writable. Use a chip that you can lose.

It is the only example with this function. The normal console and the normal
hardware test do not have it. One source serves Arduino and ESP-IDF.

## Parts that fit

| Part | Number of the chip |
| --- | --- |
| Zetta ZD24C32A, the best one | Its unique ID from the factory |
| Zetta ZD24C128A, ZD24C256A, ZD24C512A, ZD24C1MA | A random number, written once by `mark` |
| ST M24M01-D (only order codes with -D) | A random number, written once by `mark` |

A part without this page, for example the ZD24C02B, cannot be used.

## Build and flash

Connect the write protect pin (WP, on ST parts WC) to GND. The pins and the
address are those of [`BoardConfig.h`](../common/BoardConfig.h). The model is
`ZETTA_ZD24C32A` if the build does not name another one:

```powershell
.\scripts\pio.cmd run -e esp32s3_permanent_lock -t upload --upload-port COM5
```

```sh
idf.py -C examples/permanent_lock set-target esp32s3 build
idf.py -C examples/permanent_lock -p COM5 flash
```

For another part [define](../README.md#build-and-flash) for example
`EEPROM24CXX_MODEL=ZETTA_ZD24C128A`.

## Commands

| Command | Class | Does |
| --- | --- | --- |
| `probe` | read | Address, model and serial number of the memory |
| `state` | read | Is the page locked? Writes nothing |
| `content` | read | Bytes 8 to 31 of the page |
| `mark confirm` | stored | Random serial number into bytes 0 to 7, only if they are all FF |
| `write <24 bytes in hex> confirm` | stored | Bytes 8 to 31 of the page, read back |
| `lock <serial number> confirm` | **permanent** | Lock the page for ever |

`help`, `version`, `status`, `result` and `cancel` work as in the
[normal console](../README.md). `lock` sends its command once, and only if the
serial number is the one of this chip, `write` has written the page since the
start and `state` shows an open page. Afterwards it only reads.

## With the runner

```sh
python tools/run_24cxx_permanent.py --bench my-bench.json --framework arduino \
  --chip-serial c0c1c2c3c4c5c6c7 --step "page lock" \
  --port COM5 --model-proof permanent-model-proof.json
```

- `--dry-run` instead of `--port` shows the plan and opens nothing.
- `--chip-serial` is the number that `probe` shows. A part without a unique ID
  needs `mark confirm` in a terminal first. If its bytes 0 to 7 are in use,
  clear them with `page write` of the normal console.
- `--model-proof` is the artifact `permanent-model-proof` of a green CI run of
  exactly the commit in the firmware.
- The runner writes a pattern, asks for the sentence
  `LOCK PAGE OF <serial number> FOREVER`, locks once and proves the state, a
  refused write, the content and the serial number. Then it asks for a power
  cycle of board and memory and proves all of it again.
- The [bench file](../../docs/hardware-validation.md#bench-file) is the one of the
  normal test, with the part and `model` of this chip. `scratch` is not used.

At the end the runner names what is permanent now and what nobody knows. It sends
the lock at most once for each chip, also if you start it again: `~/.hil-ledger`
on your PC keeps the list.

## How `state` knows it

A locked page acknowledges its address, but no data byte (ZD24C32A p. 7,
ZD24C128A, ZD24C256A and ZD24C512A p. 8, ZD24C1MA p. 9, M24M01-D 5.1.3). The I2C
driver of the ESP32 does not say which byte was refused, so one failed transfer
proves nothing. `state` does this three times:

1. It reads the page and byte 0 of the memory.
2. It offers byte 0 of the memory the value that is already there. A repeated
   Start and a read follow instead of a Stop. This must work.
3. It does the same with byte 0 of the page.

| `locked` | Page | Memory |
| --- | --- | --- |
| `yes` | Refused 3 times | Taken 3 times, directly before the page |
| `no` | Taken 3 times | |
| `unknown` | Anything else, or a read failed or gave other bytes | |

No write starts without a Stop. ST says so directly (M24M01-D 5.4). The Zetta
sheets say that the write cycle starts at the Stop (ZD24C32A p. 6, ZD24C128A,
ZD24C256A and ZD24C512A p. 7, ZD24C1MA p. 8), so for them it is a conclusion,
**not yet confirmed with a real chip**. If a part wrote all the same, it would
write the byte that is there, the next transfer would fail and the answer would
be `unknown`. With WP high it is `unknown` or `no`, and `lock` or `write` is
refused.
