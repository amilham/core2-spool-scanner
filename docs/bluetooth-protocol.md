# Bluetooth export and Python receiver

The scanner advertises **Bambu Spool Scanner** while its application is running.
The computer connects directly to its Bluetooth Low Energy GATT service. The
receiver discovers that service, subscribes to notifications, and requests a
snapshot. The scanner retains its inventory after every export.

Version 1 uses an unbonded application connection. Run the receiver to connect;
Bluetooth Settings pairing and a Bluetooth serial port are unnecessary. Nearby
clients with this protocol can read the inventory while the scanner is running.
Powering the scanner off stops advertising. One client connects at a time.

## Export from a computer

The receiver uses Bleak's macOS, Windows, and Linux backends. Use Python **3.10
or newer** and a Bluetooth LE adapter available to the operating system. A phone
application can implement the same GATT protocol described below.

On **macOS or Linux**, in a terminal from the project folder:

```sh
python3 -m venv .venv
source .venv/bin/activate
python -m pip install -r tools/requirements.txt
python tools/export_spools.py --output spools.json
```

On **Windows**, the virtual environment's Python can be called directly:

```powershell
py -3 -m venv .venv
.venv\Scripts\python.exe -m pip install -r tools\requirements.txt
.venv\Scripts\python.exe tools\export_spools.py --output spools.json
```

Enable Bluetooth. On macOS, grant the terminal application's Bluetooth
permission when prompted; this is also managed in **System Settings → Privacy &
Security → Bluetooth**. Linux uses BlueZ through the system D-Bus service. The
scanner can be powered by its battery or USB during export. Scanning and
inventory mutations pause during the snapshot transfer.

The resulting file is a JSON array of complete saved inventory objects, including
decoded filament fields, spool IDs, observed tag UIDs, scan metadata, and raw block
data. The receiver preserves every object field. Interpretation of those fields
belongs to the inventory format; this transport treats each object as opaque JSON
apart from validating its `spool_id`.

```sh
# Find scanners and their platform device identifiers.
python tools/export_spools.py --scan

# Choose one when multiple scanners are nearby. A full displayed identifier is
# preferable to a number when the set of nearby devices may change.
python tools/export_spools.py --device 1 --output shelf-a.json

# List spool IDs, with the same complete-transfer validation.
python tools/export_spools.py --list

# Explicitly replace a previously exported snapshot.
python tools/export_spools.py --output spools.json --force
```

Without `--output`, a full export creates `spools-YYYYMMDD-HHMMSS.json` in the
current directory. `--list` prints IDs after validation, or writes an array of
`{"spool_id":"..."}` objects when paired with `--output`. Discovery uses the
service UUID. The `--device` identifier is copied from discovery; macOS supplies
a machine-local UUID, and the other backends generally supply a Bluetooth
address. The receiver always connects using the discovered device object.

The receiver validates the final record count, byte count, and CRC32 before
creating its output. It writes a temporary file beside the destination, flushes
it, and atomically publishes the complete file. Existing paths are preserved
unless `--force` is supplied. An interrupted export leaves the previous output
intact; reconnect and request a fresh snapshot to retry.

## GATT service

| Item | UUID | Properties |
| --- | --- | --- |
| Inventory service | `40e15a10-60a2-4b73-9e10-cd781f3c7ad0` | Advertised |
| Control | `40e15a11-60a2-4b73-9e10-cd781f3c7ad0` | Write with response |
| Data | `40e15a12-60a2-4b73-9e10-cd781f3c7ad0` | Notify |

The full device name is carried in the advertising scan response. GATT uses the
ordinary notification subscription descriptor. The firmware requests MTU 247;
fragmentation also works with the minimum MTU 23, whose ATT value limit is
20 bytes. Each notification carries at most 244 bytes.

## Control writes

All multibyte integers are unsigned, little endian. Every control write starts
with magic/version byte **`0xB1`**, an operation byte, and a nonzero 32-bit
**transfer ID** selected randomly by the client.

| Operation | Value | Length | Remaining bytes |
| --- | --- | --- | --- |
| Export full inventory | `0x01` | 6 | None |
| List spool IDs | `0x02` | 6 | None |
| Acknowledge notification | `0x03` | 10 | 32-bit sequence number at offset 6 |
| Cancel current transfer | `0x04` | 6 | None |

Subscribe before sending Export or List. Use writes with response and keep them
serialized. A repeated start for the active transfer is idempotent and retries
the pending notification; it keeps the original snapshot. A different start
during an active transfer is ignored. A completed transfer ID remains reserved
until disconnect. Start another export with a fresh random ID.

The service supports listing and exporting. Inventory erasure is a local device
operation, outside this service.

## Data notification layout

| Offset | Size | Value |
| --- | --- | --- |
| 0 | 1 | `0xB1` magic/version |
| 1 | 1 | Message kind in bits 0–3; FIRST `0x10`; LAST `0x20`; bits 6–7 zero |
| 2 | 4 | Transfer ID |
| 6 | 4 | Sequence number, starting at zero per transfer |
| 10 | Variable | UTF-8 JSON fragment |

The notification has one header and one nonempty fragment. A logical JSON
message can span many notifications. FIRST starts its buffer; LAST closes it.
A one-fragment message has both flags. Each fragment of one logical message
uses the same kind. JSON is parsed only after LAST, so a multibyte UTF-8 character
may safely span fragments.

| Kind | Value | JSON body |
| --- | --- | --- |
| BEGIN | `0x01` | `{"protocol":1,"mode":"export","count":2,"max_record_bytes":32768}` |
| RECORD | `0x02` | One complete stored spool object |
| ID | `0x03` | `{"spool_id":"..."}`; used in list mode |
| END | `0x04` | `{"count":2,"bytes":6120,"crc32":"01234567"}` |
| ERROR | `0x05` | `{"error":"Human-readable reason"}` |

The examples' counts and checksum illustrate the format. `mode` is `export` or
`list`. The maximum snapshot is **1,000 records**, and each logical message is
bounded to **32,768 bytes**. Empty inventories produce BEGIN followed by END,
with count 0, bytes 0, and CRC32 `00000000`.

### Integrity calculation

For each RECORD or ID body, in transmission order, feed this byte stream into
CRC-32/ISO-HDLC (the value produced by Python `zlib.crc32`):

1. The body's byte length as a 32-bit little-endian integer.
2. The exact UTF-8 bytes of the body, including its original whitespace.

BEGIN, END, ERROR, and transport headers are excluded. `bytes` counts body bytes,
excluding the four-byte lengths. `crc32` is eight lowercase hexadecimal digits.
Length-prefixing makes record boundaries part of the integrity check. CRC32
detects accidental transfer corruption; it is an integrity checksum rather than
an authentication mechanism.

## Flow control and failure behavior

The server keeps **one notification outstanding**. The client ACKs its transfer
ID and sequence only after accepting the fragment. A correct ACK advances the
server; a duplicate or stale ACK leaves its current packet unchanged. The server
retries an unacknowledged packet after **1,500 ms**, with **six attempts total**.
A local notification-submission failure retries after **200 ms**, under the same
attempt limit. Both sides impose a **30-minute** default total transfer limit.

The client re-ACKs duplicate notifications and appends their payload once. It
rejects a sequence gap, a changed retry payload, malformed message boundaries,
oversized messages, duplicate spool IDs, and mismatched final metadata. It sends
CANCEL on a recoverable local error. A server-side record read failure sends
ERROR and invalidates the whole snapshot; it never presents a partial transfer
as a successful export.

The final END notification receives an ACK as well. Receiving and validating END
establishes that the complete inventory arrived. The client then closes its
notification subscription and connection. Transfer failure, cancellation,
notification removal, or disconnect releases server state and lets scanning
resume. Reconnection starts a fresh snapshot; version 1 deliberately restarts
from the first record.

Firmware callbacks copy control writes into a bounded FreeRTOS queue. The main
loop's `BleExporter::tick()` performs file access and packet generation. It
captures a vector of spool IDs once, reads one record at a time, and keeps only
that record's JSON plus its current fragment in memory. The main application
must call `tick()` frequently and pause saves/erasure while `isExporting()` is
true. Callback events include a connection generation so stale writes from a
disconnected client cannot act on a replacement connection.

## Validation and hardware checks

Run the native receiver tests with:

```sh
python -m unittest discover -s tests -p test_receiver.py
```

Tests cover minimum-MTU fragmentation, UTF-8 boundaries, empty inventories,
notification loss, ACK loss and retries, checksum errors, disconnects, timeouts,
and preserving an existing output file. The fake GATT peer exercises the same
async receiver used with Bleak. Actual radio operation, negotiated MTU,
throughput, and runtime on each host platform require a bench test with the
assembled scanner.

API references used for this implementation:

- [NimBLE-Arduino 2.5.1 source](https://github.com/h2zero/NimBLE-Arduino/tree/2.5.1)
- [Bleak scanner API](https://bleak.readthedocs.io/en/latest/api/scanner.html)
- [Bleak client API](https://bleak.readthedocs.io/en/latest/api/client.html)
- [Bleak macOS backend and permissions](https://bleak.readthedocs.io/en/latest/backends/macos.html)
