#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Bluetooth companion: inventory, owner enrollment, catalogs, firmware, and spool registration."""
from __future__ import annotations

import argparse
import asyncio
from contextlib import suppress
from datetime import datetime
import hashlib
import json
import math
import os
from pathlib import Path
import re
import secrets
import struct
import sys
import time
from typing import Any

import export_spools as inventory
from release_tools import (Artifact, FEED_LIMIT, HARDWARE, LIMITS, ReleaseError, atomic_write,
    download, fingerprint, firmware_version, json_bytes, json_object, local_artifact,
    owner_key, parse_feed, public_key_bytes, read_limited, require_https, signed_envelope)

UPDATE_UUID = "40e15a13-60a2-4b73-9e10-cd781f3c7ad0"
STATUS_UUID = "40e15a14-60a2-4b73-9e10-cd781f3c7ad0"
DEFAULT_FEED_URL = "https://github.com/amilham/core2-spool-scanner/releases/latest/download/feed.json"
HEADER = struct.Struct("<BBII")
ACK_HEADER = struct.Struct("<BBBBIIIB3s")
STATUS, ENROLL_DATA, ENROLL_COMMIT, MANIFEST_BEGIN, MANIFEST_DATA, MANIFEST_COMMIT, DATA, COMMIT, CANCEL = range(1, 10)
IDLE, RECEIVING_KEY, CONFIRM_KEY, MANIFEST, PAYLOAD, COMPLETE, ERROR = range(7)
ERRORS = {1: "Open the update window on the Core2", 2: "Scanner is busy", 3: "Malformed update request",
    4: "Transfer offset mismatch", 5: "Enroll the owner key first", 6: "Owner signature rejected",
    7: "Incompatible payload", 8: "Scanner storage needs attention", 9: "Payload hash mismatch",
    10: "Transfer cancelled", 11: "Scanner update session timed out"}


class CompanionError(ReleaseError):
    pass


def state_directory() -> Path:
    if sys.platform == "darwin":
        return Path.home() / "Library/Application Support/BambuSpoolScanner"
    if os.name == "nt":
        return Path(os.environ.get("LOCALAPPDATA", Path.home())) / "BambuSpoolScanner"
    return Path(os.environ.get("XDG_DATA_HOME", Path.home() / ".local/share")) / "bambu-spool-scanner"


def frame(opcode: int, session: int, offset: int = 0, data: bytes = b"") -> bytes:
    if not 1 <= opcode <= 9 or not 1 <= session <= 0xFFFFFFFF or not 0 <= offset <= 0xFFFFFFFF:
        raise CompanionError("Invalid update frame fields")
    if len(data) > 244 - HEADER.size:
        raise CompanionError("Update frame exceeds the BLE value limit")
    return HEADER.pack(0xB2, opcode, session, offset) + data


def parse_ack(data: bytes) -> dict[str, Any]:
    if len(data) != ACK_HEADER.size:
        raise CompanionError("Invalid update acknowledgement length")
    magic, protocol, phase, code, session, offset, size, request, reserved = ACK_HEADER.unpack(data)
    if magic != 0xB3 or protocol != 1 or phase > ERROR or code > 11 or reserved != b"\0\0\0":
        raise CompanionError("Unsupported update acknowledgement")
    return {"protocol": protocol, "phase": phase, "code": code, "session": session,
            "next_offset": offset, "size": size, "request": request}


def parse_status(data: bytes) -> dict[str, Any]:
    if not 0 < len(data) <= 1024:
        raise CompanionError("Scanner status exceeds its size limit")
    status = json_object(data)
    if type(status.get("protocol")) is not int or status["protocol"] != 1:
        raise CompanionError("Scanner needs companion protocol 1 (firmware 0.2.0 or newer)")
    for field, maximum in (("phase", ERROR), ("code", 11), ("session", 0xFFFFFFFF),
                           ("next_offset", 0xFFFFFFFF), ("size", 0xFFFFFFFF), ("request", 9)):
        if type(status.get(field)) is not int or not 0 <= status[field] <= maximum:
            raise CompanionError(f"Scanner status has an invalid {field}")
    return status


class UpdateClient:
    """Offset-based stop-and-wait transfer with correlated ACKs and read recovery."""
    def __init__(self, client: Any, disconnected: asyncio.Event | None = None, *, timeout: float = 8,
                 attempts: int = 5, transfer_timeout: float = 1800, progress=None):
        self.client = client
        self.disconnected = disconnected or asyncio.Event()
        self.timeout = timeout
        self.attempts = attempts
        self.transfer_timeout = transfer_timeout
        self.progress = progress
        self.queue: asyncio.Queue[bytes] = asyncio.Queue(maxsize=128)
        self.overflow = False
        self.session = secrets.randbits(32) or 1
        self.started = False
        self.deadline = time.monotonic() + transfer_timeout
        mtu = getattr(client, "mtu_size", 23)
        self.chunk_size = max(10, min(244, mtu - 3 if isinstance(mtu, int) else 20) - HEADER.size)

    async def __aenter__(self):
        loop = asyncio.get_running_loop()

        def enqueue(data):
            if self.queue.full():
                self.overflow = True
            else:
                self.queue.put_nowait(data)

        def notification(_characteristic, data):
            loop.call_soon_threadsafe(enqueue, bytes(data))

        try:
            await asyncio.wait_for(self.client.start_notify(STATUS_UUID, notification), self.timeout)
        except Exception as error:
            raise CompanionError("The update service needs firmware 0.2.0 or newer. Install that base version over USB first.") from error
        self.started = True
        return self

    async def __aexit__(self, exc_type, _exc, _traceback):
        if exc_type and self.client.is_connected:
            with suppress(Exception):
                await asyncio.wait_for(self.client.write_gatt_char(UPDATE_UUID,
                    frame(CANCEL, self.session), response=True), 2)
        if self.started and self.client.is_connected:
            with suppress(Exception):
                await asyncio.wait_for(self.client.stop_notify(STATUS_UUID), 2)

    async def _read_status(self) -> dict[str, Any]:
        raw = await asyncio.wait_for(self.client.read_gatt_char(STATUS_UUID), self.timeout)
        return parse_status(bytes(raw))

    async def status(self) -> dict[str, Any]:
        # STATUS is queued through the device's main loop, establishing that its
        # connection-generation change (and nonce rotation) has been applied.
        await self.exchange(STATUS, 0, phase=tuple(range(7)))
        return await self._read_status()

    def _remaining(self) -> float:
        remaining = self.deadline - time.monotonic()
        if remaining <= 0:
            raise CompanionError("Transfer exceeded its total time limit")
        return min(self.timeout, remaining)

    @staticmethod
    def _matches(reply, session, opcode, phase, expected_offset):
        if reply["session"] != session or reply["request"] != opcode:
            return False
        if reply["code"]:
            raise CompanionError(ERRORS.get(reply["code"], "Scanner rejected the update") +
                                 (f": {reply['status']}" if reply.get("status") else ""))
        if reply["phase"] not in (phase if isinstance(phase, tuple) else (phase,)):
            return False
        return expected_offset is None or reply["next_offset"] == expected_offset

    async def exchange(self, opcode: int, offset: int, data: bytes = b"", *, phase: int,
                       expected_offset: int | None = None) -> dict[str, Any]:
        packet = frame(opcode, self.session, offset, data)
        if opcode == COMMIT:
            return await self._commit(packet, phase, expected_offset)
        last_error = None
        for _attempt in range(self.attempts):
            if self.disconnected.is_set() or not self.client.is_connected:
                raise CompanionError("Scanner disconnected during the transfer; reconnect and restart it")
            try:
                await asyncio.wait_for(self.client.write_gatt_char(UPDATE_UUID, packet, response=True),
                                       self._remaining())
                ack_deadline = time.monotonic() + min(self._remaining(), 0.5 if opcode == COMMIT else self.timeout)
                while time.monotonic() < ack_deadline:
                    if self.overflow:
                        raise CompanionError("Update notification queue overflow")
                    raw = await inventory._next_packet(self.queue, self.disconnected,
                                                        ack_deadline - time.monotonic())
                    reply = parse_ack(raw)
                    if self._matches(reply, self.session, opcode, phase, expected_offset):
                        return reply
            except CompanionError:
                raise
            except Exception as error:
                last_error = error
            # Notifications can be lost while a write has already been committed.
            # Query the correlated snapshot before repeating the identical frame.
            try:
                reply = await self._read_status()
                if self._matches(reply, self.session, opcode, phase, expected_offset):
                    return reply
            except CompanionError:
                raise
            except Exception as error:
                last_error = error
            self._remaining()
        raise CompanionError(f"Scanner acknowledgement timed out after {self.attempts} attempts: {last_error or 'unexpected state'}")

    async def _commit(self, packet: bytes, phase: int, expected_offset) -> dict[str, Any]:
        # Flash readback / catalogue validation runs on the device's main loop.
        # Poll often enough to observe success before its automatic reboot, while
        # leaving time for that work and keeping duplicate writes out of the queue.
        deadline = min(self.deadline, time.monotonic() + max(30.0, self.timeout))
        next_send = 0.0
        sends = 0
        last_error = None
        while time.monotonic() < deadline:
            if self.disconnected.is_set() or not self.client.is_connected:
                raise CompanionError("Commit receipt was interrupted. Check the scanner's running version before retrying.")
            if time.monotonic() >= next_send and sends < self.attempts:
                try:
                    await asyncio.wait_for(self.client.write_gatt_char(UPDATE_UUID, packet, response=True),
                                           min(self.timeout, deadline - time.monotonic()))
                except Exception as error:
                    last_error = error
                sends += 1
                next_send = time.monotonic() + max(1.0, self.timeout)
            if self.overflow:
                raise CompanionError("Update notification queue overflow")
            try:
                raw = await inventory._next_packet(self.queue, self.disconnected,
                    min(0.5, self.timeout, max(0.001, deadline - time.monotonic())))
                reply = parse_ack(raw)
                if self._matches(reply, self.session, COMMIT, phase, expected_offset):
                    return reply
            except CompanionError:
                raise
            except Exception as error:
                last_error = error
            try:
                reply = await self._read_status()
                if self._matches(reply, self.session, COMMIT, phase, expected_offset):
                    return reply
            except CompanionError:
                raise
            except Exception as error:
                last_error = error
        raise CompanionError(f"Timed out waiting for the scanner's verified commit receipt: {last_error or 'commit pending'}")

    async def _send_bytes(self, opcode: int, data: bytes, phase: int):
        offset = 0
        while offset < len(data):
            mtu = getattr(self.client, "mtu_size", 23)
            self.chunk_size = max(10, min(244, mtu - 3 if isinstance(mtu, int) else 20) - HEADER.size)
            chunk = data[offset:offset + self.chunk_size]
            await self.exchange(opcode, offset, chunk, phase=phase, expected_offset=offset + len(chunk))
            offset += len(chunk)
            if self.progress and opcode == DATA:
                self.progress(offset, len(data))

    async def enroll(self, private, *, confirmation_timeout: float = 120) -> dict[str, Any]:
        current = await self.status()
        expected = fingerprint(private)
        if current.get("has_owner") is True:
            if current.get("fingerprint") != expected:
                raise CompanionError("Use the local owner key matching the scanner's enrolled fingerprint")
            return current
        if current.get("window_open") is not True:
            raise CompanionError("Open the update window on the Core2 before enrolling")
        await self._send_bytes(ENROLL_DATA, public_key_bytes(private), RECEIVING_KEY)
        await self.exchange(ENROLL_COMMIT, 65, phase=(CONFIRM_KEY, COMPLETE))
        deadline = time.monotonic() + confirmation_timeout
        while time.monotonic() < deadline:
            current = await self.status()
            if current.get("has_owner") is True:
                if current.get("fingerprint") != expected:
                    raise CompanionError("The enrolled fingerprint differs from this computer's owner key")
                return current
            if current.get("window_open") is not True or current.get("phase") == ERROR:
                raise CompanionError("Enrollment window closed before physical confirmation")
            await asyncio.sleep(0.5)
        raise CompanionError("Timed out waiting for the fingerprint confirmation on the Core2")

    async def install(self, artifact: Artifact, data: bytes, private) -> dict[str, Any]:
        if len(data) != artifact.size or hashlib.sha256(data).hexdigest() != artifact.sha256:
            raise CompanionError("Payload changed before transfer")
        current = await self.status()
        if current.get("window_open") is not True:
            raise CompanionError("Open the update window on the Core2 before installing or registering")
        if current.get("has_owner") is not True or current.get("fingerprint") != fingerprint(private):
            raise CompanionError("Enroll this computer's owner key and confirm its fingerprint on the Core2")
        envelope = signed_envelope(private, artifact, current.get("nonce", ""))
        self.session = secrets.randbits(32) or 1
        self.deadline = time.monotonic() + self.transfer_timeout
        await self.exchange(MANIFEST_BEGIN, len(envelope), phase=MANIFEST, expected_offset=0)
        await self._send_bytes(MANIFEST_DATA, envelope, MANIFEST)
        await self.exchange(MANIFEST_COMMIT, len(envelope), phase=PAYLOAD, expected_offset=0)
        await self._send_bytes(DATA, data, PAYLOAD)
        return await self.exchange(COMMIT, len(data), phase=COMPLETE)


def _semver_key(value: str):
    major, minor, patch, suffix = firmware_version(value)
    prerelease = tuple((0, int(part)) if part.isdecimal() else (1, part) for part in suffix.split("."))
    return major, minor, patch, not bool(suffix), prerelease if suffix else ()


def release_state(artifact: Artifact, installed: Any) -> str:
    if artifact.version == installed:
        return "current"
    if artifact.kind == "catalog":
        return "different"
    try:
        return "newer" if _semver_key(artifact.version) > _semver_key(installed) else "older"
    except (ReleaseError, TypeError):
        return "unknown_installed_version"


def validate_registration(value: dict[str, Any], tag_uid: str, *, write_tag: bool = False) -> dict[str, Any]:
    if not isinstance(tag_uid, str) or not re.fullmatch(r"(?:[0-9A-F]{8}|[0-9A-F]{14}|[0-9A-F]{20})", tag_uid):
        raise CompanionError("Scan a tag so inspect can supply its complete uppercase tag_uid")
    allowed = {"schema_version", "tag_uid", "brand", "name", "material_type", "color_name", "color_rgba",
               "nominal_weight_g", "diameter_mm", "manufacturer_serial", "manufacturer_sku", "batch",
               "verification_code", "hotend_min_c", "hotend_max_c", "write_tag"}
    if set(value) - allowed:
        raise CompanionError("Registration contains unsupported fields: " + ", ".join(sorted(set(value) - allowed)))
    if value.get("tag_uid", tag_uid) != tag_uid:
        raise CompanionError("Registration tag_uid differs from the freshly scanned tag")
    if value.get("schema_version", 1) != 1 or isinstance(value.get("schema_version"), bool):
        raise CompanionError("Registration schema_version must be 1")
    if value.get("write_tag") and not write_tag:
        raise CompanionError("Use --write-tag explicitly to write the portable OpenSpool tag")
    result = {**{key: entry for key, entry in value.items() if entry is not None},
              "schema_version": 1, "tag_uid": tag_uid, "write_tag": write_tag}
    for name, maximum, required in (("brand", 48, True), ("name", 100, True), ("material_type", 40, True),
            ("color_name", 80, False), ("manufacturer_serial", 100, False), ("manufacturer_sku", 100, False),
            ("batch", 100, False), ("verification_code", 160, False)):
        if name not in result and not required:
            continue
        text = result.get(name)
        if (not isinstance(text, str) or not text.strip() or len(text.encode()) > maximum
                or any(ord(c) < 32 or ord(c) == 127 for c in text)):
            raise CompanionError(f"Registration {name} needs 1–{maximum} UTF-8 bytes without control characters")
    if "color_rgba" in result:
        color = result["color_rgba"]
        if not isinstance(color, str) or not re.fullmatch(r"#[0-9A-Fa-f]{6}(?:[0-9A-Fa-f]{2})?", color):
            raise CompanionError("Use #RRGGBB or #RRGGBBAA for color_rgba")
        result["color_rgba"] = color.upper()
    for name, low, high in (("nominal_weight_g", 1, 100000), ("diameter_mm", 0.5, 4),
                            ("hotend_min_c", 0, 500), ("hotend_max_c", 0, 500)):
        if name in result:
            number = result[name]
            if isinstance(number, bool) or not isinstance(number, (int, float)) or not math.isfinite(number) or not low <= number <= high:
                raise CompanionError(f"Registration {name} must be between {low} and {high}")
    if result.get("hotend_min_c", 0) > result.get("hotend_max_c", 500):
        raise CompanionError("Minimum nozzle temperature exceeds maximum nozzle temperature")
    if len(json_bytes(result)) > LIMITS["registration"]:
        raise CompanionError("Registration exceeds 4096 bytes")
    return result


async def inspect_tag(client, disconnected, timeout=12) -> dict[str, Any]:
    records = await inventory.export_from_client(client, mode="inspect", disconnected=disconnected,
                                                  timeout=timeout)
    if len(records) != 1:
        raise CompanionError("Scan the intended tag on the Core2, then run inspect or register again")
    return records[0]


def registration_input(args):
    value = json_object(read_limited(args.json, LIMITS["registration"])) if args.json else {}
    fields = {"brand": args.brand, "name": args.name, "material_type": args.material,
        "color_rgba": args.color, "color_name": args.color_name, "nominal_weight_g": args.weight,
        "diameter_mm": args.diameter, "manufacturer_serial": args.serial, "manufacturer_sku": args.sku,
        "batch": args.batch, "verification_code": args.verification_code,
        "hotend_min_c": args.hotend_min, "hotend_max_c": args.hotend_max}
    value.update({key: entry for key, entry in fields.items() if entry is not None})
    prompted = any(not value.get(field) for field in ("brand", "name", "material_type"))
    for field, label in (("brand", "Brand"), ("name", "Spool / product name"), ("material_type", "Material (PLA, PETG, etc.)")):
        if not value.get(field):
            if not sys.stdin.isatty():
                raise CompanionError(f"Supply --json or the required registration field {field}")
            value[field] = input(label + ": ").strip()
    if prompted and sys.stdin.isatty():
        for field, label in (("color_name", "Color name"), ("color_rgba", "Color #RRGGBB"),
                ("nominal_weight_g", "Nominal filament grams"), ("manufacturer_serial", "Manufacturer serial"),
                ("batch", "Batch / lot")):
            if field not in value:
                entry = input(label + " (optional; Enter skips): ").strip()
                if entry:
                    value[field] = float(entry) if field == "nominal_weight_g" else entry
        input("Present the intended tag to the Core2 now. Press Enter when its details appear: ")
    return value


def registration_payload(args, candidate):
    # Interactive entry happens before BLE connection. Bind the finished metadata
    # only after obtaining the fresh candidate from this connected scanner.
    value = dict(args.prepared_registration)
    if candidate.get("can_register") is not True:
        raise CompanionError("Lift and rescan the intended tag, then register it after the Core2 reports a complete capture")
    if candidate.get("transport") != "nfc_type2":
        raise CompanionError("Scan a Type 2 tag or blank NTAG215/216 sticker for registration")
    tag_uid = candidate.get("tag_uid")
    if not tag_uid and isinstance(candidate.get("spool_id"), str) and candidate["spool_id"].startswith("UID_"):
        tag_uid = candidate["spool_id"][4:]
    return validate_registration(value, tag_uid, write_tag=args.write_tag)


def feed_url(args) -> str:
    configured = args.feed or os.environ.get("BAMBU_SCANNER_FEED")
    settings = args.state_dir / "companion.json"
    if not configured and settings.is_file():
        configured = json_object(read_limited(settings, FEED_LIMIT)).get("feed_url")
    return require_https(configured or DEFAULT_FEED_URL)


async def confirm_firmware_boot(device, expected_version: str, expected_fingerprint: str, timeout: float = 60) -> bool:
    from bleak import BleakClient
    deadline = time.monotonic() + timeout
    await asyncio.sleep(2)
    while time.monotonic() < deadline:
        try:
            async with BleakClient(device, services=[inventory.SERVICE_UUID], timeout=10) as client:
                status = parse_status(bytes(await asyncio.wait_for(client.read_gatt_char(STATUS_UUID), 8)))
                if (status.get("firmware") == expected_version and status.get("fingerprint") == expected_fingerprint
                        and status.get("trial_boot") is False):
                    return True
        except Exception:
            pass
        await asyncio.sleep(2)
    return False


async def run(args) -> int:
    if args.command == "configure":
        url = require_https(args.feed)
        args.state_dir.mkdir(parents=True, mode=0o700, exist_ok=True)
        atomic_write(args.state_dir / "companion.json", json_bytes({"feed_url": url}), replace=True)
        print(f"Saved release feed: {url}")
        return 0
    if args.command == "register":
        args.prepared_registration = registration_input(args)
    artifacts = {}
    payloads = {}
    if args.command in ("check", "sync") or (args.command in ("catalog", "firmware") and not args.file):
        artifacts = parse_feed(await asyncio.to_thread(download, feed_url(args), FEED_LIMIT))
    if args.command in ("catalog", "firmware"):
        kind = args.command
        if args.file:
            artifact, data = local_artifact(kind, args.file, args.version)
            artifacts[kind], payloads[kind] = artifact, data
        elif kind not in artifacts:
            raise CompanionError(f"Release feed needs a {kind} artifact")
    try:
        from bleak import BleakClient, BleakScanner
    except ImportError as error:
        raise CompanionError("Install companion dependencies with python -m pip install -r tools/requirements.txt") from error
    found = await BleakScanner.discover(timeout=args.scan_timeout, return_adv=True,
                                       service_uuids=[inventory.SERVICE_UUID])
    devices = sorted(((device, advert) for device, advert in found.values()
                      if inventory.SERVICE_UUID in [u.lower() for u in advert.service_uuids]),
                     key=lambda item: item[0].address)
    if args.command == "scan":
        print(inventory._device_lines(devices) if devices else "Power on the scanner and scan again.")
        return 0
    device = inventory.choose_device(devices, args.device)
    if not args.quiet:
        print(f"Connecting to {device.name or inventory.DEVICE_NAME} ({device.address})", file=sys.stderr)
    disconnected = asyncio.Event()
    installed_firmware = None
    private = None

    def progress(current, total):
        if not args.quiet:
            print(f"\rTransferred {current:,}/{total:,} bytes", end="", file=sys.stderr, flush=True)

    async with BleakClient(device, services=[inventory.SERVICE_UUID], timeout=20,
                           disconnected_callback=lambda _client: disconnected.set()) as client:
        if args.command == "export":
            records = await inventory.export_from_client(client, disconnected=disconnected,
                timeout=args.timeout, transfer_timeout=args.transfer_timeout)
            destination = args.output or Path(datetime.now().strftime("spools-%Y%m%d-%H%M%S.json"))
            inventory.atomic_write_json(destination, records, force=args.force)
            print(f"Saved {len(records)} spools to {destination.expanduser().absolute()}")
            return 0
        if args.command == "inspect":
            result = await inspect_tag(client, disconnected, args.timeout)
            if args.output:
                atomic_write(args.output, json.dumps(result, indent=2).encode() + b"\n", replace=args.force)
                print(f"Saved last-tag details to {args.output}")
            else:
                print(json.dumps(result, indent=2))
            return 0
        async with UpdateClient(client, disconnected, timeout=args.timeout,
                transfer_timeout=args.transfer_timeout, progress=progress) as updater:
            current = await updater.status()
            if args.command == "status":
                print(json.dumps(current, indent=2))
                return 0
            if args.command == "check":
                print(json.dumps({"hardware": HARDWARE, "updates": {
                    kind: {"installed": current.get(kind), "available": artifact.version,
                           "state": release_state(artifact, current.get(kind)), "sha256": artifact.sha256}
                    for kind, artifact in artifacts.items()}}, indent=2))
                return 0
            key_path = args.key or args.state_dir / "identity/owner-p256.pem"
            private = owner_key(key_path, create=args.command == "enroll")
            if args.command == "enroll":
                print("Owner fingerprint (SHA-256):\n" + fingerprint(private))
                print("Compare the complete fingerprint on the Core2, then confirm it on that screen.", flush=True)
                await updater.enroll(private, confirmation_timeout=args.confirmation_timeout)
                print(f"Owner enrollment confirmed. Private key: {key_path}")
                return 0
            if args.command == "register":
                candidate = await inspect_tag(client, disconnected, args.timeout)
                registration = registration_payload(args, candidate)
                data = json_bytes(registration)
                artifact = Artifact("registration", "1", len(data), hashlib.sha256(data).hexdigest())
                await updater.install(artifact, data, private)
                if not args.quiet:
                    print(file=sys.stderr)
                print(f"Registered {registration['name']} on tag {registration['tag_uid']}.")
                if args.write_tag:
                    print("Portable OpenSpool payload written to the blank tag.")
                return 0
            requested = ("catalog", "firmware") if args.command == "sync" else (args.command,)
            for kind in requested:
                if kind not in artifacts:
                    continue
                artifact = artifacts[kind]
                state = release_state(artifact, current.get(kind))
                if state == "current" and not args.force:
                    print(f"{kind.capitalize()} {artifact.version} is current.")
                    continue
                if kind == "firmware" and state in ("older", "unknown_installed_version") and not args.allow_downgrade:
                    if args.command == "sync":
                        print(f"Firmware {artifact.version} requires an explicit firmware command with --allow-downgrade.")
                        continue
                    raise CompanionError("Use --allow-downgrade to explicitly authorize this firmware version change")
                if kind not in payloads:
                    payloads[kind] = await asyncio.to_thread(artifact.fetch)
                print(f"Installing {kind} {artifact.version}; {artifact.size:,} bytes; SHA-256 {artifact.sha256}")
                await updater.install(artifact, payloads[kind], private)
                if not args.quiet:
                    print(file=sys.stderr)
                print(f"{kind.capitalize()} payload verified and committed by the scanner.")
                if kind == "firmware":
                    installed_firmware = artifact.version
                else:
                    current = await updater.status()
    if installed_firmware:
        if await confirm_firmware_boot(device, installed_firmware, fingerprint(private), args.boot_timeout):
            print(f"Firmware {installed_firmware} startup confirmed over Bluetooth.")
        else:
            print("Firmware upload was verified; confirm the running version on the Core2 screen. Bluetooth boot confirmation remains pending.", file=sys.stderr)
            return 2
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    descriptions = {"scan": "List nearby scanners", "status": "Read scanner/update status",
        "export": "Save a complete inventory snapshot", "inspect": "Read the most recently scanned tag",
        "enroll": "Enroll this computer with physical fingerprint confirmation",
        "register": "Associate user metadata with the freshly scanned tag",
        "catalog": "Install a catalog from a local file or HTTPS release feed",
        "firmware": "Install application firmware from a local file or HTTPS release feed",
        "check": "Compare the configured feed with installed versions",
        "sync": "Install changed catalog and newer firmware from a release feed",
        "configure": "Save an explicit HTTPS release-feed URL"}
    for name, description in descriptions.items():
        command = commands.add_parser(name, help=description)
        command.add_argument("--state-dir", type=Path, default=state_directory())
        if name == "configure":
            command.add_argument("--feed", required=True)
            continue
        command.add_argument("--device", help="Number or full platform identifier reported by scan")
        command.add_argument("--key", type=Path, help="Existing owner P-256 private-key file")
        command.add_argument("--scan-timeout", type=inventory._positive_float, default=8)
        command.add_argument("--timeout", type=inventory._positive_float, default=8)
        command.add_argument("--transfer-timeout", type=inventory._positive_float, default=1800)
        command.add_argument("--quiet", action="store_true")
        if name in ("export", "inspect"):
            command.add_argument("--output", "-o", type=Path)
            command.add_argument("--force", action="store_true")
        if name == "enroll":
            command.add_argument("--confirmation-timeout", type=inventory._positive_float, default=120)
        if name in ("catalog", "firmware", "check", "sync"):
            command.add_argument("--feed", help="HTTPS release feed; overrides environment, saved configuration, and project default")
        if name in ("catalog", "firmware", "sync"):
            command.add_argument("--force", action="store_true", help="Reinstall an equal version")
            command.add_argument("--allow-downgrade", action="store_true")
            command.add_argument("--boot-timeout", type=inventory._positive_float, default=60)
        if name in ("catalog", "firmware"):
            command.add_argument("--file", type=Path, help="Local verified payload; otherwise use the feed")
            command.add_argument("--version", help="Firmware version; catalog version is read from its JSON")
        if name == "register":
            command.add_argument("--json", type=Path, help="Registration metadata JSON")
            for option in ("brand", "name", "material", "color", "color-name", "serial", "sku", "batch", "verification-code"):
                command.add_argument("--" + option)
            for option in ("weight", "diameter", "hotend-min", "hotend-max"):
                command.add_argument("--" + option, type=float)
            command.add_argument("--write-tag", action="store_true", help="Also write portable OpenSpool data to a blank NTAG215/216")
    args = parser.parse_args(argv)
    try:
        return asyncio.run(run(args))
    except KeyboardInterrupt:
        print("\nOperation cancelled. Reconnect to inspect status or restart the transfer.", file=sys.stderr)
        return 130
    except Exception as error:
        print(f"Scanner needs attention: {error or type(error).__name__}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
