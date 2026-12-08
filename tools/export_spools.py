#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Export a complete Bambu Spool Scanner inventory over Bluetooth LE.

Python 3.10+. Install tools/requirements.txt for Bluetooth access. Protocol and
file-writing code also run without Bleak, allowing hardware-independent tests.
"""

from __future__ import annotations

import argparse
import asyncio
from contextlib import suppress
import json
import os
from pathlib import Path
import secrets
import struct
import sys
import tempfile
import time
from datetime import datetime
from typing import Any
import zlib

SERVICE_UUID = "40e15a10-60a2-4b73-9e10-cd781f3c7ad0"
CONTROL_UUID = "40e15a11-60a2-4b73-9e10-cd781f3c7ad0"
DATA_UUID = "40e15a12-60a2-4b73-9e10-cd781f3c7ad0"
DEVICE_NAME = "Bambu Spool Scanner"
MAGIC = 0xB1
FIRST, LAST = 0x10, 0x20
EXPORT, LIST, ACK, CANCEL, INSPECT = 1, 2, 3, 4, 5
BEGIN, RECORD, ID, END, ERROR = 1, 2, 3, 4, 5
HEADER = struct.Struct("<BBII")
MAX_RECORDS = 1000
MAX_MESSAGE_BYTES = 32768
MAX_NOTIFICATION_BYTES = 244


class ExportError(Exception):
    """The export is incomplete or invalid; its data must not be committed."""


def command(operation: int, transfer_id: int, sequence: int | None = None) -> bytes:
    result = struct.pack("<BBI", MAGIC, operation, transfer_id)
    if sequence is not None:
        result += struct.pack("<I", sequence)
    return result


def _integer(value: Any, field: str, upper: int) -> int:
    if type(value) is not int or not 0 <= value <= upper:
        raise ExportError(f"Invalid {field} in transfer metadata")
    return value


def _json_object(raw: bytes) -> dict[str, Any]:
    def unique_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        result: dict[str, Any] = {}
        for key, value in pairs:
            if key in result:
                raise ValueError(f"Duplicate JSON key: {key}")
            result[key] = value
        return result

    def invalid_constant(value: str) -> Any:
        raise ValueError(f"Invalid JSON number: {value}")

    try:
        result = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_object,
                            parse_constant=invalid_constant)
    except (UnicodeError, ValueError, RecursionError) as exc:
        raise ExportError(f"Invalid JSON record: {exc}") from exc
    if not isinstance(result, dict):
        raise ExportError("Transfer messages must be JSON objects")
    return result


class Receiver:
    """Validate stop-and-wait fragments and expose records only after END.

    accept() returns the ACK to write, or None for a stale transfer's packet.
    Duplicate notifications are acknowledged without appending their data again.
    """

    def __init__(self, transfer_id: int, mode: str = "export") -> None:
        if not 1 <= transfer_id <= 0xFFFFFFFF or mode not in ("export", "list", "inspect"):
            raise ValueError("A nonzero 32-bit transfer ID and valid mode are required")
        self.transfer_id = transfer_id
        self.mode = mode
        self.expected_sequence = 0
        self.complete = False
        self.expected_count: int | None = None
        self.received_bytes = 0
        self.crc32 = 0
        self._records: list[dict[str, Any]] = []
        self._ids: set[str] = set()
        self._message = bytearray()
        self._kind: int | None = None
        self._last_packet: bytes | None = None

    @property
    def received_count(self) -> int:
        return len(self._records)

    def result(self) -> list[dict[str, Any]]:
        if not self.complete:
            raise ExportError("Export ended before its final count and checksum were verified")
        return list(self._records)

    def accept(self, packet: bytes) -> bytes | None:
        if not HEADER.size < len(packet) <= MAX_NOTIFICATION_BYTES:
            raise ExportError("Invalid notification length")
        magic, flags, transfer_id, sequence = HEADER.unpack_from(packet)
        if magic != MAGIC or flags & 0xC0:
            raise ExportError("Unsupported Bluetooth protocol version or flags")
        if transfer_id != self.transfer_id:
            return None
        kind = flags & 0x0F
        if kind not in (BEGIN, RECORD, ID, END, ERROR):
            raise ExportError("Unknown transfer message type")
        if sequence < self.expected_sequence:
            if sequence == self.expected_sequence - 1 and packet != self._last_packet:
                raise ExportError("A retried sequence contains different data")
            return command(ACK, transfer_id, sequence)
        if sequence != self.expected_sequence:
            raise ExportError(f"Missing fragment {self.expected_sequence}; received {sequence}")
        if self.complete:
            raise ExportError("Unexpected data after the completed export")
        if flags & FIRST:
            if self._kind is not None:
                raise ExportError("A new message began before the previous message ended")
            self._kind = kind
        elif self._kind is None:
            raise ExportError("Message fragment arrived without its first fragment")
        if kind != self._kind:
            raise ExportError("Message type changed within a fragmented message")
        self._message.extend(packet[HEADER.size:])
        if len(self._message) > MAX_MESSAGE_BYTES:
            raise ExportError("Transfer message exceeds the 32 KiB limit")
        if flags & LAST:
            raw = bytes(self._message)
            self._accept_message(kind, raw)
            self._message.clear()
            self._kind = None
        self._last_packet = bytes(packet)
        self.expected_sequence += 1
        return command(ACK, transfer_id, sequence)

    def _accept_message(self, kind: int, raw: bytes) -> None:
        value = _json_object(raw)
        if kind == ERROR:
            raise ExportError(f"Scanner reported: {value.get('error', 'unspecified error')}")
        if kind == BEGIN:
            if self.expected_count is not None or self._records:
                raise ExportError("Duplicate BEGIN message")
            if value.get("protocol") != 1 or type(value.get("protocol")) is not int:
                raise ExportError("Scanner uses an unsupported export protocol")
            if value.get("mode") != self.mode:
                raise ExportError("Scanner returned a different export mode")
            self.expected_count = _integer(value.get("count"), "record count", MAX_RECORDS)
            _integer(value.get("max_record_bytes"), "maximum record size", MAX_MESSAGE_BYTES)
            return
        if self.expected_count is None:
            raise ExportError("Record data arrived before BEGIN metadata")
        if kind == END:
            count = _integer(value.get("count"), "final record count", MAX_RECORDS)
            size = _integer(value.get("bytes"), "final byte count", MAX_RECORDS * MAX_MESSAGE_BYTES)
            if count != self.expected_count or count != len(self._records):
                raise ExportError("Final record count does not match the snapshot")
            if size != self.received_bytes:
                raise ExportError("Final byte count does not match the received records")
            if value.get("crc32") != f"{self.crc32:08x}":
                raise ExportError("Final CRC32 does not match the received records")
            self.complete = True
            return
        expected_kind = ID if self.mode == "list" else RECORD
        if kind != expected_kind:
            raise ExportError("Unexpected message type for the requested export mode")
        if len(self._records) >= self.expected_count:
            raise ExportError("Scanner sent more records than the snapshot advertised")
        spool_id = value.get("spool_id")
        if not isinstance(spool_id, str) or not spool_id or len(spool_id) > 128:
            raise ExportError("A record has an invalid spool_id")
        if spool_id in self._ids:
            raise ExportError(f"Duplicate spool_id in export: {spool_id}")
        self.crc32 = zlib.crc32(struct.pack("<I", len(raw)), self.crc32)
        self.crc32 = zlib.crc32(raw, self.crc32)
        self.received_bytes += len(raw)
        self._ids.add(spool_id)
        self._records.append(value)


async def _next_packet(queue: asyncio.Queue[bytes], disconnected: asyncio.Event,
                       timeout: float) -> bytes:
    packet_task = asyncio.create_task(queue.get())
    disconnect_task = asyncio.create_task(disconnected.wait())
    try:
        done, _ = await asyncio.wait((packet_task, disconnect_task), timeout=timeout,
                                     return_when=asyncio.FIRST_COMPLETED)
        if packet_task in done:
            return packet_task.result()
        if disconnect_task in done:
            raise ExportError("Scanner disconnected before export completion")
        raise ExportError("Timed out waiting for a scanner notification")
    finally:
        for task in (packet_task, disconnect_task):
            if not task.done():
                task.cancel()
        await asyncio.gather(packet_task, disconnect_task, return_exceptions=True)


async def export_from_client(client: Any, *, mode: str = "export", timeout: float = 12.0,
                             transfer_timeout: float = 1800.0, write_timeout: float = 8.0,
                             disconnected: asyncio.Event | None = None,
                             progress: Any = None, transfer_id: int | None = None) -> list[dict[str, Any]]:
    """Transfer from an already connected Bleak-compatible client."""
    transfer_id = transfer_id or (secrets.randbits(32) or 1)
    receiver = Receiver(transfer_id, mode)
    disconnected = disconnected or asyncio.Event()
    queue: asyncio.Queue[bytes] = asyncio.Queue(maxsize=64)
    loop = asyncio.get_running_loop()
    overflow = False
    notifications_started = False
    succeeded = False

    def enqueue(data: bytes) -> None:
        nonlocal overflow
        if queue.full():
            overflow = True
        else:
            queue.put_nowait(data)

    def notification(_characteristic: Any, data: bytearray) -> None:
        loop.call_soon_threadsafe(enqueue, bytes(data))

    async def write(data: bytes) -> None:
        await asyncio.wait_for(client.write_gatt_char(CONTROL_UUID, data, response=True), write_timeout)

    try:
        await asyncio.wait_for(client.start_notify(DATA_UUID, notification), write_timeout)
        notifications_started = True
        deadline = time.monotonic() + transfer_timeout
        await write(command({"export": EXPORT, "list": LIST, "inspect": INSPECT}[mode], transfer_id))
        while not receiver.complete:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise ExportError("Export exceeded its total time limit")
            packet = await _next_packet(queue, disconnected, min(timeout, remaining))
            if overflow:
                raise ExportError("Notification queue overflow; reconnect and repeat the export")
            before = receiver.received_count
            ack = receiver.accept(packet)
            if ack is not None:
                await write(ack)
            if progress and receiver.received_count != before:
                progress(receiver.received_count, receiver.expected_count)
        succeeded = True
        return receiver.result()
    finally:
        if not succeeded and client.is_connected:
            with suppress(Exception):
                await asyncio.wait_for(client.write_gatt_char(CONTROL_UUID,
                    command(CANCEL, transfer_id), response=True), 2.0)
        if notifications_started and client.is_connected:
            with suppress(Exception):
                await asyncio.wait_for(client.stop_notify(DATA_UUID), 2.0)


def atomic_write_json(path: Path, records: list[dict[str, Any]], *, force: bool = False) -> None:
    """Commit a fully validated snapshot; preserve existing files by default."""
    path = path.expanduser().absolute()
    if not path.parent.is_dir():
        raise ExportError(f"Output directory does not exist: {path.parent}")
    temporary: str | None = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", newline="\n",
                dir=path.parent, prefix=f".{path.name}.", suffix=".tmp", delete=False) as output:
            temporary = output.name
            json.dump(records, output, ensure_ascii=False, allow_nan=False, indent=2)
            output.write("\n")
            output.flush()
            os.fsync(output.fileno())
        if force:
            os.replace(temporary, path)
        else:
            # A hard link commits the complete file atomically and fails if another
            # process created the destination meanwhile. A pre-check + replace races.
            try:
                os.link(temporary, path)
            except FileExistsError as exc:
                raise ExportError(f"Output already exists: {path}. Choose another name or use --force.") from exc
        with suppress(OSError):
            directory = os.open(path.parent, os.O_RDONLY)
            try:
                os.fsync(directory)
            finally:
                os.close(directory)
    finally:
        if temporary:
            with suppress(FileNotFoundError):
                os.unlink(temporary)


def _device_lines(devices: list[tuple[Any, Any]]) -> str:
    return "\n".join(f"  {i}: {advertisement.local_name or device.name or DEVICE_NAME}"
                     f" | {device.address} | {advertisement.rssi} dBm"
                     for i, (device, advertisement) in enumerate(devices, 1))


def choose_device(devices: list[tuple[Any, Any]], selector: str | None) -> Any:
    if not devices:
        raise ExportError("No scanner found. Power on the scanner, enable Bluetooth, and scan again.")
    if selector is None:
        if len(devices) == 1:
            return devices[0][0]
        raise ExportError("Multiple scanners found. Choose --device NUMBER or the displayed identifier:\n" +
                          _device_lines(devices))
    if selector.isdecimal():
        index = int(selector) - 1
        if 0 <= index < len(devices):
            return devices[index][0]
    matches = [device for device, _ in devices if device.address.casefold() == selector.casefold()]
    if len(matches) == 1:
        return matches[0]
    raise ExportError("The selected scanner was absent from this scan:\n" + _device_lines(devices))


async def run(args: argparse.Namespace) -> None:
    try:
        from bleak import BleakClient, BleakScanner
    except ImportError as exc:
        raise ExportError("Install Bluetooth support: python -m pip install -r tools/requirements.txt") from exc
    found = await BleakScanner.discover(timeout=args.scan_timeout, return_adv=True,
                                       service_uuids=[SERVICE_UUID])
    devices = sorted(((device, advertisement) for device, advertisement in found.values()
                      if SERVICE_UUID in [uuid.lower() for uuid in advertisement.service_uuids]),
                     key=lambda item: item[0].address)
    if args.scan:
        print(_device_lines(devices) if devices else "No scanner found.")
        return
    device = choose_device(devices, args.device)
    if not args.quiet:
        print(f"Connecting to {device.name or DEVICE_NAME} ({device.address})", file=sys.stderr)
    disconnected = asyncio.Event()

    def progress(count: int, total: int) -> None:
        if not args.quiet:
            print(f"\rReceived {count}/{total} spools", end="", file=sys.stderr, flush=True)

    async with BleakClient(device, services=[SERVICE_UUID], timeout=20.0,
                            disconnected_callback=lambda _client: disconnected.set()) as client:
        records = await export_from_client(client, mode="list" if args.list else "export",
            timeout=args.timeout, transfer_timeout=args.transfer_timeout,
            disconnected=disconnected, progress=progress)
    if not args.quiet and records:
        print(file=sys.stderr)
    if args.list and args.output is None:
        for record in records:
            print(record["spool_id"])
        return
    destination = args.output or Path(datetime.now().strftime("spools-%Y%m%d-%H%M%S.json"))
    atomic_write_json(destination, records, force=args.force)
    print(f"Saved {len(records)} spools to {destination.expanduser().absolute()}")


def _positive_float(value: str) -> float:
    import math
    parsed = float(value)
    if not math.isfinite(parsed) or parsed <= 0:
        raise argparse.ArgumentTypeError("Use a positive number of seconds")
    return parsed


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n", 1)[0])
    parser.add_argument("-o", "--output", type=Path, help="JSON output path; default: spools-DATE-TIME.json")
    parser.add_argument("--force", action="store_true", help="Atomically replace an existing output file")
    parser.add_argument("--scan", action="store_true", help="List nearby scanners and platform device identifiers")
    parser.add_argument("--device", help="Choose the number or full identifier from --scan")
    parser.add_argument("--list", action="store_true", help="Receive spool IDs only; print or save with --output")
    parser.add_argument("--scan-timeout", type=_positive_float, default=8.0, metavar="SECONDS")
    parser.add_argument("--timeout", type=_positive_float, default=12.0, metavar="SECONDS",
                        help="Maximum wait for a notification (default: 12)")
    parser.add_argument("--transfer-timeout", type=_positive_float, default=1800.0, metavar="SECONDS",
                        help="Maximum total transfer duration (default: 1800)")
    parser.add_argument("--quiet", action="store_true", help="Hide connection and progress messages")
    args = parser.parse_args(argv)
    try:
        asyncio.run(run(args))
        return 0
    except KeyboardInterrupt:
        print("\nExport cancelled; repeat it to receive a complete snapshot.", file=sys.stderr)
        return 130
    except Exception as exc:
        print(f"Export failed: {exc or type(exc).__name__}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
