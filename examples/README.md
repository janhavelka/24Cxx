# Diagnostic console

`common/Eeprom24CxxConsole.cpp` is the console of both examples:
`01_basic_bringup_cli` for Arduino and `esp_idf/basic` for native ESP-IDF. It
reaches every function of the driver and of the memory, except the permanent
lock of the Identification Page, which has [its own example](../docs/field-helpers.md#example-for-the-permanent-lock).

The rules of all commands, the serial ports and the I2C bus come from
`common/testkit`, a copy of the shared parts of the THYMOS device libraries.
Do not change it here, `python tools/testkit/check_copy.py` finds that.

## Build and flash

From the repository root, with the managed PlatformIO installation:

```powershell
.\scripts\pio.cmd run -e esp32s3dev -e esp32s2dev
.\scripts\pio.cmd run --project-dir examples/esp_idf/basic -e esp32s3 -e esp32s2
.\scripts\pio.cmd run -e esp32s3dev -t upload --upload-port COM5
```

With ESP-IDF 5.5.5 or newer:

```sh
idf.py -C examples/esp_idf/basic set-target esp32s3 build
idf.py -C examples/esp_idf/basic -p COM5 flash
```

Arduino needs core 3.3.11 or newer. The memory, pins and speed are build defines
in [`common/BoardConfig.h`](common/BoardConfig.h). With PlatformIO they stand in
`build_flags`, for ESP-IDF in the environment variable `EXTRA_CPPFLAGS`, for
example `-DEEPROM24CXX_MODEL=C256`:

| Define | Default | Meaning |
| --- | --- | --- |
| `EEPROM24CXX_MODEL` | `ZETTA_ZD24C02B` | Memory that the start binds, a name of `DeviceVariant` |
| `EEPROM24CXX_I2C_ADDRESS` | 0x50 | Its address at A2 to A0, bank bits 0 |
| `EEPROM24CXX_I2C_SDA`, `EEPROM24CXX_I2C_SCL` | 8, 9 | GPIO of the bus |
| `EEPROM24CXX_I2C_FREQUENCY_HZ` | 100000 | Clock that every device on the bus can take, Arduino at most 1 MHz |
| `EEPROM24CXX_I2C_TIMEOUT_MS` | 50 | Limit of one transfer |
| `EEPROM24CXX_WP_PIN` | -1 | GPIO at the write protect pin, -1 for none. It starts high, so writes need `wp off` |

`version` shows the commit in builds of a checkout. An unpacked package says
`unknown`.

## Serial port

All examples use the USB port of the chip. The end of a line is LF. RTS stays off.

| Example | Port | DTR |
| --- | --- | --- |
| Arduino and ESP-IDF on ESP32-S3 | USB Serial/JTAG | off |
| Arduino on ESP32-S2 | TinyUSB | on, it sends nothing without it |
| ESP-IDF on ESP32-S2 | USB CDC of the ROM | off |

For a USB to UART bridge build with `ARDUINO_USB_CDC_ON_BOOT=0`, or select UART0
in `menuconfig` (channel for console output). Then DTR stays off too.
A build folder of an older version keeps its old `sdkconfig`, delete it once.

## First session

The start frees the bus, then binds the settings of the build, normally for a
Zetta ZD24C02B at 0x50, and looks for it. It writes nothing. A 24Cxx has no
identity to read, so say which model is there if it is another one:

```console
scan
model 24c256
addr 0x50
init
status
read 0 64
selftest
```

`model`, `layout`, `addr`, `timeout`, `limits`, `writecycle`, `offline`,
`ackpoll`, `clockstep` and `pointer` only prepare settings. They take effect
with `init`, or with `bind` without a transfer. `settings` shows both sets.

```console
help
help memory
help wverify
settings
```

## What a command answers

- The last line is the end of the command: `[I] wverify: OK (0), detail=0, effect=changed, verified=yes, bytes=2, writes=1`.
- `effect` says what the memory saw: `none`, `changed`, or `unknown` if the
  answer to a write got lost.
- `verified=yes` comes only after an equal read back.
- `writes` counts the write transfers. Each one wears its page.
- Every command that changes the memory needs a last word `confirm`. Without it
  nothing is sent and the console shows the line to type.
- Commands that take longer are jobs: they show `accepted`, `status` works
  meanwhile and `cancel` ends them. A write stops before its next page.
- A program sends the same commands as requests that begin with `@` and gets
  records with numbers and checksums, see `testkit_console.h`.

After an error the end can have more keys:

| Key | Meaning |
| --- | --- |
| `at`, `expected`, `actual` | Address of the first difference, wanted and found byte |
| `stored` | A write had no answer, so its bytes were read back: `yes` they are there, `no` other bytes are there, `unknown` the read failed too |
| `cleanup`, `restored` | A test could not put the old bytes back, or it did |

`BUSY` means that a job of the console runs. `DRIVER_BUSY` and
`DRIVER_CANCELLED` are answers of the driver.

## Writing

```console
wverify 16 112233 confirm
verify 16 112233
read 16 3
put u32 32 123456 confirm
get u32 32
uverify 16 112233 confirm
fillverify 64 0xff 32 confirm
```

`write`, `update`, `fill` and `page write` do not read back, so they always end
with `verified=no`. `update` and `uverify` compare first and write only pages
that differ. All integers are little-endian, those with `be` big-endian. `f64`
has only the precision of a `f32` here. The write protect pin can stop a write
without an error, only a read back shows that.

## Identification Page

Models with this page are `zd24c32a`, `zd24c128a`, `zd24c256a`, `zd24c512a`,
`zd24c1ma` and `m24m01d`. The ZD24C32A also has a unique ID.

```console
page read 0 16
page wverify 0 0102 confirm
page state
uid
```

`page state` works on the M24M01-D only. A locked page stays `UNKNOWN` on an
ESP32, because it cannot prove which byte was refused. Keep the write protect
pin low for it.

## Transfers by hand

The `job` commands use the calls of the driver that return at once. The transfer
waits until `job step <n>` allows it n more transfers, `job go` lets it run, or
`job end cancel` and `job end timeout` end it.

```console
job read 0 16
job write verify 0 0102 confirm
```

`job limit` sets the limit that the driver itself gets. `raw read`, `raw current`
and `raw write` go past the driver. `raw write` takes only 0x50 to 0x57, so it
cannot reach the Identification Page or its lock.

## Tests

- `selftest` reads the whole memory, the Identification Page and the unique ID
  twice and compares. `stress` repeats short reads. Both write nothing.
- `test write` and `test page` save up to 256 bytes, write noise with read back,
  then put the old bytes back and compare, also after an error or `cancel`. The
  end shows `restored` and `writes`.
- If that fails, the old bytes stay in the RAM of the ESP32. `status` shows
  `to_restore`, and `restore confirm` tries again. A restart of the ESP32 loses
  them, and so does a power cut during the test. Use a range that you can lose.

```console
selftest
stress 100
test write 0 16 2 confirm
test page 0 16 2 confirm
```

After a stuck bus use `busreset confirm`. Its Stop can end a write that was cut
off, so the console waits a write cycle afterwards.

## All commands

Numbers are decimal or start with 0x. `<a..b>` is a range, `<a|b>` a choice,
`hex` means pairs of digits without spaces.

<!-- commands: written by the test, do not edit -->

**console**

| Command | Class | Does |
| --- | --- | --- |
| `help [group\|command]` | cached | List commands or explain one |
| `version` | cached | Library, commit, framework, board |
| `status` | cached | Last known state of driver and job |
| `result` | cached | End of the last command that was not cached |
| `cancel` | cached | Stop the running job |
| `color <on\|off>` | cached | Colour of the text for people |

**driver**

| Command | Class | Does |
| --- | --- | --- |
| `init` (also `begin`) | setting | Bind the settings, then look for the memory |
| `bind` | setting | Bind the settings without a transfer |
| `end` (also `unbind`) | setting | Release the driver, the memory keeps all |
| `probe` | read | Does the memory answer? It has no identity |
| `recover` | setting | Look for the memory and count the answer |
| `ready` | read | Wait for the end of a write cycle |
| `forget <pointer\|chip>` | read | Forget the read pointer, or say that the chip has restarted |
| `settings` | cached | Settings for the next init, in use, pins |

**setup**

| Command | Class | Does |
| --- | --- | --- |
| `model <zetta\|24c01\|24c02\|24c04\|24c08\|24c16\|24c32\|24c64\|24c128\|24c256\|24c512\|24lc1025\|m24m01>` | cached | Model |
| `model <zd24c32a\|zd24c128a\|zd24c256a\|zd24c512a\|zd24c1ma\|m24m01d>` | cached | Model with Identification Page |
| `layout <size:128..524288> <page:1..256> <ptr:1..2> <bits:0..3> <shift:0..2> <ms:1..1000>` | cached | Own model |
| `addr` | cached | Address for the next init |
| `addr <0x50..0x57>` | cached | Address A2 to A0, bank bits must be 0 |
| `timeout <ms:1..1000>` | cached | Limit of one transfer |
| `limits <tx:2..130> <rx:1..128>` | cached | Longest transfer, tx with the pointer bytes |
| `writecycle <ms:0..1000>` | cached | Longer write cycle, 0 is that of the model |
| `offline <0..255>` | cached | Errors in a row that count as OFFLINE, 0 none |
| `ackpoll <on\|off>` | cached | Ask the memory for the end of its write cycle |
| `clockstep <ms:1..1000>` | cached | Step of the clock that the driver allows for |
| `pointer <on\|off>` | cached | Allow reads at the pointer of the chip |

**bus**

| Command | Class | Does |
| --- | --- | --- |
| `scan` | read | Look for all devices, 0x08 to 0x77 |
| `probe <addr:0x00..0x7f>` | read | Does this address answer? |
| `raw read <addr:0x50..0x5f> <pointer:0..0xffff> <size:1..128>` | read | One transfer past the driver |
| `raw current <addr:0x50..0x5f> <size:1..128>` | read | One read without a pointer |
| `raw write <addr:0x50..0x57> <pointer:0..0xffff> <data:hex 1..64> confirm` | stored | One transfer |
| `busreset confirm` | bus | Free a stuck bus and start its driver again |
| `stats` | cached | Transfers since the start or since stats reset |
| `stats reset` | cached | Counters of the transfers to zero |
| `wp` | cached | Level of the write protect pin |
| `wp on` | setting | Protect the memory |
| `wp off` | setting | Allow writes |

**memory**

| Command | Class | Does |
| --- | --- | --- |
| `read <addr:0..524287> <size:1..524288>` | read | Bytes, 32 in a row |
| `read once <addr:0..524287> <size:1..128>` | read | Bytes with one transfer |
| `sync read <addr:0..524287> <size:1..128>` | read | Read of the driver without waiting |
| `sync once <addr:0..524287> <size:1..128>` | read | The same with one transfer |
| `sync byte <addr:0..524287>` | read | The same for one byte |
| `sync current <size:1..128>` | read | The same at the pointer of the chip |
| `current <size:1..128>` | read | Bytes at the pointer of the chip |
| `text <addr:0..524287> <size:1..524288>` | read | Bytes as text, 32 in a row |
| `crc <addr:0..524287> <size:1..524288>` | read | CRC-32 of the bytes |
| `verify <addr:0..524287> <data:hex 1..64>` | read | Compare bytes |
| `verify once <addr:0..524287> <data:hex 1..64>` | read | Compare bytes with one transfer |
| `get <u8\|bool\|u16\|u32\|u64\|i32\|i64\|u16be\|u32be\|u64be\|f32\|f64> <addr:0..524287>` | read | Typed value |
| `put <u8\|bool\|u16\|u32\|u64\|i32\|i64\|u16be\|u32be\|u64be> <addr:0..524287> <value:text 24> confirm` | stored | Typed integer |
| `put <f32\|f64> <addr:0..524287> <value:float> confirm` | stored | Typed float, read back |
| `write <addr:0..524287> <data:hex 1..64> confirm` | stored | Write bytes, nothing is read back |
| `write once <addr:0..524287> <data:hex 1..64> confirm` | stored | Write bytes with one transfer |
| `wverify <addr:0..524287> <data:hex 1..64> confirm` | stored | Write bytes and read them back |
| `update <addr:0..524287> <data:hex 1..64> confirm` | stored | Write only pages that differ |
| `uverify <addr:0..524287> <data:hex 1..64> confirm` | stored | The same, then read back |
| `fill <addr:0..524287> <value:0..255> <size:1..524288> confirm` | stored | Write one value |
| `fillverify <addr:0..524287> <value:0..255> <size:1..524288> confirm` | stored | And read it back |
| `where <addr:0..524287>` | cached | Page of the address, bytes to its end and to the end of the bank |

**page**

| Command | Class | Does |
| --- | --- | --- |
| `page read <offset:0..255> <size:1..256>` | read | Bytes of the Identification Page |
| `page write <offset:0..255> <data:hex 1..64> confirm` | stored | Write it, nothing is read back |
| `page wverify <offset:0..255> <data:hex 1..64> confirm` | stored | Write it and read it back |
| `page state` | read | Lock state of the Identification Page |
| `uid` | read | Unique ID from the factory |

**job**

| Command | Class | Does |
| --- | --- | --- |
| `job read <addr:0..524287> <size:1..256>` | read | Read |
| `job current <size:1..256>` | read | Read at the pointer of the chip |
| `job verify <addr:0..524287> <data:hex 1..64>` | read | Compare |
| `job write <plain\|verify> <addr:0..524287> <data:hex 1..64> confirm` | stored | Write |
| `job fill <plain\|verify> <addr:0..524287> <value:0..255> <size:1..524288> confirm` | stored | Fill |
| `job update <plain\|verify> <addr:0..524287> <data:hex 1..64> confirm` | stored | Write what differs |
| `job pageread <offset:0..255> <size:1..256>` | read | Read the Identification Page |
| `job pagewrite <plain\|verify> <offset:0..255> <data:hex 1..64> confirm` | stored | Write that page |
| `job uid` | read | Read the unique ID |
| `job state` | read | Read the lock state |
| `job step <transfers:1..1000>` | setting | Move the waiting job on by at most so many transfers |
| `job go` | setting | Let the waiting job run to its end |
| `job end <cancel\|timeout>` | setting | End its transfer with this answer of the driver |
| `job limit <ms:0..2147483647>` | cached | Limit of the driver for the next jobs, 0 is none |

**test**

| Command | Class | Does |
| --- | --- | --- |
| `selftest` | read | Read everything twice and compare, writes nothing |
| `stress <1..100000>` | read | Repeat reads of 32 bytes, one row for 100 |
| `test write <addr:0..524287> <size:1..256> <rounds:1..100> confirm` | stored | Write noise, put old bytes back |
| `test page <offset:0..255> <size:1..256> <rounds:1..100> confirm` | stored | The same in that page |
| `restore confirm` | stored | Put back what a test could not |

<!-- end of commands -->

After a change of the table run the test `console` with `--write`. It writes this
list and `test/test_console/transcript.txt`.
