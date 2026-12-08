# SPDX-License-Identifier: GPL-3.0-only
"""Protocol fault tests; run with python -m unittest discover -s tests -p test_receiver.py."""

import asyncio
import importlib.util
import json
from pathlib import Path
import struct
import tempfile
import unittest
import zlib


_spec = importlib.util.spec_from_file_location(
    "export_spools", Path(__file__).resolve().parents[1] / "tools" / "export_spools.py")
export = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(export)

TRANSFER = 0x12345678


def raw_json(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def messages(records, mode="export", crc_override=None):
    result = [(export.BEGIN, raw_json({"protocol": 1, "mode": mode,
        "count": len(records), "max_record_bytes": export.MAX_MESSAGE_BYTES}))]
    checksum, size = 0, 0
    for record in records:
        raw = raw_json(record)
        checksum = zlib.crc32(struct.pack("<I", len(raw)), checksum)
        checksum = zlib.crc32(raw, checksum)
        size += len(raw)
        result.append((export.ID if mode == "list" else export.RECORD, raw))
    result.append((export.END, raw_json({"count": len(records), "bytes": size,
        "crc32": f"{checksum:08x}" if crc_override is None else crc_override})))
    return result


def packets(records, packet_bytes=20, mode="export", crc_override=None):
    result, sequence = [], 0
    for kind, raw in messages(records, mode, crc_override):
        chunk_size = packet_bytes - export.HEADER.size
        for offset in range(0, len(raw), chunk_size):
            flags = kind
            if offset == 0:
                flags |= export.FIRST
            if offset + chunk_size >= len(raw):
                flags |= export.LAST
            result.append(export.HEADER.pack(export.MAGIC, flags, TRANSFER, sequence) +
                          raw[offset:offset + chunk_size])
            sequence += 1
    return result


class ReceiverTests(unittest.TestCase):
    def test_small_mtu_unicode_and_repeated_notifications(self):
        records = [{"spool_id": "a" * 32, "name": "PETG 蓝色 — café",
                    "raw_blocks": [f"{i:02x}" * 16 for i in range(64)]},
                   {"spool_id": "b" * 32, "scan_count": 3}]
        receiver = export.Receiver(TRANSFER)
        for packet in packets(records):
            first_ack = receiver.accept(packet)
            self.assertEqual(first_ack, receiver.accept(packet))
        self.assertTrue(receiver.complete)
        self.assertEqual(records, receiver.result())
        self.assertEqual(2, receiver.received_count)

    def test_empty_inventory_has_verified_end(self):
        receiver = export.Receiver(TRANSFER)
        for packet in packets([], packet_bytes=244):
            receiver.accept(packet)
        self.assertEqual([], receiver.result())

    def test_inventory_enumeration_failure_is_not_an_empty_export(self):
        receiver = export.Receiver(TRANSFER)
        error = raw_json({"error": "Inventory directory unavailable"})
        packet = export.HEADER.pack(export.MAGIC, export.ERROR | export.FIRST | export.LAST,
                                    TRANSFER, 0) + error
        with self.assertRaisesRegex(export.ExportError, "directory unavailable"):
            receiver.accept(packet)
        with self.assertRaises(export.ExportError):
            receiver.result()

    def test_list_mode(self):
        records = [{"spool_id": "abc"}, {"spool_id": "def"}]
        receiver = export.Receiver(TRANSFER, "list")
        for packet in packets(records, mode="list"):
            receiver.accept(packet)
        self.assertEqual(records, receiver.result())

    def test_inspect_mode_returns_a_verified_candidate_record(self):
        records = [{"spool_id": "UID_04112233445566", "tag_uid": "04112233445566",
                    "can_register": True, "candidate_age_ms": 100}]
        receiver = export.Receiver(TRANSFER, "inspect")
        for packet in packets(records, mode="inspect"):
            receiver.accept(packet)
        self.assertEqual(records, receiver.result())

    def test_incomplete_transfer_cannot_be_saved_as_result(self):
        receiver = export.Receiver(TRANSFER)
        for packet in packets([{"spool_id": "abc"}])[:-1]:
            receiver.accept(packet)
        with self.assertRaisesRegex(export.ExportError, "before its final"):
            receiver.result()

    def test_lost_fragment_requires_retry_before_next_sequence(self):
        receiver = export.Receiver(TRANSFER)
        stream = packets([{"spool_id": "abc"}])
        receiver.accept(stream[0])
        with self.assertRaisesRegex(export.ExportError, "Missing fragment"):
            receiver.accept(stream[2])

    def test_stale_transfer_does_not_advance_sequence(self):
        receiver = export.Receiver(TRANSFER + 1)
        self.assertIsNone(receiver.accept(packets([])[0]))
        self.assertEqual(0, receiver.expected_sequence)

    def test_retry_with_changed_data_is_rejected(self):
        receiver = export.Receiver(TRANSFER)
        packet = packets([])[0]
        receiver.accept(packet)
        with self.assertRaisesRegex(export.ExportError, "different data"):
            receiver.accept(packet[:-1] + bytes([packet[-1] ^ 1]))

    def test_checksum_mismatch_invalidates_complete_inventory(self):
        receiver = export.Receiver(TRANSFER)
        with self.assertRaisesRegex(export.ExportError, "CRC32"):
            for packet in packets([{"spool_id": "abc"}], crc_override="00000000"):
                receiver.accept(packet)
        self.assertFalse(receiver.complete)

    def test_duplicate_spool_id_is_rejected(self):
        receiver = export.Receiver(TRANSFER)
        with self.assertRaisesRegex(export.ExportError, "Duplicate spool_id"):
            for packet in packets([{"spool_id": "abc"}, {"spool_id": "abc"}]):
                receiver.accept(packet)

    def test_size_limit_is_enforced_before_json_parse(self):
        receiver = export.Receiver(TRANSFER)
        with self.assertRaisesRegex(export.ExportError, "32 KiB"):
            for sequence in range(150):
                flag = export.BEGIN | (export.FIRST if sequence == 0 else 0)
                receiver.accept(export.HEADER.pack(export.MAGIC, flag, TRANSFER, sequence) + b"a" * 234)

    def test_crc32_known_vector_matches_firmware_polynomial(self):
        # The firmware's reflected polynomial is 0xEDB88320, initial/final XOR FFFFFFFF.
        value = 0xFFFFFFFF
        for byte in b"123456789":
            value ^= byte
            for _ in range(8):
                value = (value >> 1) ^ (0xEDB88320 if value & 1 else 0)
        self.assertEqual(value ^ 0xFFFFFFFF, 0xCBF43926)
        self.assertEqual(zlib.crc32(b"123456789"), value ^ 0xFFFFFFFF)

    def test_output_is_exclusive_and_replacement_is_explicit(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "spools.json"
            original = [{"spool_id": "first"}]
            export.atomic_write_json(path, original)
            with self.assertRaisesRegex(export.ExportError, "already exists"):
                export.atomic_write_json(path, [{"spool_id": "second"}])
            self.assertEqual(json.loads(path.read_text()), original)
            export.atomic_write_json(path, [], force=True)
            self.assertEqual(json.loads(path.read_text()), [])
            self.assertEqual(["spools.json"], [p.name for p in Path(directory).iterdir()])


class FakeGattClient:
    """Stop-and-wait peer with deliberate notification and ACK loss."""

    def __init__(self, records, *, lose_notification=False, lose_ack=False, bad_crc=False,
                 disconnected=None):
        self.stream = packets(records, crc_override="ffffffff" if bad_crc else None)
        self.position = 0
        self.callback = None
        self.lose_notification = lose_notification
        self.lose_ack = lose_ack
        self.retries = 0
        self.cancelled = False
        self.is_connected = True
        self.stopped = False
        self.disconnected = disconnected

    async def start_notify(self, uuid, callback):
        assert uuid == export.DATA_UUID
        self.callback = callback

    def emit(self):
        if self.disconnected is not None:
            self.is_connected = False
            self.disconnected.set()
            return
        if self.lose_notification:
            self.lose_notification = False
            self.retries += 1
            asyncio.get_running_loop().call_soon(self.emit)
            return
        if self.position < len(self.stream) and self.callback:
            self.callback(None, bytearray(self.stream[self.position]))

    async def write_gatt_char(self, uuid, data, response):
        assert uuid == export.CONTROL_UUID and response is True
        magic, operation, transfer_id = struct.unpack_from("<BBI", data)
        assert magic == export.MAGIC and transfer_id == TRANSFER
        if operation in (export.EXPORT, export.LIST):
            asyncio.get_running_loop().call_soon(self.emit)
        elif operation == export.CANCEL:
            self.cancelled = True
        elif operation == export.ACK:
            sequence = struct.unpack_from("<I", data, 6)[0]
            if self.lose_ack:
                self.lose_ack = False
                self.retries += 1
                asyncio.get_running_loop().call_soon(self.emit)
            elif sequence == self.position:
                self.position += 1
                asyncio.get_running_loop().call_soon(self.emit)

    async def stop_notify(self, uuid):
        self.stopped = True
        self.callback = None


class ClientFlowTests(unittest.IsolatedAsyncioTestCase):
    async def test_loss_and_retry_produce_exactly_one_copy(self):
        records = [{"spool_id": "synthetic", "name": "PA-CF", "raw": "0123456789" * 300}]
        client = FakeGattClient(records, lose_notification=True, lose_ack=True)
        result = await export.export_from_client(client, transfer_id=TRANSFER, timeout=1)
        self.assertEqual(records, result)
        self.assertEqual(2, client.retries)
        self.assertFalse(client.cancelled)
        self.assertTrue(client.stopped)
        self.assertEqual(len(client.stream), client.position)

    async def test_bad_final_crc_cancels_and_returns_no_snapshot(self):
        client = FakeGattClient([{"spool_id": "abc"}], bad_crc=True)
        with self.assertRaisesRegex(export.ExportError, "CRC32"):
            await export.export_from_client(client, transfer_id=TRANSFER, timeout=1)
        self.assertTrue(client.cancelled)
        self.assertTrue(client.stopped)

    async def test_disconnect_fails_promptly(self):
        disconnected = asyncio.Event()
        client = FakeGattClient([], disconnected=disconnected)
        with self.assertRaisesRegex(export.ExportError, "disconnected"):
            await export.export_from_client(client, transfer_id=TRANSFER, timeout=1,
                                            disconnected=disconnected)

    async def test_unresponsive_peer_is_bounded(self):
        client = FakeGattClient([])
        client.emit = lambda: None
        with self.assertRaisesRegex(export.ExportError, "Timed out"):
            await export.export_from_client(client, transfer_id=TRANSFER, timeout=0.01)
        self.assertTrue(client.cancelled)


if __name__ == "__main__":
    unittest.main()
