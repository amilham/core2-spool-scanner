# Source provenance

The original 193 material-catalog entries in `lib/BambuCore/src/bambu_filaments.h`
and six NFC fixtures in `tests/fixtures/` originate from:

- Repository: https://github.com/amilham/flipper-bambu
- Commit: `ed4c133d93bbe389b6f254f2ed356a5b39479509`
- Catalog path: `plugin/bambu_filaments.h`
- Fixture paths: `test/data/*.nfc`
- Copyright attribution in upstream README: U-Zyn Chua
- License: GPL-3.0; the upstream license is retained in `LICENSE` beside this file.

The six fixtures remain byte-for-byte identical to this revision. The catalog
adds one documented Cyan alias, `A00-B08`, for 194 total Bambu entries. Its public
source evidence is linked in `docs/RELEASE-0.1.1.md` at the project root.

Field parsing in `BambuCore.cpp` adapts the field locations and helper behavior
from upstream `plugin/bambu.c` and `plugin/bambu_parser.h`. It uses a portable
structured JSON representation, successful-block masks, full eight-byte IDs,
finite float validation, tray IDs and UID fallback identities. It also preserves
raw block contents and separates uncertain interpretations into `experimental`.

The upstream catalog credits:
https://github.com/queengooborg/Bambu-Lab-RFID-Library

The HKDF parameters and additional tag fields follow:

- https://github.com/Bambu-Research-Group/RFID-Tag-Guide/blob/main/deriveKeys.py
- https://github.com/Bambu-Research-Group/RFID-Tag-Guide/blob/main/BambuLabRfid.md

`BambuKeys.cpp` implements SHA-256, HMAC and HKDF using portable C++; it does not
depend on Arduino or copy Flipper's reader. `tests/run_tests.py` independently
computes the expected Bambu HKDF output with Python `hashlib` and `hmac`.

The real fixtures contain unknown sector-trailer key bytes (`??`). The native
fixture loader marks a block readable only when all sixteen bytes are known.
Consequently, these fixtures validate data decoding and identity extraction;
their redacted trailers do not establish hardware authentication success.
