# Filament catalog 2026.12.07.1

This catalog adds ten Bambu Lab mappings to the 199 definitions bundled with firmware 0.2.1. The runtime snapshot contains 204 Bambu entries and five third-party entries. Install it from **Install catalog updates** on the paired Mac while **SYNC > UPDATE** is open on the Core2.

## Verified tag mappings

For each row, block 1 of a public capture supplies the full variant and material IDs. Block 5 supplies RGBA and diameter. The English name and five-digit filament code come from the matching Bambu Studio record. Each catalog entry links to its capture. [Bambu Studio color definitions](https://github.com/bambulab/BambuStudio/blob/2273faba1db5df289d62bb06884547c632bb9768/resources/profiles/BBL/filament/filaments_color_codes.json)

| Material ID | Full variant ID | Color | Filament code | Captured RGBA | Diameter | Tag evidence |
| --- | --- | --- | --- | --- | --- | --- |
| GFA20 | A20-B00 | Cyan | 18600 | #0090DAFF | 1.75 mm | [capture 1](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/d27781108dc077a0a47cf633babe89f0593a027c/PLA/PLA%20Palette/Cyan/2ED31CBD/hf-mf-2ED31CBD.nfc) |
| GFA20 | A20-K00 | Key | 18101 | #000000FF | 1.75 mm | [capture 1](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/d27781108dc077a0a47cf633babe89f0593a027c/PLA/PLA%20Palette/Magenta/7A8833BD/hf-mf-7A8833BD.nfc) |
| GFA20 | A20-R00 | Magenta | 18200 | #E24585FF | 1.75 mm | [capture 1](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/d27781108dc077a0a47cf633babe89f0593a027c/PLA/PLA%20Palette/Magenta/8A5FCCC2/hf-mf-8A5FCCC2.nfc) |
| GFA20 | A20-W00 | White | 18100 | #FFFFFFFF | 1.75 mm | [capture 1](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/d27781108dc077a0a47cf633babe89f0593a027c/PLA/PLA%20Palette/White/1413BA10/hf-mf-1413BA10.nfc) |
| GFA20 | A20-Y00 | Yellow | 18400 | #FCE300FF | 1.75 mm | [capture 1](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/d27781108dc077a0a47cf633babe89f0593a027c/PLA/PLA%20Palette/Yellow/D499F90F/hf-mf-D499F90F.nfc) |
| GFU02 | U02-G0 | Neon Green | 53500 | #90FF1AFF | 1.75 mm | [capture 1](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/d27781108dc077a0a47cf633babe89f0593a027c/TPU/TPU%20for%20AMS/Neon%20Green/3AAA40FE/hf-mf-3AAA40FE.nfc) |
| GFU02 | U02-R0 | Red | 53200 | #ED0000FF | 1.75 mm | [capture 1](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/d27781108dc077a0a47cf633babe89f0593a027c/TPU/TPU%20for%20AMS/Red/27BE7B2D/hf-mf-27BE7B2D.nfc) |
| GFU02 | U02-W0 | White | 53100 | #FFFFFFFF | 1.75 mm | [capture 1](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/d27781108dc077a0a47cf633babe89f0593a027c/TPU/TPU%20for%20AMS/White/768EEACA/hf-mf-768EEACA.nfc) |
| GFU02 | U02-Y0 | Yellow | 53400 | #F9EF41FF | 1.75 mm | [capture 1](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/d27781108dc077a0a47cf633babe89f0593a027c/TPU/TPU%20for%20AMS/Yellow/2AD179E9/hf-mf-2AD179E9.nfc) |
| GFU06 | U06-K00 | Black | 56100 | #000000FF | 2.85 mm | [capture 1](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/d27781108dc077a0a47cf633babe89f0593a027c/TPU/TPU%2075A%20%282.85mm%29/Black/0AEDADBC/hf-mf-0AEDADBC.nfc), [capture 2](https://github.com/queengooborg/Bambu-Lab-RFID-Library/blob/d27781108dc077a0a47cf633babe89f0593a027c/TPU/TPU%2075A%20%282.85mm%29/Black/1A0279B9/hf-mf-1A0279B9.nfc) |

The library files one Palette capture under Magenta. Its block 1 contains `A20-K00` and `GFA20`, and block 5 starts with `00 00 00 FF`. Those bytes match Bambu Studio’s Key (18101). The Magenta capture has `A20-R00` and `E2 45 85 FF`. Both TPU 75A Black captures encode 2.85 mm.

## Saved scans

A host replay decoded the eleven linked captures with the release decoder and saved each once through the production inventory code. Before installation, the display model returned the tag hex and the export callback returned a null color name. After installation, both returned the expected name, including after reopening the inventory and catalog. Export retained the raw blocks, UID aliases, capture mask, diameter, spool identity, and scan count. The stored record matched its pre-update bytes. Physical screen and Bluetooth confirmation still require a paired scanner.

## Pending tag evidence

The following variant spellings combine the Bambu Studio material prefix and color suffix. The published SKU, swatch, or a catalog generated from the same Studio file cannot establish which complete string a spool carries. These candidates are excluded from the runtime catalog. The public RFID library and the December 8 UTC BambuMan snapshot supplied no matching capture for these rows. [RFID library](https://github.com/queengooborg/Bambu-Lab-RFID-Library/tree/d27781108dc077a0a47cf633babe89f0593a027c) · [BambuMan capture database](https://bambuman.ee/downloads)

| Material | Labeled color | Filament code | Inferred variant |
| --- | --- | --- | --- |
| TPU 90A (GFU03) | Black | 51103 | U03-K0 |
| TPU 90A (GFU03) | White | 51105 | U03-W1 |
| TPU 90A (GFU03) | Quicksilver | 51106 | U03-D0 |
| TPU 90A (GFU03) | Crystal Blue | 51601 | U03-B1 |
| TPU 90A (GFU03) | Grape Jelly | 51700 | U03-P1 |
| TPU 90A (GFU03) | Cocoa Brown | 51800 | U03-N0 |
| TPU 90A (GFU03) | Frozen | 51900 | U03-M0 |
| TPU 90A (GFU03) | Blaze | 51901 | U03-M1 |
| TPU 85A (GFU04) | Black | 51107 | U04-K0 |
| TPU 85A (GFU04) | Rose Beige/Flesh | 51201 | U04-P0 |
| TPU 85A (GFU04) | Neon Orange | 51305 | U04-A1 |
| TPU 85A (GFU04) | Light Cyan | 51500 | U04-G0 |
| TPU 85A (GFU04) | Lime Green | 51501 | U04-G1 |
| TPU 75A (2.85mm) (GFU06) | Red | 56200 | U06-R00 |
| TPU 75A (2.85mm) (GFU06) | Mandarin Orange | 56300 | U06-A00 |
| TPU 75A (2.85mm) (GFU06) | Lemon Yellow | 56400 | U06-Y00 |
| TPU 75A (2.85mm) (GFU06) | Dark Ivory | 56401 | U06-Y01 |
| TPU 75A (2.85mm) (GFU06) | Dark Green | 56500 | U06-G00 |
| TPU 75A (2.85mm) (GFU06) | Grass Green | 56501 | U06-G01 |
| TPU 75A (2.85mm) (GFU06) | Cyan | 56600 | U06-B00 |
| TPU 75A (2.85mm) (GFU06) | Purple | 56700 | U06-P00 |
| TPU 75A (2.85mm) (GFU06) | Pink | 56701 | U06-P01 |

For any pending color, supply the spool label’s name and five-digit code plus only `material_id`, `variant_id`, `color_rgba`, and `diameter_mm` from its export. For a multicolor spool include `color_count` and `secondary_color_rgba` if present. To investigate a mismatch, the individual `raw_blocks[1]` and `raw_blocks[5]` values can confirm the text and color/diameter bytes. Keep the full inventory export, spool identities, and Mac pairing key private.
