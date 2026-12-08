# Validation — firmware project 0.1.0

This document preserves the historical 0.1.0 software-validation record.
Current 0.2.0 results and hardware commissioning status are in
[RELEASE-0.2.0.md](RELEASE-0.2.0.md) and `validation-0.2.0.json`.
Hardware checks described below reflect the status when 0.1.0 was first built;
subsequent Bambu scan/export evidence is summarized in
[RELEASE-0.1.1.md](RELEASE-0.1.1.md).

## Result

The complete project **compiled and linked successfully for the ESP32 Core2**
using the pinned dependencies in `platformio.ini`. The final source also passed
the portable decoder, inventory and Bluetooth receiver checks below.

| Check | Result | Scope |
| --- | --- | --- |
| PlatformIO `core2` release build | PASS | Full ESP32 firmware, linked dependencies and partition table |
| Portable decoder / key derivation | 34 tests PASS | Six real NFC dumps, independent HKDF reference, malformed and partial inputs |
| Inventory integration | 173 assertions PASS | Production inventory class with a host filesystem adapter |
| Bluetooth receiver | 17 tests PASS | Production receiver with simulated GATT transport and transfer failures |

The hardware bring-up remains a bench task. Physical RFID2 authentication,
actual scan speed, Core2 battery operation, touch behavior and Bluetooth radio
connections require the assembled device. The host adapter models persistence
failures; physical LittleFS power-interruption behavior belongs to the bench
checklist.

## Firmware build

Command:

```sh
pio run -e core2
```

Verified configuration:

- PlatformIO Core 6.2.0 on Linux x86-64.
- Espressif32 platform 6.12.0, `m5stack-core2` board, Arduino framework.
- Arduino-ESP32 package `3.20017.241212+sha.dcc1105b`.
- Xtensa ESP32 toolchain `8.4.0+2021r2-patch5`.
- M5Unified 0.3.0, M5GFX 0.3.0, ArduinoJson 7.4.2, NimBLE-Arduino 2.5.1.
- MFRC522_I2C commit `8152dddc93cf743397ac225e34bf268698326664`.
- Two 3 MiB application partitions and LittleFS at `0x610000`.

The linked application uses **1,160,157 bytes of the 3,145,728-byte app slot**
(36.9%). The reported static RAM usage is **47,028 bytes**. PlatformIO's board
RAM denominator includes external memory; runtime heap headroom still needs
measurement with BLE, display and representative inventory loads active.

The release build output is preserved in `build-output.txt`. The downloadable
package contains the source project and its build inputs. PlatformIO generates
the flash images locally and uploads them through the Core2's USB connection.

## Decoder and key derivation

```sh
python3 tests/run_tests.py
```

The tests invoke `BambuCore.cpp` and `BambuKeys.cpp`, which are also compiled
into the firmware. They cover:

- All six public fixtures from `amilham/flipper-bambu` commit
  `ed4c133d93bbe389b6f254f2ed356a5b39479509`.
- A fixed 96-byte key derivation result and independent Python
  `hashlib`/`hmac` comparisons for ten UIDs.
- UID byte order, supported lengths and the HKDF info string's NUL byte.
- Required-block availability, partial captures, unknown bytes and hexadecimal
  read masks that retain all 64 bits.
- Full eight-byte material/variant IDs, unknown catalog/material values,
  JSON escaping and date validation.
- NaN/Infinity rejection, raw bytes, optional values and two UID aliases for
  one tray identity.
- A clearly synthetic secondary-color case; the six real fixtures are
  single-color examples.

The native parser suite also passed with undefined-behavior sanitization during
implementation. `BAMBU_TEST_SANITIZE=1 python3 tests/run_tests.py` reproduces
that check with a suitable host compiler.

## Inventory

```sh
python3 tests/run_storage_tests.py
```

This compiles the actual `src/Inventory.cpp` against ArduinoJson 7.4.2 and a
filesystem adapter, using a C++17 compiler with warnings treated as errors.
The adapter provides controllable file and directory failures.

The same 173 assertions also passed under undefined-behavior sanitization with
`BAMBU_TEST_SANITIZE=1 python3 tests/run_storage_tests.py`. That mode uses
`-O0` debug instrumentation; the ordinary host test uses `-O1`.

The 173 assertions cover normal persistence, repeat/opposite-tag deduplication,
different spools of the same product, provisional identity promotion, multiple
provisional imports, counter reconciliation after interrupted cleanup, failed
removals and restarts. They also exercise field provenance, block-aware null
updates, partial writes, write verification, failed rename, invalid records,
directory errors, quota accounting and a failed post-commit recount.

Ordinary startup and snapshot enumeration read filenames only when the
inventory has zero provisional UID files. A regression assertion verifies that
path performs zero JSON record reads.

## Bluetooth receiver

```sh
python3 -m unittest discover -s tests -p test_receiver.py -v
```

The tests use the same asynchronous receiver and output-writing functions used
by the Bleak client. They cover minimum-MTU fragmentation and UTF-8 boundaries,
empty inventories, lost notifications, lost ACKs, duplicate notifications,
timeouts, disconnects, checksum errors, duplicate spool IDs and atomic file
publication. An enumeration error before BEGIN is also rejected, preserving
the distinction between a failed export and an empty inventory.

The radio link and platform-specific Bluetooth permissions remain hardware
commissioning checks. Reconnecting requests a fresh complete snapshot.

## Evidence and next validation

`test-output.txt` contains the final successful native test output.
[`bench-checklist.md`](bench-checklist.md) gives the first on-device checks.
[`../examples/fixture-export.json`](../examples/fixture-export.json) contains
the six decoded fixture records for inspection and receiving-app development.
