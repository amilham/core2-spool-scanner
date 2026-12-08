# Scanner companion and Bluetooth updates

The companion provides inventory export, tag inspection, owner enrollment,
spool registration, catalog updates, and application firmware updates. Install
a base firmware **0.2.0 or newer over USB once** to add the update service.
A scanner already running 0.2.0 can upgrade to 0.2.1 over Bluetooth. Later
application firmware and catalog releases use the same wireless service.

The Mac setup package installs the Python tools in
`~/Library/Application Support/BambuSpoolScanner/tools`. From the source
project, install the dependencies and run the same commands with:

```sh
python3 -m pip install -r tools/requirements.txt
python3 tools/spool_scanner.py --help
python3 tools/spool_scanner.py scan
python3 tools/spool_scanner.py status
python3 tools/spool_scanner.py export --output spools.json
```

Python 3.10 or newer is required. Bleak discovers the scanner by its BLE
service. On macOS, grant Bluetooth permission to the application running
Python when prompted. Multiple scanners require `--device NUMBER` or the full
platform identifier printed by `scan`. Each command accepts that option after
its name, for example `status --device 2`.

The existing `export_spools.py` receiver remains compatible with earlier
inventory firmware. An export commits its JSON file after the complete
snapshot passes count and checksum checks. Existing files require an explicit
`--force` to replace them.

## Enroll the owner computer

1. Open **Updates** on the Core2 to open its time-limited update window.
2. Run `python3 tools/spool_scanner.py enroll`.
3. Compare the complete SHA-256 fingerprint shown in Terminal with the
   fingerprint on the Core2. Confirm the matching fingerprint on the Core2.

The companion creates a P-256 private key at:

```text
~/Library/Application Support/BambuSpoolScanner/identity/owner-p256.pem
```

The identity directory uses mode `0700` and the key uses `0600` on macOS/POSIX.
The scanner retains the corresponding public key. Future updates use the
same local private key, so retain it when moving the companion to another
computer. `--key PATH` selects an existing key file. A matching owner key
authorizes a release for every scanner on which that key has been enrolled.

Enrollment requires a physical confirmation. Each later mutation requires
an open update window and an owner signature over the payload's kind, target
hardware, version, size, SHA-256, and current device nonce. The nonce changes
with connection/update-session changes and successful operations.

This signature represents **owner authorization**. The configured HTTPS feed
and its hosting account establish the release publisher. This version uses
HTTPS plus payload hashes for that distribution path; a separate publisher
signature is outside this release format.

## Inspect and register a spool

Present a tag to the scanner, then inspect its captured details:

```sh
python3 tools/spool_scanner.py inspect
python3 tools/spool_scanner.py inspect --output last-tag.json
```

Inspection returns the last tag read within 60 seconds. A Type 2 read returns
its full capture. Since 0.2.2, any other read that was saved, such as a Bambu Lab
factory tag, returns the saved spool record with `can_register: false`.

An unknown tag stays available as a registration candidate. Registration
associates user-supplied metadata with that Type 2 tag's UID and saves the spool in
the device inventory. You can register metadata for any filament brand using
a supported Type 2 tag, including a user-added blank NTAG215/216 sticker. The manufacturer
serial field is independent of the NFC chip UID.

For a guided registration, open Updates and run:

```sh
python3 tools/spool_scanner.py register
```

The companion asks for the brand, display name, material, and optional color,
weight, manufacturer serial, and batch. These prompts occur before connecting.
It then asks you to present the intended tag. The final inspection binds the
finished metadata to the fresh UID; keep that tag available until completion.

The same fields are available as command options:

```sh
python3 tools/spool_scanner.py register \
  --brand SUNLU --name "My blue PLA" --material PLA \
  --color '#3366AA' --color-name "My blue" --weight 1000 --diameter 1.75 \
  --serial "SERIAL-FROM-LABEL" --batch "BATCH-FROM-LABEL"
```

These values illustrate user metadata. Use the actual spool label or your own
inventory labels. Further options include `--sku`, `--verification-code`,
`--hotend-min`, and `--hotend-max`.

Add **`--write-tag`** explicitly to also write portable OpenSpool data to a
blank NTAG215/216 sticker. Keep the sticker on the reader through completion.
The firmware checks the tag's capacity and existing contents before writing.
Ordinary registration stores the association on the scanner.

For repeated work, provide a UTF-8 JSON object with `register --json FILE`:

```json
{
  "schema_version": 1,
  "brand": "SUNLU",
  "name": "My blue PLA",
  "material_type": "PLA",
  "color_name": "My blue",
  "color_rgba": "#3366AAFF",
  "nominal_weight_g": 1000,
  "diameter_mm": 1.75
}
```

The companion obtains `tag_uid` from the fresh inspection. An optional
`tag_uid` in the JSON must match that scan exactly. JSON requesting a tag
write also requires the command's explicit `--write-tag` flag.

## Install the bundled 0.2.1 application over Bluetooth

For a scanner already running 0.2.0 with its owner Mac paired, extract
`core2-update-0.2.1.zip`, tap **SYNC > UPDATE**, then run:

```sh
bash "$HOME/Downloads/core2-update-0.2.1/update-wirelessly.command"
```

The launcher checks that the existing companion is installed under
`~/Library/Application Support/BambuSpoolScanner`, verifies the complete package
against its release manifest, then sends the package's
`firmware/firmware.bin` with version `0.2.1`. It uses the locally installed
companion and owner key; the payload comes from the extracted ZIP. Hosted
feed access is independent of this transfer. The command requests a normal
upgrade, with equal-version and downgrade protections still active.

If the installed companion needs setup, use the package's `setup.command`
with the Core2 connected over USB. A first owner pairing requires matching
and approving the on-device fingerprint. Additional companion options can be
passed after the launcher name, for example `--device 2` when two scanners
are nearby.

Version 0.2.1 keeps the device awake during active Bluetooth connections,
open update/pairing windows, and trial-firmware health checks. See
[POWER.md](POWER.md) for the battery-idle policy and commissioning steps.

## Install a local catalog or firmware image

Open Updates on the Core2 before starting:

```sh
python3 tools/spool_scanner.py catalog --file data/catalog.json
python3 tools/spool_scanner.py firmware --file firmware.bin --version 0.2.1
```

For firmware, select the **application `firmware.bin`** from the compiled
release. Bluetooth OTA writes the inactive application slot. The update
service uses the existing partition layout and inventory area.

An equal version is skipped unless `--force` is supplied. Older firmware
requires `--allow-downgrade`. Catalog versions are opaque release identifiers;
a changed identifier selects a changed catalog. Publish a new identifier for
each changed catalog.

The sender adapts chunks to the negotiated MTU, with a 20-byte-value fallback.
It retries identical chunks after a lost acknowledgement and polls the status
characteristic before repeating a write. A disconnect starts a new session;
rerun the command to restart the transfer. Progress is measured in payload
bytes. The device's update window and inactivity timeout also bound transfers.

The companion reports **payload verified and committed** separately from
**startup confirmed**. Firmware startup confirmation requires reconnecting to
the scanner with the expected version, enrolled fingerprint, and completed
OTA trial health checks. Exit code `2` means upload was verified while
Bluetooth boot confirmation remains pending; check the Core2 screen or run
`status`. Exit code `1` reports an operation requiring attention, and `130`
reports user cancellation.

## Release feed and overrides

The companion defaults to the project's public release feed:

<https://github.com/amilham/core2-spool-scanner/releases/latest/download/feed.json>

Check or install available updates directly:

```sh
python3 tools/spool_scanner.py check
python3 tools/spool_scanner.py sync
```

The feed becomes available when its release assets are published. Feed
selection follows this order: `--feed HTTPS_URL`, the `BAMBU_SCANNER_FEED`
environment variable, a saved `feed_url` in `companion.json`, then the project
default above. This preserves an existing custom feed when updating the
companion. Each selected URL must use HTTPS.

To save a custom feed, run `python3 tools/spool_scanner.py configure --feed
HTTPS_URL`. The companion stores it in `companion.json` in its
application-support directory. The `--feed` option works for `check`, `sync`,
`catalog`, and `firmware`.

`check` compares installed and available versions. `sync` installs a changed
catalog first, then newer firmware. Files are downloaded through verified
HTTPS, bounded by size, and checked against the feed's SHA-256 before signing
or sending them. Redirects must retain HTTPS. A catalog payload's own version
must match its feed entry. Hardware must be `m5stack-core2-rfid2`.

## Catalog and release formats

A catalog contains `schema_version: 1`, an ASCII version identifier of 1–32
letters/digits/periods/underscores/hyphens, and up to 2,048 entries within 256 KiB.
Each entry has an exact `brand`, `material_id`, and `variant_id`; an optional
uppercase `color_rgba` qualifier uses `#RRGGBBAA`. An exact-color entry takes
precedence over a broad entry with the same other identifiers. Entries enrich
names while preserving decoded tag facts, identifiers, and scan counts.

Each entry supplies at least one of `color_name`, `filament_code`, or
`product_name`. Optional `source` records provenance. The companion validates
field limits and unique composite keys before sending the catalog.

A release feed contains:

```json
{
  "schema_version": 1,
  "hardware": "m5stack-core2-rfid2",
  "artifacts": {
    "catalog": {
      "version": "2026.11.1",
      "size": 12345,
      "sha256": "REPLACE_WITH_THE_GENERATED_64_CHARACTER_SHA256",
      "url": "https://example.invalid/releases/catalog-2026.11.1.json"
    }
  }
}
```

This template shows the structure; the release builder computes actual sizes
and hashes. A `firmware` entry has the same fields and a semantic version such
as `0.2.1`. The feed is bounded to 64 KiB, and application images to 3 MiB.

## Build and publish a release

From the source project:

```sh
python3 tools/release_tools.py build \
  --firmware .pio/build/core2/firmware.bin --firmware-version 0.2.1 \
  --catalog data/catalog.json \
  --base-url https://github.com/amilham/core2-spool-scanner/releases/download/v0.2.1 \
  --output release-0.2.1
```

This creates versioned payload files, `feed.json`, and release notes. For a
catalog-only release, supply `--catalog` and `--previous-feed OLD_FEED.json`
to retain the previous firmware entry. Choose a fresh output directory.

After authenticating to the project repository with GitHub CLI:

```sh
python3 tools/release_tools.py publish \
  --directory release-0.2.1 --repository amilham/core2-spool-scanner --tag v0.2.1 \
  --asset bambu-core2-scanner-v0.2.1.zip
```

Publishing uses GitHub CLI and creates a draft by default. Review and publish
that draft on GitHub, marking it as the latest release, or finalize it with:

```sh
gh release edit v0.2.1 --repo amilham/core2-spool-scanner --draft=false --latest
```

Adding `--publish` to the publisher command creates a live release and passes
`--latest` explicitly. This also makes a catalog-only release the destination
of `/releases/latest/download/feed.json` when its tag uses a different naming
scheme from firmware versions. Use a public repository or a public static
HTTPS host for this downloader. Private release APIs require an authentication
mechanism outside this companion.

The configured feed becomes usable once its assets are publicly readable over
HTTPS. Release generation uses public metadata and payloads;
owner keys stay on the individual owner computers.

## Validation and runtime scope

Native companion tests exercise minimum/negotiated MTUs, stale and lost ACKs,
identical-chunk retries, disconnection, owner-key permissions, signature
tampering, HTTPS restrictions, feed validation, atomic output, and registration
UID binding. Radio commissioning remains hardware-dependent.

```sh
python3 -m unittest discover -s tests -p 'test_companion.py' -v
python3 -m unittest discover -s tests -p 'test_receiver.py' -v
```

The supplied Mac requirements select cryptography 50.0.2 on Apple Silicon and
48.0.1 on Intel macOS, matching available binary wheels. The inventory receiver
also uses Bleak's Windows/Linux backends; the packaged setup/menu workflow
targets macOS.
