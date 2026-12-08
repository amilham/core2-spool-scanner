# Release 0.2.0 — wireless updates and additional filament tags

Repository: [amilham/core2-spool-scanner](https://github.com/amilham/core2-spool-scanner).
Publication is being completed at [release v0.2.0](https://github.com/amilham/core2-spool-scanner/releases/tag/v0.2.0).
The planned download assets include `core2-update-0.2.0.zip` for Mac USB setup
and the companion, plus `bambu-core2-scanner-v0.2.0.zip` for the complete source.

## Included changes

- A versioned runtime catalog, independent of the application, with 199 initial exact matches. The five Type 2 matches include an RGBA qualifier; raw tag colors remain authoritative.
- Read-time catalog enrichment for saved spools and BLE exports. Catalog changes preserve raw captures, identities and scan counts.
- Two committed catalog slots with schema validation, SHA-256, readback verification and a preceding-copy/embedded fallback.
- One BLE service supporting the existing reliable inventory exporter, tag inspection, signed updates and registration. Mutations run on the main loop after bounded BLE callbacks.
- Physically opened update windows and first-pair fingerprint confirmation. The owner's locally generated P-256 key signs exact manifests containing hardware, version, payload size/hash and a fresh nonce.
- Firmware transfer into the inactive application slot; received-byte and flash-readback hashing; delayed OTA health confirmation; watchdog and rollback handling.
- Native ELEGOO CANVAS, TigerTag/TigerTag+ and OpenSpool Type 2 readers. Bambu Classic authentication and capture stay on their established path.
- Owner registration for any filament brand through a supported Type 2 sticker. Manufacturer serial, product/SKU, batch/lot and verification code have distinct fields.
- Explicit optional OpenSpool writing to a blank NTAG215/216, with UID checks, blank/capacity checks, staged NDEF activation and readback.
- A Mac menu, compatible exporter, configurable HTTPS feed and release-generation/publishing tools.

## Compatibility and data

The partition table remains identical to 0.1.1: 3 MiB app slots at 0x10000 and 0x310000, inventory filesystem beginning at 0x610000. The USB bootstrap retains saved inventory and NVS ownership. Routine inventory clearing is scoped to /spools and preserves catalogs/updater pairing.

Schema 1 Bambu records remain supported. Type 2 records use schema 2 and UID-based physical identity. A readable unknown sticker stays a pending candidate until registration. Incomplete native reads request a rescan and preserve the committed native record.

The native test corpus includes public recorded ELEGOO Grey, Red and Dark Blue PLA, SUNLU Roasted Chestnut TigerTag+, and basic TigerTag ELEGOO Grey. Their layouts/known values are described in TYPE2-PROVENANCE.md. Factory tag availability follows the specific product and seller.

## Validation evidence

The generated `validation-0.2.0.json` and `validation-0.2.0/` logs record the final source/build checks. Host tests exercise actual production C++ implementations with filesystem/RF/OTA adapters. Real P-256 and SHA-256 operations back the host update tests. Firmware builds against the exact dependencies pinned by platformio.ini.

Hardware validation of 0.1.0 demonstrated real Bambu scans and BLE export on a Core2. The 0.1.1 catalog correction passed its decoder and build checks. Physical Core2 validation of the new 0.2.0 BLE enrollment, Type 2 reader/writer and OTA recovery is the next commissioning step.

### Final automated results

| Check | Result |
| --- | --- |
| Bambu decoder/key cases | 35 passed |
| Type 2 decoder/encoder cases | 42 passed |
| Inventory integration | 173 assertions passed |
| Catalog/registration recovery | 70 checks passed |
| Actual RFID reader with RF adapter | 313 assertions passed |
| Update/ownership/OTA model | 1,048 assertions passed |
| Mac companion and receiver | 46 tests passed |
| USB installer | 21 tests passed |
| ESP32 release build | Passed; application 1,310,432 bytes |
| Bootloader and partition compatibility | Byte-for-byte identical to 0.1.1 |

Type 2 and update suites additionally passed UndefinedBehaviorSanitizer during implementation. The final archive includes the normal integrated release-gate logs. Application SHA-256: `c12169c659c740edf9caac26ce165c4e5b897c261edd2472673714dbb212b498`.

## Hardware commissioning sequence

1. Install the 0.2.0 USB bootstrap and confirm the saved count and original Bambu spools. Export and compare identities/counts with the existing backup.
2. Open SYNC > UPDATE, enroll the Mac, match the complete fingerprint and tap TRUST.
3. Transfer the included local catalog with --force. Confirm its receipt and unchanged physical scan counts. Later change a catalog version/name and confirm an existing record displays/exports the new name.
4. Read an ELEGOO CANVAS or SUNLU TigerTag spool, when available; compare fields to the physical label and retain the raw capture.
5. Register a blank NTAG215 sticker. Reboot/rescan and confirm owner details and separate identity for a second identical product. Exercise optional OpenSpool writing on a spare blank sticker and verify its rescan.
6. Transfer the included application over BLE with --force. Confirm reboot and trial_boot=false after health acceptance. Then commission interrupted transfers, power interruption around activation, and an intentionally unhealthy trial image on the physical device with USB recovery available.

## Hosted release feed

The companion defaults to the project's public feed:

https://github.com/amilham/core2-spool-scanner/releases/latest/download/feed.json

That URL becomes available when the release and its assets are published.
The companion's check/sync actions use the project default; an explicitly
configured HTTPS feed can override it. Release tools prepare checksummed assets
and support GitHub draft/public releases. See [companion.md](companion.md) for
the exact commands and configuration precedence.

The Mac signs each installation authorization. The HTTPS feed provides publisher/source authentication. The existing inventory-export access model is unchanged. Each firmware/catalog release includes the corresponding source and provenance.
