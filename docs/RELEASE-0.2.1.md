# Release 0.2.1 — display dimming and battery sleep

Repository: [amilham/core2-spool-scanner](https://github.com/amilham/core2-spool-scanner).
The release is being prepared for
[v0.2.1](https://github.com/amilham/core2-spool-scanner/releases/tag/v0.2.1).
Public availability remains pending publication of the release and its assets.

## Included changes

- Display dimming after 30 seconds of inactivity.
- Battery idle sleep after 180 seconds, with USB power pausing automatic sleep.
- Checked power-status reads and fresh USB checks after touch preflight and
  immediately before sleep. USB insertion or unreadable power status pauses
  automatic sleep, including during shutdown.
- Activity and busy-state handling for scanning, storage, Bluetooth connections,
  exports, registration, owner/destructive confirmations, update windows, and
  trial-firmware health checks.
- A brightness-restoring touch is consumed through release before another UI
  action is accepted.
- A visible **SLEEP** header button and a short left power-button click while
  awake request sleep. Requests wait for finger release. An explicit request
  can close an idle UPDATE window.
- Touchscreen wake performs a clean boot into Scan, preserving saved inventory,
  catalog snapshots, and owner pairing. A long power-button hold keeps its
  hardware power-off behavior.
- ESP32 deep sleep with GPIO39 touchscreen wake, LCD/backlight sleep, checked
  RFID2 RF/software shutdown, and external boost disabled. USB can continue
  supplying voltage at Grove; reader RF shutdown applies in that case too.
- A Mac `update-wirelessly.command` launcher that sends the bundled 0.2.1
  application through the existing installed companion and owner pairing,
  after validating the package against its release manifest.

The native tag readers, inventory identity rules, catalog enrichment, registration,
and signed update protocol introduced in [0.2.0](RELEASE-0.2.0.md) remain the
baseline. [POWER.md](POWER.md) describes the inactivity policy and hardware
commissioning checks.

## Upgrade

For a scanner running 0.2.0 with a paired Mac:

1. Extract the complete `core2-update-0.2.1.zip` package.
2. Tap **SYNC > UPDATE** on the Core2.
3. Run `update-wirelessly.command` from the extracted folder.
4. Wait for the companion to verify the upload and confirm startup over
   Bluetooth. A successful upload with pending boot confirmation is reported
   separately; use the Core2 screen and the companion's `status` command to
   finish checking it.

This path uses the local firmware file and can run before the public feed is
published. It asks for a normal 0.2.1 upgrade, preserving the companion's equal-
version and downgrade checks. USB `setup.command` remains the route for first
installation, older 0.1.x firmware, or recovery.

The release keeps the existing 16 MB flash partition layout and inventory area.
Saved spools, owner registration, catalog snapshots, and pairing data remain in
their existing stores.

## Release assets

| Asset | Purpose |
| --- | --- |
| `core2-update-0.2.1.zip` | Mac USB installer, offline Bluetooth update launcher, companion, firmware, and source bundle. |
| `bambu-core2-scanner-v0.2.1.zip` | Complete firmware/companion source, tests, public regression fixtures, and license provenance. |
| `firmware-0.2.1.bin` | Application image for signed Bluetooth OTA. |
| `feed.json` | Versioned payload metadata for the companion's public update feed. |

The project feed remains:

https://github.com/amilham/core2-spool-scanner/releases/latest/download/feed.json

## Validation results

The integrated ESP32 Core2 application compiled and linked successfully with the
project's pinned dependencies. The following host suites passed against the
release source:

| Check | Result |
| --- | --- |
| Bambu decoder and key derivation | 35 tests passed |
| Type 2 decoder/encoder | 42 named cases passed |
| Inventory integration | 173 assertions passed |
| Catalog and registration | 70 checks passed |
| Actual TagReader with mocked RF transport | 330 assertions passed |
| Update, ownership, and OTA model | 1,048 checks passed |
| Portable power policy | 24 scenarios / 127 checks passed |
| Core2 sleep helper with mocked hardware | 76 checks passed |
| Mac companion and inventory receiver | 46 tests passed |
| USB installer | 21 tests passed |
| ESP32 Core2 release build | Passed; application 1,323,824 bytes |
| Bootloader and partition images | Byte-for-byte identical to 0.2.0 |

The power policy, sleep helper, and reader suites also passed with
UndefinedBehaviorSanitizer. Power checks cover timer thresholds and wraparound,
USB/busy transitions, touch consumption, and explicit sleep policy. Sleep/reader
checks cover bounded touch-release waits, failed wake arming, late Bluetooth
activity, reader/rail faults, fresh touches during shutdown, and recovery.
USB coverage includes a fully charged USB-powered device, failed/unsupported
power-status reads, USB arrival after preflight, and USB arrival or status-read
failure immediately before sleep. Explicit manual sleep remains available on
USB. Late automatic-sleep refusal restores the display and external output,
then restarts the application to restore Bluetooth and reader state.

Application SHA-256:

```text
9e2426c66447a0ec2b8ab541db96263b61e1cc366896813ecf423c7b4109d365
```

The historical [0.2.0 record](RELEASE-0.2.0.md) preserves that release's results.

Physical sleep/wake, reader recovery, charging behavior, and battery-current
measurement remain commissioning tasks. Build and host-test results establish
software validation; physical power behavior requires the assembled hardware.
Battery-life estimates require those measurements.
