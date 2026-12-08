# Source provenance and licenses

The [Core2 Spool Scanner project](https://github.com/amilham/core2-spool-scanner)
is distributed under GPL-3.0-only. The full license is in
`LICENSE`. The Bluetooth receiver, tests and build instructions are included as
source alongside the firmware.

## Bambu decoder, catalog and regression fixtures

- Repository: https://github.com/amilham/flipper-bambu
- Exact source commit: `ed4c133d93bbe389b6f254f2ed356a5b39479509`
- Upstream credit: U-Zyn Chua, https://uzyn.com
- License stated by the repository: GPL-3.0.
- Inputs: `plugin/bambu.c`, `plugin/bambu_parser.h`,
  `plugin/bambu_filaments.h`, and the six `test/data/*.nfc` fixtures.
- The original catalog credits
  https://github.com/queengooborg/Bambu-Lab-RFID-Library.

The port separates raw tag acquisition from decoding and JSON serialization,
uses complete eight-byte identifiers, adds read-validity flags and spool
identity, preserves unknown values, and gives uncertain field interpretations
an explicit `experimental` location. The catalog entries retain their source
credit. The original 193-entry catalog is extended with the documented
`A00-B08` Cyan alias, giving 194 Bambu entries. Its independent public tag and
catalog references are recorded in [the 0.1.1 release notes](docs/RELEASE-0.1.1.md).
Test dumps contain public sample spool identifiers from the pinned repository.
`examples/fixture-export.json` is a historical decoded export of those same six
public fixtures.

## Tag format and key derivation

- Field research:
  https://github.com/Bambu-Research-Group/RFID-Tag-Guide/blob/main/BambuLabRfid.md
- Key derivation reference:
  https://github.com/Bambu-Research-Group/RFID-Tag-Guide/blob/main/deriveKeys.py
- HKDF specification: https://www.rfc-editor.org/rfc/rfc5869

The portable implementation uses HKDF-SHA256 with UID bytes as input key
material, the research project's published 16-byte salt, and the seven-byte
info string `RFID-A` followed by a NUL. It expands 96 bytes into sixteen
six-byte sector A keys. Tests compare the production implementation with an
independent Python `hashlib`/`hmac` implementation.

## Build dependencies

Exact versions and revisions are pinned in `platformio.ini`. PlatformIO fetches
the corresponding dependency sources during the build. Each dependency retains
its own upstream license:

| Dependency | Upstream |
| --- | --- |
| Arduino-ESP32 / ESP-IDF | https://github.com/espressif/arduino-esp32 |
| M5Unified | https://github.com/m5stack/M5Unified |
| M5GFX | https://github.com/m5stack/M5GFX |
| MFRC522_I2C | https://github.com/kkloesener/MFRC522_I2C |
| NimBLE-Arduino | https://github.com/h2zero/NimBLE-Arduino |
| ArduinoJson | https://github.com/bblanchon/ArduinoJson |
| Bleak (desktop receiver) | https://github.com/hbldh/bleak |
| cryptography (companion signing) | https://github.com/pyca/cryptography |

## Hardware references

- Core2 v1.3: https://docs.m5stack.com/en/core/Core2_v1.3
- Unit RFID2: https://docs.m5stack.com/en/unit/Unit_RFID2
- Reader API/examples:
  https://docs.m5stack.com/en/arduino/projects/unit/unit_rfid
- PlatformIO board:
  https://docs.platformio.org/en/latest/boards/espressif32/m5stack-core2.html

This is a community project. Compatibility and decoded field meanings follow
the referenced public implementations and require checking against the
physical tags being used.

## Type 2 formats, registries and fixtures (0.2.0)

The Type 2 decoder and RF acquisition/writer code are implemented in this project.
Five public real-tag fixtures come from
[OpenRFID](https://github.com/suchmememanyskill/OpenRFID/tree/a13bc9e181374e182f61db4e69abf9fa1786cc29)
at `a13bc9e181374e182f61db4e69abf9fa1786cc29`, recorded in
[TYPE2-PROVENANCE.md](docs/TYPE2-PROVENANCE.md). The fixture license is included under
`vendor/type2/`. The [TigerTag registry](https://github.com/TigerTag-Project/TigerTag-RFID-Guide/tree/ef799d7e29edc2537379d661a123a10f37b41e46)
is pinned to `ef799d7e29edc2537379d661a123a10f37b41e46`; brand/material tables retain
their CC0 sources and license notices. The protocol documentation is CC-BY-4.0,
with attribution to TigerSystem, 2025–2026. ELEGOO and OpenSpool layouts follow their original protocol
publications linked from that provenance document. Owner-provided inventory exports
are excluded from the distributed regression fixtures.

The companion uses [cryptography](https://github.com/pyca/cryptography) for local
P-256 keys and ECDSA signatures. Device verification uses the pinned ESP32 SDK's
mbedTLS implementation. Python dependencies and platform markers are pinned in
`tools/requirements.txt`; their sources and license notices are distributed by pip.
