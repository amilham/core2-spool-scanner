# Release 0.1.1 — PLA Basic Cyan alternate tag ID

Historical release notes. Current release details are in
[RELEASE-0.2.0.md](RELEASE-0.2.0.md).

## Change

The color catalog now maps `A00-B08` to **Cyan**, product code **10603**.
The existing `A00-B8` entry continues to identify the same product. This is an
explicit documented alias. The captured variant ID, material ID, RGBA bytes,
raw blocks, and unique spool identity retain their original values.

Sources:

- [RFID library, pinned README](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/6ce13422f449ae83f035818ab29610a435551e39/README.md):
  PLA Basic Cyan is listed with both identifiers and product code 10603.
- [Independent Cyan tag dump](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/6ce13422f449ae83f035818ab29610a435551e39/PLA/PLA%20Basic/Cyan/0C9DB9DD/hf-mf-0C9DB9DD.nfc):
  block 1 contains `A00-B08` and `GFA00`; block 5 starts with `00 86 D6 FF`.
- [Bambu Studio filament catalog](https://github.com/bambulab/BambuStudio/blob/master/resources/profiles/BBL/filament/filaments_color_codes.json):
  PLA Basic Cyan, material GFA00, product 10603, RGBA `#0086D6FF`.

## Upgrade

The update uses the existing partition layout and preserves the inventory
region beginning at `0x610000`. After installation, rescan the Cyan spool.
The saved record receives the name and product code under its existing spool
ID. The inventory count stays the same. Existing storage opens normally;
formatting is reserved for deliberate setup or reset.

## Verification

- The full ESP32 Core2 release compiled successfully with the pinned platform
  and libraries. See `build-output-0.1.1.txt`. The application image is
  1,166,848 bytes; SHA-256:
  `72d6b028edbcc24af09b396f1205ee6108ec799308bd5b4ae23f0ef8c570f622`.
- The bootloader and partition images exactly match the 0.1.0 images. The
  installer retains the same validated flash ranges and offsets.
- The added observed-tag regression failed against 0.1.0 and passes with 0.1.1.
- All 35 portable decoder and key-derivation tests pass.
- Two local complete captures were decoded again using the updated
  production decoder. Cyan gains `color_name: Cyan` and `filament_code: 10603`;
  both records gain decoder version 0.1.1. All other decoder-produced fields,
  including every raw block and both spool identities, match the original
  export. The public regression corpus uses the upstream fixtures and a
  synthetic case covering the alternate Cyan identifier.
- The prior software validation remains recorded in `VALIDATION.md`.

## Hardware evidence from 0.1.0

Hardware validation confirmed a successful four-image ESP32 flash with hash
verification, firmware startup, and RFID2 initialization at address `0x28`,
register version `0x15`, storage setup, and correctly displayed spool scans.
Two complete 48-payload-block captures were exported through the supplied
receiver, demonstrating Core2-to-Mac Bluetooth transfer. The public fixture
corpus and validation logs preserve reproducible software evidence separately
from those local inventory captures.

This hardware evidence applies to 0.1.0. Installing the update and rescanning
Cyan provides the on-device confirmation for 0.1.1.
