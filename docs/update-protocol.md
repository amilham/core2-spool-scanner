# Wireless updates and owner authorization, protocol 1

Firmware 0.2.0 extends the existing BLE service with update reception and a read-only tag inspection operation. A one-time USB installation adds this capability to a 0.1.x scanner. Inventory export retains its existing wire format.

## Owner authorization

The companion generates an ECDSA P-256 private key on the user's computer. The scanner receives only the corresponding 65-byte uncompressed SEC1 public point (`04 || X[32] || Y[32]`). The private key stays on that computer.

The scanner accepts first enrollment while its physical Updates screen has opened an update window. It validates the public point, displays the complete uppercase hexadecimal SHA-256 fingerprint of those 65 bytes, and waits for a separate physical confirmation. The user compares all 64 hexadecimal characters with the companion. Confirmation writes and commits the public key to NVS, then verifies the stored value. A connection change or closing the window cancels pending enrollment.

An enrolled key can be cleared only through the local UI's separate hold-and-confirm action. Corrupt or uncertain owner-key storage fails closed and requires local recovery. Keep a secure backup of the computer's owner private key.

Every payload manifest is signed by this owner key. The signature authorizes the bytes selected by the owner/companion. It does **not** independently authenticate the publisher of a downloaded release. Release-source trust and HTTPS validation belong to the companion. Adding a separately pinned publisher key would provide a distinct publisher-authentication layer.

The scanner pins the public key in its application-owned NVS namespace. This personal-device design preserves USB recovery and does not program irreversible Secure Boot or anti-rollback eFuses. Someone able to replace the application through physical USB access can also replace its update policy.

## GATT characteristics

All UUIDs share the existing service:

| Purpose | UUID | Properties |
|---|---|---|
| Service | `40e15a10-60a2-4b73-9e10-cd781f3c7ad0` | Service |
| Existing export control | `40e15a11-60a2-4b73-9e10-cd781f3c7ad0` | Write |
| Existing export data | `40e15a12-60a2-4b73-9e10-cd781f3c7ad0` | Notify |
| Update commands/data | `40e15a13-60a2-4b73-9e10-cd781f3c7ad0` | Write with response |
| Update status | `40e15a14-60a2-4b73-9e10-cd781f3c7ad0` | Read, Notify |

The status characteristic's stored/read value is a JSON snapshot, bounded to 512 bytes. Notifications on that characteristic carry a compact binary acknowledgement. Notification loss can be recovered by reading the snapshot or retrying the same command.

The single BLE server allows one connection. Its callbacks copy commands into bounded queues; file operations, signature checks, OTA operations, and application callbacks run on the Arduino main loop. Update and export transfers exclude each other. Scanning may continue during an idle update window; an active update pauses scans.

## Connection handshake and time limits

1. Open Updates on the Core2. The default window lasts 900 seconds; the implementation accepts a locally selected duration of 30–1,800 seconds.
2. Connect and subscribe to update status notifications.
3. Send `STATUS` with a fresh nonzero session ID, await its acknowledgement, then read the status JSON. This ensures the main loop has processed the connection generation and its fresh nonce.
4. Enroll the owner key if necessary, or sign a manifest with the current nonce.

The window is a hard deadline, including an active transfer. Transfers additionally expire after 45 seconds without an accepted data chunk. Waiting for physical fingerprint confirmation uses the window deadline. Firmware at a 20-byte ATT value limit may exceed the default window because each update frame then carries only ten data bytes. A negotiated MTU of 247 permits 234-byte chunks. Timing and throughput require hardware verification.

Connection changes cancel incomplete transfers and rotate the nonce. Restart a transfer after reconnecting; cross-connection byte resumption is outside protocol 1. A valid commit already being processed can finish even if the connection is lost. Read the resulting catalog/inventory/firmware state after reconnecting when the final acknowledgement was uncertain.

## Command frames

All integers are unsigned little-endian. Every write has this ten-byte header:

| Offset | Bytes | Meaning |
|---:|---:|---|
| 0 | 1 | Magic `0xB2` |
| 1 | 1 | Opcode |
| 2 | 4 | Nonzero client-chosen transfer/session ID |
| 6 | 4 | Offset or opcode-specific length |
| 10 | 0–234 | Data |

The complete value is at most `min(244, negotiated_ATT_MTU - 3)` bytes. Use write-with-response and wait for the application acknowledgement before sending the next chunk.

| Opcode | Name | Offset field | Data |
|---:|---|---|---|
| 1 | STATUS | 0 | Empty |
| 2 | ENROLL_DATA | Public-key byte offset | Next bytes of the fixed 65-byte SEC1 public key |
| 3 | ENROLL_COMMIT | 65 | Empty |
| 4 | MANIFEST_BEGIN | Envelope byte length, 1–2,048 | Empty |
| 5 | MANIFEST_DATA | Envelope byte offset | Next envelope bytes |
| 6 | MANIFEST_COMMIT | Complete envelope byte length | Empty |
| 7 | DATA | Payload byte offset | Next payload bytes |
| 8 | COMMIT | Signed payload byte length | Empty |
| 9 | CANCEL | 0 | Empty |

`ENROLL_DATA` at offset zero starts first enrollment. `MANIFEST_BEGIN` starts an update. One active transfer owns its session ID. `STATUS` is read-only and may use a separate request session, while the transfer retains its original session internally.

Chunks must be contiguous. An exact retry of the immediately preceding successful chunk is acknowledged without another write. A different payload at the same old offset receives a sequence error. An out-of-order chunk receives the current expected offset; the receiver retains the valid prefix. Offsets, lengths, and additions are checked before writing.

`MANIFEST_BEGIN`, `ENROLL_COMMIT`, `MANIFEST_COMMIT`, and final `COMMIT` support retries. Repeating a manifest commit after payload reception begins retains the payload cursor. Repeating a completed final commit returns completion without invoking the install callback twice. The completion acknowledgement remains available when the local window closes, until a new session/connection replaces it.

## Exact signed manifest

The envelope is UTF-8 JSON with these two fields:

```json
{
  "manifest": "THE EXACT UTF-8 JSON MANIFEST AS A JSON STRING",
  "signature": "HEX DER-ENCODED ECDSA SIGNATURE"
}
```

The manifest string is at most 1,024 UTF-8 bytes. Sign those exact bytes with ECDSA-SHA256 using P-256 and encode the signature as ASN.1 DER, then hexadecimal. Whitespace and field order are significant to the signature because the device verifies the exact received string.

The manifest has exactly these seven fields:

```json
{
  "schema_version": 1,
  "kind": "catalog",
  "hardware": "m5stack-core2-rfid2",
  "version": "2026.11.22",
  "size": 12345,
  "sha256": "64_HEXADECIMAL_CHARACTERS_FOR_THE_PAYLOAD",
  "nonce": "32_HEXADECIMAL_CHARACTERS_FROM_CURRENT_DEVICE_STATUS"
}
```

`version` contains 1–32 ASCII letters, digits, periods, underscores, or hyphens. The nonce changes when a physical window opens, the connection changes, or a mutation completes/cancels. Fetch a new status snapshot before signing another artifact. A newly signed manifest can intentionally select an older release; this protocol implements owner authorization rather than irreversible version anti-rollback.

| Kind | Maximum payload | Commit behavior |
|---|---:|---|
| `catalog` | 262,144 bytes | Verify file readback, payload schema 1, and payload version equal to signed version; invoke catalog installation callback. |
| `registration` | 8,192 bytes | Verify file readback; invoke registration JSON callback, which validates the captured tag and metadata. |
| `firmware` | 3,145,728 bytes and the actual inactive-slot capacity | Verify image and flash readback; select inactive app slot and schedule reboot. |

Catalog and registration files stage at `/scanner-update.tmp`. The updater verifies length and SHA-256 before calling the application. It then removes the staging file. Filesystem install callbacks own their own atomic persistence and validation. A declined or failed callback returns an error.

## Status and acknowledgements

A status read returns JSON with:

`protocol`, `phase`, `session`, `next_offset`, `size`, `request`, `code`, `window_open`, `has_owner`, `fingerprint`, `nonce`, `firmware`, `trial_boot`, `catalog`, and `status`.

`phase` and `code` are numbers. `session` and `request` correlate the most recent response; `next_offset` and `size` describe the current key/envelope/payload phase. The fingerprint is the pending key while physical confirmation is requested, otherwise the enrolled owner key. The status string is for display and diagnostics.

Every acknowledgement notification is exactly 20 bytes:

| Offset | Bytes | Meaning |
|---:|---:|---|
| 0 | 1 | Magic `0xB3` |
| 1 | 1 | Protocol version 1 |
| 2 | 1 | Phase |
| 3 | 1 | Result code |
| 4 | 4 | Response session ID |
| 8 | 4 | Next expected byte offset |
| 12 | 4 | Total bytes in the current phase |
| 16 | 1 | Request opcode |
| 17 | 3 | Reserved, zero |

| Phase | Meaning |
|---:|---|
| 0 | Idle |
| 1 | Receiving public key |
| 2 | Waiting for physical key confirmation |
| 3 | Receiving manifest envelope |
| 4 | Receiving payload |
| 5 | Completed |
| 6 | Failed |

| Result | Meaning |
|---:|---|
| 0 | Accepted / status available |
| 1 | Physical window closed |
| 2 | Another transfer/export is busy |
| 3 | Malformed or oversized command/metadata |
| 4 | Session, phase, offset, or length mismatch |
| 5 | Owner enrollment required |
| 6 | Owner signature or session nonce rejected |
| 7 | Unsupported target/kind/size or existing ownership |
| 8 | Persistence, image validation, or install callback failed |
| 9 | SHA-256 verification failed |
| 10 | Cancelled |
| 11 | Transfer/window timed out |

Clients should check session, request opcode, phase, and offset together. `STATUS` itself has a successful result when processed; a retained failed phase and human-readable status still describe the preceding failure. Direct snapshot reads preserve the result of the command being recovered.

## Firmware activation and recovery

OTA uses the existing `ota_0` and `ota_1` partitions, each 3 MiB. The running partition is explicitly rejected as a staging target. The updater calls `esp_ota_begin/write/end`, hashes the actual staged flash bytes, and calls `esp_ota_set_boot_partition` only after all validation succeeds. Interrupted staging leaves the previous boot selection intact. It preserves the partition table, owner NVS, and LittleFS inventory.

After a firmware commit, the scanner allows approximately 1.5 seconds for the completion acknowledgement and then restarts. The companion must distinguish **payload verified/selected** from **new firmware startup confirmed**. Reconnect, verify the expected firmware version, and wait for `trial_boot: false` before reporting the latter.

The pinned Arduino 2.0.17 / ESP-IDF 4.4.7 build enables bootloader rollback. Arduino's usual early auto-acceptance is deferred with the `verifyRollbackLater()` override. The application starts its trial monitor at the beginning of `setup()`, before hardware/storage initialization. During a trial the loop task watchdog is enabled. The UI integrates a successful health confirmation after ten seconds of stable initialization/main-loop operation; an unconfirmed trial reaches a thirty-second rollback deadline. A reset while still pending also lets the bootloader return to the preceding valid app.

Two slots alone do not establish working rollback. The real Core2 still needs power-interruption, failed-trial, and recovery tests. The USB setup package remains the recovery path for bootloader/partition changes and physical faults.

Primary references: [ESP-IDF 4.4.7 OTA API](https://docs.espressif.com/projects/esp-idf/en/v4.4.7/esp32/api-reference/system/ota.html) and [Arduino 2.0.17 early verification hook](https://github.com/espressif/arduino-esp32/blob/2.0.17/cores/esp32/esp32-hal-misc.c).

## Read-only tag inspection

The existing export control characteristic accepts opcode 5 with the same six-byte control frame (`0xB1`, opcode, session u32LE). It produces the existing BEGIN/RECORD/END notification framing with `mode: "inspect"`, one candidate record, and the same count/byte/CRC final checks. The candidate contains `spool_id` and tag facts; an absent spool ID is filled from `tag_uid`. The application limits candidate freshness and decides which raw fields to expose.

Inspection shares the current export access model. Registration is a separate signed mutation bound to the captured tag UID, with application-side validation at commit.

## Verification

`python tests/run_update_tests.py` compiles the production `UpdateManager.cpp` against a temporary host filesystem and an explicit OTA/NVS model. The cryptography adapter performs real OpenSSL SHA-256 and P-256 signature checks. Tests cover enrollment confirmation, corrupted/failed NVS, bad signatures and nonces, byte ordering and duplicate recovery, bounded payloads, filesystem failures, cancellation/disconnection, image/readback failure, inactive-slot activation, inventory preservation, and trial handling before normal initialization. `BAMBU_TEST_SANITIZE=1` additionally enables UndefinedBehaviorSanitizer.

These host checks exercise update policy and state transitions. ESP flash timing, radio reliability, watchdog behavior, and bootloader recovery require the physical Core2.
