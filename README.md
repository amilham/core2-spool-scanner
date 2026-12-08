# Core2 Spool Scanner

Version **0.2.1** adds automatic display dimming and idle sleep on battery power. It retains wireless catalog/application updates, native Type 2 readers, and owner registration of filament stickers from 0.2.0.

A dedicated, solder-free handheld scanner for **M5Stack Core2 v1.3 (K010-V13)** and **M5Stack Unit RFID2 (U031-B)**. It boots into scanning, keeps a local inventory, and exports full spool records over Bluetooth Low Energy.

Project repository: [amilham/core2-spool-scanner](https://github.com/amilham/core2-spool-scanner).

The Bambu decoder originates from [amilham/flipper-bambu](https://github.com/amilham/flipper-bambu) at `ed4c133d93bbe389b6f254f2ed356a5b39479509`. Hardware validation of 0.1.0 demonstrated real Bambu scans and Bluetooth exports on the Core2. The 0.2.0 software baseline passed native tests, recorded real-tag fixtures, mocked reader/storage/BLE faults, and an ESP32 firmware build. See [0.2.1 release validation](docs/RELEASE-0.2.1.md) for the current software checks and physical sleep/wake commissioning status.

## Downloads

Firmware, the Mac installer, and independent catalog updates are available from [GitHub Releases](https://github.com/amilham/core2-spool-scanner/releases).

For [release v0.2.1](https://github.com/amilham/core2-spool-scanner/releases/tag/v0.2.1), choose:

- `core2-update-0.2.1.zip`: Mac USB installer, bundled Bluetooth update launcher, firmware images, and the companion menu.
- `bambu-core2-scanner-v0.2.1.zip`: complete firmware source, companion tools, tests, public fixtures, and provenance.
- `feed.json`: update metadata consumed by the companion. The feed points to versioned application and catalog payloads with their expected sizes and SHA-256 hashes.

Download and extract the complete Mac ZIP. A scanner running 0.2.0 with a paired Mac can use `update-wirelessly.command`; first installation or an older firmware version uses `setup.command` over USB. The package's `scanner.command` opens the companion menu. Building from source is covered below.

## Upgrade from 0.2.0 over Bluetooth

1. On the Core2, tap **SYNC > UPDATE**.
2. On the already paired Mac, run `update-wirelessly.command` from the extracted `core2-update-0.2.1` folder.
3. Keep the Core2 nearby while the companion uploads the included application, verifies it, and checks startup over Bluetooth.

The launcher verifies the package against its release manifest, then uses the included firmware file and installed companion. Release-feed publication is independent of this local transfer. It requests a normal upgrade to 0.2.1; the companion skips an already installed equal version.

For a first installation or an upgrade from 0.1.x, run the accompanying `setup.command` once over USB. The partition layout preserves saved spools, catalogs, and pairing data. After USB installation:

1. Tap **SYNC > UPDATE** on the Core2.
2. Run the package's `scanner.command`, choose **Pair this Mac**, compare all four fingerprint lines, and tap **TRUST** on the Core2.
3. Use the companion menu for export, catalog updates, firmware updates, tag inspection, and registration.

## Display dimming and battery sleep

The display dims after **30 seconds** of inactivity. On battery power, the
scanner sleeps after **180 seconds** of inactivity. USB power pauses automatic
sleep while allowing the display to dim.

Touching a dim display restores brightness; release that touch before selecting
an action. Tap **SLEEP** in the header or briefly click the **left physical power
button while awake** to request sleep. Release your finger, then tap the
touchscreen to wake into a clean Scan-screen boot. A long power-button hold
performs the hardware power-off action.

Active scanning, storage work, Bluetooth connections, owner/destructive
confirmations, and trial-firmware health checks keep the scanner awake. An
idle UPDATE window keeps automatic sleep paused; explicit Sleep can close that
window. Saved inventory, catalog, and owner pairing remain in flash.

See [power behavior and commissioning](docs/POWER.md) for sleep controls,
wake behavior, and the physical checks still required for this release.

## Remote updates

The catalog is a versioned JSON snapshot maintained independently of firmware. The embedded fallback has 199 exact definitions: 194 Bambu entries including Cyan `A00-B08`, plus five color-qualified native Type 2 fixture matches. The maintained snapshot in `data/catalog.json` adds five PLA Palette colors, TPU 75A Black (2.85 mm), and four TPU for AMS colors. See the [capture evidence and remaining gaps](docs/CATALOG-2026.12.07.1.md). Entries use exact brand/material/variant IDs with an optional exact RGBA qualifier; generic color guesses stay outside the catalog.

The Mac companion defaults to the project's [public update feed](https://github.com/amilham/core2-spool-scanner/releases/latest/download/feed.json), validates file size and SHA-256, and signs the exact update manifest with this Mac's locally generated P-256 owner key. The scanner accepts changes while its physical UPDATE window is open and verifies the signature, fresh session nonce, target hardware, size, and payload hash. Owner-key enrollment requires local fingerprint confirmation. The private key stays on the owner's computer.

Catalog activation keeps two committed copies with hashes and generations. A damaged or interrupted newer copy falls back to the preceding valid copy, then the embedded catalog. Enrichment happens when reading records, preserving original captures and physical scan counts.

Firmware arrives in the inactive 3 MiB application slot. The application delays Arduino's automatic OTA confirmation, supervises trial startup, and accepts a trial after healthy display/storage/catalog/BLE initialization and ten seconds of main-loop operation. An unhealthy trial triggers the rollback path. Physical power-loss/rollback tests are part of the commissioning checklist.

Choose **Check for updates**, then **Install catalog updates** or **Install firmware updates** in the companion menu to use the project feed. **Set the update-feed URL** selects an optional alternative HTTPS feed. Local catalog files work through **Install a local catalog file**. The source includes release generation and GitHub publishing tools; see [companion and publishing documentation](docs/companion.md).

## Filament support

| Spool/tag | Supported behavior |
| --- | --- |
| Bambu Lab MIFARE Classic | Existing authenticated reader, tray identity, raw blocks, temperatures, metadata, and runtime catalog enrichment. |
| ELEGOO CANVAS RFID | Native NTAG Type 2 decoder. Tested against three recorded PLA fixtures. Individual SKU/retail tags determine availability. |
| SUNLU with TigerTag/TigerTag+ | Native Type 2 decoder with material/brand registries. Tested against a real SUNLU Roasted Chestnut fixture. |
| Polymaker, 3D-Fuel Pro, and other owner-labeled rolls | Scan a sticker and register its details with the Mac. The UID associates that physical sticker with one saved spool. |
| Blank NTAG215/216 stickers | Optional explicit OpenSpool NDEF write after checking the same UID, supported memory, blank contents, and write/readback results. |
| Existing OpenSpool Type 2 tags | Read their NDEF JSON and retain supported extension fields. |

Factory NFC availability follows the specific product/tag. The reader identifies supported formats from memory contents. Unknown readable tags produce an inspectable candidate for registration. This release supports the existing RFID2 hardware and its ISO14443 Type A path.

## Registering a spool

Open the companion menu and choose **Register a spool with a sticker**. Enter brand, product/name and material, then any known color, mass, diameter, SKU, serial, batch or verification code. Tap **SYNC > UPDATE** on the Core2 and present the sticker when prompted. The registration binds to a capture from the preceding 60 seconds. A blank sticker can remain identified by its UID; choose the explicit portable-write option to store OpenSpool JSON on a blank NTAG215/216.

A sticker UID is the physical inventory key. Manufacturer serial, product/SKU, batch/lot and verification code have separate fields. Two identical rolls with different sticker UIDs remain separate records. Owner registration stays attached across rescans and catalog updates. Export the inventory to back up associations and original captured data.

## Hardware

| Part | Connection / purpose |
| --- | --- |
| M5Stack Core2 v1.3, K010-V13 | ESP32, 2-inch 320×240 touchscreen, battery, USB-C charging |
| M5Stack Unit RFID2, U031-B | WS1850S NFC reader, I2C address `0x28` |
| Included HY2.0-4P Grove cable | RFID2 to the Core2's red **Port A** |
| USB-C data cable | Core2 to the development computer for flashing and logs |

Connect the reader to Port A with the supplied cable. Firmware uses **SDA32 /
SCL33**, keeping the Core2's internal touch/power bus separate. It enables the
external power rail so the reader can operate from the Core2 battery.

The firmware targets the 16MB-flash Core2 board. M5Unified and M5GFX are pinned
to versions that include support for the newer Core2 LCD revision. See
[M5Stack's Core2 documentation](https://docs.m5stack.com/en/core/Core2_v1.3)
and [RFID2 documentation](https://docs.m5stack.com/en/unit/Unit_RFID2).

## Build and flash

### PlatformIO in VS Code

1. Install [VS Code](https://code.visualstudio.com/) and the
   [PlatformIO IDE extension](https://docs.platformio.org/en/latest/integration/ide/vscode.html).
2. Extract this project and open the folder containing `platformio.ini`.
3. Connect the Core2 over USB-C. Use **PlatformIO: Build**, then
   **PlatformIO: Upload**, selecting environment `core2` when prompted.
4. Open the serial monitor at **115200 baud** to see startup, reader and scan
   diagnostics.

### Command line

From this project's directory, on macOS or Linux:

```sh
python3 -m venv .venv
source .venv/bin/activate
python -m pip install platformio==6.2.0
pio run -e core2
pio device list
pio run -e core2 -t upload
pio device monitor -b 115200
```

On Windows, activate the environment with `.venv\Scripts\Activate.ps1` in
PowerShell. Use `python` where the system provides that executable name.

With multiple USB serial devices connected, specify the Core2's port:

```sh
pio run -e core2 -t upload --upload-port /dev/cu.usbserial-EXAMPLE
```

Choose the real port reported by `pio device list`. M5Stack's documentation
provides the CH9102 USB serial driver for systems that need it. A slower
`upload_speed = 115200` in `platformio.ini` can help with an unreliable USB link.

The application upload writes the bootloader, partition table and firmware.
Keep the included partition table when updating this project to retain the
inventory region. First-time storage setup happens through the scanner's
on-screen confirmation. A storage mount failure also enters recovery/setup;
existing data remains available for recovery until a confirmed format.

## First scan

1. Power the Core2. On the first-use storage screen, hold SETUP for three seconds, release, then confirm ERASE to initialize the storage area.
2. Present one Bambu spool tag close to the reader face. M5Stack specifies a
   reading distance below 20mm; start with the reader against the spool's tag
   location.
3. Hold the tag steady through the scan. The display reports the material,
   color, saved spool count and elapsed read time.
4. Remove the spool before scanning another. Holding a tag over the reader
   produces one capture; the Scan action lets you explicitly retry it.
5. Disconnect USB and repeat on battery power.

The reader authenticates with UID-derived keys and reads the three payload
blocks in each of sixteen MIFARE Classic sectors. Bambu reads leave sector trailer/key blocks outside the capture. Explicit owner-authorized sticker enrollment adds the optional Type 2 write path described below.
Each capture has an approximately four-second read budget plus bounded cleanup, individual protocol timeouts and
an explicit valid-block mask. Successful short reads retain their available
data and show partial status.

## Inventory behavior

The following tray-ID and block-provenance rules describe Bambu captures. Type 2 tags use `UID_<uppercase UID>` for physical identity and retain `raw_pages`, `raw_system_pages`, and their capture status. Owner registration remains attached to that UID across rescans.

- A valid 16-byte tray ID becomes `spool_id`, represented as 32 uppercase hex
  characters. This lets tags on opposite faces of a spool share one record.
- `tag_uids` retains the hardware UID aliases that have actually been scanned.
- Repeated scans update a saved spool. Separate tray IDs retain separate
  records, including spools with identical filament/color variants.
- A partial capture with the required material blocks can use a provisional
  `UID_...` identity. A later complete identity read promotes that record.
- The scanner saves each record before reporting success. Temporary-file
  writes and a final rename protect the previous saved record during updates.
- The inventory survives restart and export. The current firmware limit is
  **1,000 unique spools**. To start a new inventory, open SYNC > SETTINGS, hold CLEAR for three seconds, release, then confirm ERASE. Catalogs and updater pairing are preserved. Cancel returns to the saved inventory.
- Optional fields from earlier captures can enrich later partial captures.
  `raw_blocks`, `block_read_mask`, `raw_blocks_uid`, and `capture_complete`
  always describe the latest saved capture. `metadata_sources` preserves the
  source block and tag UID for decoded values retained from an earlier capture.
  A freshly read field replaces its previous interpretation, including an
  unavailable/invalid decoded value. `observed_complete_once` records whether
  an earlier capture read all 48 payload blocks.

## Bluetooth export

The included Python receiver works through Bleak's macOS, Windows and Linux
Bluetooth backends. It discovers the scanner by its custom BLE service UUID
and writes the exported spool records into a JSON array. The receiving device
connects through the application; this protocol uses GATT characteristics.

Install the receiver dependency in the same Python environment:

```sh
python -m pip install -r tools/requirements.txt
python tools/export_spools.py --output spools.json
```

Follow [the Bluetooth protocol and receiver guide](docs/bluetooth-protocol.md)
for the export command and device selection. The scanner's Sync view shows
connection/export status. Leave it powered and within Bluetooth range until
the client confirms the output file.

The transfer uses small-MTU-compatible chunks, sequence numbers,
acknowledgments, retries, and a final count/checksum. The receiver commits its
JSON output after it has validated the complete batch. The scanner retains its
inventory for another export or a later session.

This custom service can also be consumed by a mobile or desktop application.
The protocol documentation provides characteristic UUIDs, commands, framing
and validation rules for that integration.

## Exported data

| JSON field | Meaning |
| --- | --- |
| `schema_version`, `decoder_version` | Schema 1 for Bambu, schema 2 for Type 2; decoder release 0.2.0 for new scans |
| `spool_id`, `tray_id`, `identity_source` | Bambu tray identity or tag-UID identity; Type 2 always uses the UID |
| `tag_uids` | Observed NFC hardware identifiers |
| `tag_uid`, `transport`, `format` | Type 2 UID, NFC transport, and recognized format |
| `material_id`, `variant_id` | Complete eight-byte text fields for Bambu; format-specific stable IDs for Type 2 |
| `material_type`, `detailed_type` | Material family and readable variant name |
| `color_name`, `filament_code` | Product catalog enrichment, nullable for unknown variants |
| `color_rgba` | Primary tag color as `#RRGGBBAA` |
| `color_count`, `secondary_color_rgba` | Recognized block-16 color metadata; nullable when unavailable |
| `nominal_weight_g`, `diameter_mm` | Tag's starting filament mass and filament diameter |
| `remaining_weight_g` | Reserved as `null` for a separately measured/tracked value |
| `production_date`, `production_date_raw` | Bambu date/text with unspecified timezone; TigerTag timestamp in UTC; unresolved dates remain null |
| `production_code` | Original production/batch text, preserving its varying formats |
| `manufacturer_serial`, `manufacturer_sku`, `batch`, `verification_code` | Separate Type 2 or owner-provided product identifiers |
| `drying_temperature_c`, `drying_hours` | Drying parameters, where supported by the tag format |
| `hotend_min_c`, `hotend_max_c` | Hotend temperature range, where supported by the tag format |
| `experimental` | Tentative nozzle/width/length interpretations with raw values/provenance |
| `raw_blocks`, `block_read_mask` | Read payload bytes and explicit availability information |
| `raw_pages`, `raw_system_pages`, `raw_cc`, `raw_version` | Type 2 payload and system-page capture provenance |
| `capture_complete` | All Bambu data blocks or the bounded Type 2 user pages were read in this capture |
| `scan_count`, `observed_complete_once`, `raw_blocks_uid` | Inventory bookkeeping and capture provenance |
| `metadata_sources` | Original block bytes and tag UID behind retained decoded fields |
| `merged_provisionals`, `retained_provisional_ids` | Promotion recovery bookkeeping; retained files already represented by a canonical record |

The catalog can provide familiar product/color names when a variant matches.
Unknown variants retain their original IDs, material strings and color bytes.
Bambu tray IDs identify spools; Type 2 tag UIDs identify individual physical
stickers. Production codes remain separate because their formats vary.

Several physical-property interpretations are tentative in the source
research. For example, the legacy width calculation varies implausibly across
the real fixtures. Those values stay under `experimental`; consumers should
use their own validation before assigning a physical meaning. Raw bytes allow
later decoding improvements without repeating every scan.

A historical 0.1.0 decoded example containing all six upstream fixture spools is available at
[`examples/fixture-export.json`](examples/fixture-export.json). These are public
regression samples; device inventory exports also include save/scan metadata.

## Tests and project layout

Run the checks from the project directory:

```sh
python tests/run_tests.py
python tests/run_storage_tests.py
python tests/run_catalog_tests.py
python tests/run_type2_tests.py
python tests/run_type2_reader_tests.py
python tests/run_update_tests.py
python tests/run_power_tests.py
python tests/run_sleep_tests.py
python -m unittest discover -s tests -p "test_*.py"
pio run -e core2
```

The storage test requires the ArduinoJson headers downloaded by PlatformIO.
A C++17 host compiler (`g++` or `clang++`) is required for native C++ tests.
The exact validation results for this package are recorded in
[release validation](docs/RELEASE-0.2.1.md). The six Bambu fixtures come from the
pinned public Flipper repository; five Type 2 fixtures come from the pinned public
OpenRFID repository. Native tests invoke this project's production decoder and
key-derivation implementation. Storage tests invoke the production inventory
class with a host filesystem adapter. Bluetooth receiver tests exercise framing
and damaged/interrupted transfers.

| Location | Purpose |
| --- | --- |
| `src/main.cpp` | Touch UI and scan/save/export orchestration |
| `src/TagReader.cpp` | RFID2 acquisition, authentication and read timeouts |
| `lib/BambuCore/src/` | Portable decoder, catalog, key derivation |
| `lib/Type2Tags/src/` | ELEGOO, TigerTag, OpenSpool decoders and NDEF encoder |
| `lib/ScannerPower/src/`, `src/ScannerSleep.cpp` | Portable inactivity policy and Core2 deep-sleep entry |
| `src/Inventory.cpp` | LittleFS persistence and deduplication |
| `src/BleExporter.cpp` | BLE service and reliable transfer state machine |
| `src/UpdateManager.cpp`, `src/CatalogManager.cpp` | Signed update handling and persistent runtime catalog |
| `tools/scanner_menu.py`, `tools/spool_scanner.py` | Companion menu, updates, pairing and tag registration |
| `tools/export_spools.py` | Desktop Bluetooth receiver |
| `tests/` | Native regression and receiver tests |
| `docs/` | Protocol, hardware commissioning and validation details |

For future development, extend the portable decoder first, add a representative
fixture, and run the native regression tests. The display and receiving
application can then consume the same versioned record schema.

## Enclosure

Validate scans with the modules connected by their stock Grove cable first.
Then design a printed carrier around the Core2 and RFID2, with the reader face
near the outer surface, room for the connector bends, and access to USB-C and
the power/reset buttons. Check scan reliability through the actual printed
wall before settling its thickness. Core2 is 54×54×16.5mm; RFID2 is
48×24×8mm according to their manufacturer specifications.

## License and sources

GPL-3.0-only. Original Flipper decoder credit: U-Zyn Chua; source fork:
`amilham/flipper-bambu`. The catalog retains its original source credit, with a
documented Cyan variant alias added by this project. Public regression fixtures
retain their upstream licenses and provenance. Full source and dependency links are in
[THIRD_PARTY.md](THIRD_PARTY.md), with the license in [LICENSE](LICENSE).
