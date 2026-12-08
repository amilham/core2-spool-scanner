# SPDX-License-Identifier: GPL-3.0-only
"""Native tests for owner authorization, feeds, and BLE update recovery."""
from __future__ import annotations

import argparse
import asyncio
import hashlib
import json
import os
from pathlib import Path
import stat
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import AsyncMock, patch

sys.path.insert(0, str(Path(__file__).parents[1] / "tools"))
import release_tools as release
import spool_scanner as scanner
from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec


def catalog(version="test.1", **changes):
    entry = {"brand": "Bambu Lab", "material_id": "GFA00", "variant_id": "A00-B08",
             "color_name": "Blue"}
    entry.update(changes)
    return release.json_bytes({"schema_version": 1, "version": version, "entries": [entry]})


def artifact(data, kind="catalog", version="test.1"):
    return release.Artifact(kind, version, len(data), hashlib.sha256(data).hexdigest())


class ReleaseTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.directory = Path(self.temporary.name)

    def tearDown(self):
        self.temporary.cleanup()

    def test_owner_key_persists_and_has_restrictive_permissions(self):
        path = self.directory / "identity/owner.pem"
        first = release.owner_key(path, create=True)
        second = release.owner_key(path)
        self.assertEqual(release.public_key_bytes(first), release.public_key_bytes(second))
        self.assertEqual(len(release.public_key_bytes(first)), 65)
        self.assertEqual(len(release.fingerprint(first)), 64)
        if os.name == "posix":
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o600)
            path.chmod(0o644)
            with self.assertRaises(release.ReleaseError):
                release.owner_key(path)

    def test_owner_key_symlink_rejected(self):
        if not hasattr(os, "O_NOFOLLOW"):
            self.skipTest("O_NOFOLLOW unavailable")
        real = self.directory / "owner.pem"
        release.owner_key(real, create=True)
        link = self.directory / "linked.pem"
        link.symlink_to(real)
        with self.assertRaises(OSError):
            release.owner_key(link)

    def test_exact_manifest_signature_and_tampering(self):
        private = ec.generate_private_key(ec.SECP256R1())
        value = release.json_object(release.signed_envelope(private, artifact(catalog()), "11" * 16))
        signed = value["manifest"].encode()
        signature = bytes.fromhex(value["signature"])
        private.public_key().verify(signature, signed, ec.ECDSA(hashes.SHA256()))
        manifest = json.loads(signed)
        self.assertEqual(manifest["hardware"], release.HARDWARE)
        self.assertEqual(manifest["nonce"], "11" * 16)
        with self.assertRaises(InvalidSignature):
            private.public_key().verify(signature, signed.replace(b"test.1", b"test.2"), ec.ECDSA(hashes.SHA256()))
        other = ec.generate_private_key(ec.SECP256R1())
        with self.assertRaises(InvalidSignature):
            other.public_key().verify(signature, signed, ec.ECDSA(hashes.SHA256()))

    def test_catalog_qualifiers_distinguish_shared_material_keys(self):
        value = release.json_object(catalog())
        first = value["entries"][0]
        value["entries"].extend([{**first, "color_rgba": "#112233FF"},
                                 {**first, "color_rgba": "#445566FF"}])
        self.assertEqual(len(release.validate_catalog(release.json_bytes(value))["entries"]), 3)
        value["entries"].append(value["entries"][1])
        with self.assertRaises(release.ReleaseError):
            release.validate_catalog(release.json_bytes(value))

    def test_catalog_rejects_raw_fact_overrides_and_bad_values(self):
        for changes in ({"nominal_weight_g": 500}, {"color_rgba": "#112233"},
                        {"color_rgba": "#aabbccff"}, {"brand": ""}, {"color_name": ""}):
            with self.subTest(changes=changes), self.assertRaises(release.ReleaseError):
                release.validate_catalog(catalog(**changes))

    def test_json_duplicate_keys_and_nonfinite_values_rejected(self):
        for data in (b'{"a":1,"a":2}', b'{"a":NaN}', b'[]'):
            with self.subTest(data=data), self.assertRaises(release.ReleaseError):
                release.json_object(data)

    def test_feed_requires_hardware_https_hash_size_and_version(self):
        data = catalog()
        entry = {"version": "test.1", "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
                 "url": "https://example.test/catalog.json"}
        feed = {"schema_version": 1, "hardware": release.HARDWARE, "artifacts": {"catalog": entry}}
        parsed = release.parse_feed(release.json_bytes(feed))["catalog"]
        self.assertEqual(parsed.validate(data), data)
        for field, wrong in (("url", "http://example.test/catalog.json"), ("size", True),
                             ("size", 999999), ("sha256", "f" * 63), ("version", "../../bad")):
            bad = {**entry, field: wrong}
            with self.subTest(field=field, wrong=wrong), self.assertRaises(release.ReleaseError):
                release.parse_feed(release.json_bytes({**feed, "artifacts": {"catalog": bad}}))
        with self.assertRaises(release.ReleaseError):
            release.parse_feed(release.json_bytes({**feed, "hardware": "other-board"}))
        with self.assertRaises(release.ReleaseError):
            parsed.validate(data + b" ")

    def test_redirects_retain_https(self):
        redirect = release._HttpsRedirect()
        request = release.urllib.request.Request("https://example.test/feed.json")
        with self.assertRaises(release.ReleaseError):
            redirect.redirect_request(request, None, 302, "Found", {}, "http://example.test/feed.json")

    def test_feed_precedence_preserves_explicit_overrides(self):
        args = argparse.Namespace(feed=None, state_dir=self.directory)
        settings = self.directory / "companion.json"
        with patch.dict(os.environ, {}, clear=True):
            self.assertEqual(scanner.feed_url(args),
                "https://github.com/amilham/core2-spool-scanner/releases/latest/download/feed.json")
            settings.write_bytes(release.json_bytes({"feed_url": "https://saved.example/feed.json"}))
            self.assertEqual(scanner.feed_url(args), "https://saved.example/feed.json")
            os.environ["BAMBU_SCANNER_FEED"] = "https://environment.example/feed.json"
            self.assertEqual(scanner.feed_url(args), "https://environment.example/feed.json")
            args.feed = "https://command.example/feed.json"
            self.assertEqual(scanner.feed_url(args), "https://command.example/feed.json")
            # A higher-priority choice remains usable if an old settings file is malformed.
            settings.write_bytes(b"{broken")
            self.assertEqual(scanner.feed_url(args), "https://command.example/feed.json")
            args.feed = "http://command.example/feed.json"
            with self.assertRaises(release.ReleaseError):
                scanner.feed_url(args)

    def test_download_checks_declared_and_actual_size(self):
        class Response:
            def __init__(self, data, length):
                self.data, self.headers = data, {"Content-Length": length} if length is not None else {}
            def __enter__(self): return self
            def __exit__(self, *args): pass
            def geturl(self): return "https://example.test/asset"
            def read(self, size):
                result, self.data = self.data[:size], self.data[size:]
                return result

        for data, declared, expected, limit in ((b"abcd", "4", 3, 10), (b"abc", None, 4, 10),
                                                (b"abcdef", None, None, 5)):
            opener = type("Opener", (), {"open": lambda self, *a, **kw: Response(data, declared)})()
            with patch.object(release.urllib.request, "build_opener", return_value=opener):
                with self.subTest(data=data), self.assertRaises(release.ReleaseError):
                    release.download("https://example.test/asset", limit, expected_size=expected)

    def test_atomic_write_preserves_an_existing_file(self):
        path = self.directory / "existing.json"
        release.atomic_write(path, b"original")
        with self.assertRaises(FileExistsError):
            release.atomic_write(path, b"replacement")
        self.assertEqual(path.read_bytes(), b"original")
        self.assertEqual(len(list(self.directory.iterdir())), 1)

    def test_release_builder_creates_a_verifiable_feed(self):
        path = self.directory / "catalog.json"
        path.write_bytes(catalog())
        args = argparse.Namespace(base_url="https://example.test/v0.2.0", previous_feed=None,
            firmware=None, firmware_version=None, catalog=path, output=self.directory / "release")
        output = release.build_release(args)
        feed = release.parse_feed((output / "feed.json").read_bytes())
        self.assertEqual(feed["catalog"].url, "https://example.test/v0.2.0/catalog-test.1.json")
        self.assertEqual(feed["catalog"].validate((output / "catalog-test.1.json").read_bytes()), catalog())

    def test_registration_is_bound_to_fresh_uid_and_explicit_write_flag(self):
        value = {"brand": "SUNLU", "name": "PLA Blue", "material_type": "PLA", "color_rgba": "#aabbcc"}
        result = scanner.validate_registration(value, "04112233445566")
        self.assertEqual(result["color_rgba"], "#AABBCC")
        self.assertFalse(result["write_tag"])
        with self.assertRaises(scanner.CompanionError):
            scanner.validate_registration({**value, "tag_uid": "04FFFFFFFFFFFF"}, "04112233445566")
        with self.assertRaises(scanner.CompanionError):
            scanner.validate_registration({**value, "write_tag": True}, "04112233445566")
        self.assertTrue(scanner.validate_registration(value, "04112233445566", write_tag=True)["write_tag"])
        with self.assertRaises(scanner.CompanionError):
            scanner.validate_registration({**value, "diameter_mm": float("nan")}, "04112233445566")

    def test_firmware_versions_compare_prereleases_correctly(self):
        self.assertLess(scanner._semver_key("0.2.0-rc.2"), scanner._semver_key("0.2.0-rc.10"))
        self.assertLess(scanner._semver_key("0.2.0-rc.10"), scanner._semver_key("0.2.0"))
        self.assertLess(scanner._semver_key("0.2.0"), scanner._semver_key("0.3.0"))


class FakeScanner:
    """Protocol peer that validates owner signatures and models committed offsets."""
    def __init__(self, private, *, mtu=247, owner=True):
        self.private = private
        self.mtu_size = mtu
        self.is_connected = True
        self.callback = None
        self.envelope = bytearray()
        self.payload = bytearray()
        self.key = bytearray()
        self.received = []
        self.commits = 0
        self.finished = None
        self.drop_once = None
        self.drop_before_apply = False
        self.fail_recovery_once = False
        self.dropped = False
        self.duplicate_notifications = False
        self.old_ack = None
        self.auto_confirm = False
        self.disconnect_data = False
        self.state = {"protocol": 1, "phase": scanner.IDLE, "session": 0, "next_offset": 0,
            "size": 0, "request": 0, "code": 0, "window_open": True, "has_owner": owner,
            "fingerprint": release.fingerprint(private) if owner else "", "nonce": "11" * 16,
            "firmware": "0.2.0", "catalog": "builtin", "status": "Ready"}

    async def start_notify(self, _uuid, callback): self.callback = callback
    async def stop_notify(self, _uuid): self.callback = None
    async def read_gatt_char(self, _uuid):
        if self.dropped and self.fail_recovery_once:
            self.fail_recovery_once = False
            raise OSError("Simulated lost status read")
        if self.auto_confirm and self.state["phase"] == scanner.CONFIRM_KEY:
            self.state.update(has_owner=True, fingerprint=hashlib.sha256(self.key).hexdigest().upper(),
                              phase=scanner.COMPLETE)
        return release.json_bytes(self.state)

    async def write_gatt_char(self, _uuid, packet, response=True):
        self.received.append(bytes(packet))
        magic, operation, session, offset = scanner.HEADER.unpack_from(packet)
        assert magic == 0xB2 and response and len(packet) <= min(244, self.mtu_size - 3)
        data = packet[scanner.HEADER.size:]
        should_drop = operation == self.drop_once and not self.dropped
        if should_drop and self.drop_before_apply:
            self.dropped = True
            return
        self.state.update(request=operation, session=session, code=0)
        if operation == scanner.MANIFEST_BEGIN:
            self.envelope = bytearray()
            self.state.update(phase=scanner.MANIFEST, next_offset=0, size=offset)
        elif operation in (scanner.MANIFEST_DATA, scanner.DATA, scanner.ENROLL_DATA):
            target = self.envelope if operation == scanner.MANIFEST_DATA else self.payload if operation == scanner.DATA else self.key
            if operation == scanner.ENROLL_DATA:
                self.state.update(phase=scanner.RECEIVING_KEY, size=65)
            if operation == scanner.DATA and self.disconnect_data:
                self.is_connected = False
                raise OSError("Disconnected")
            if offset == len(target):
                target.extend(data)
            elif offset + len(data) == len(target) and target[offset:] == data:
                pass
            else:
                self.state["code"] = 4
            self.state["next_offset"] = len(target)
        elif operation == scanner.ENROLL_COMMIT:
            self.state.update(phase=scanner.CONFIRM_KEY,
                              fingerprint=hashlib.sha256(self.key).hexdigest().upper())
        elif operation == scanner.MANIFEST_COMMIT:
            envelope = release.json_object(bytes(self.envelope))
            manifest = envelope["manifest"].encode()
            try:
                self.private.public_key().verify(bytes.fromhex(envelope["signature"]), manifest,
                                                  ec.ECDSA(hashes.SHA256()))
                self.manifest = release.json_object(manifest)
                assert self.manifest["nonce"] == self.state["nonce"]
                assert self.manifest["hardware"] == release.HARDWARE
                self.payload = bytearray()
                self.state.update(phase=scanner.PAYLOAD, next_offset=0, size=self.manifest["size"])
            except (InvalidSignature, AssertionError):
                self.state.update(phase=scanner.ERROR, code=6)
        elif operation == scanner.COMMIT:
            if self.finished == (session, offset):
                pass
            elif hashlib.sha256(self.payload).hexdigest() != self.manifest["sha256"]:
                self.state.update(phase=scanner.ERROR, code=9)
            else:
                self.commits += 1
                self.finished = session, offset
                self.state.update(phase=scanner.COMPLETE, nonce="22" * 16)
        elif operation == scanner.CANCEL:
            self.state.update(phase=scanner.IDLE, next_offset=0, size=0, code=10)
        elif operation != scanner.STATUS:
            raise AssertionError(operation)
        if should_drop:
            self.dropped = True
            return
        reply = scanner.ACK_HEADER.pack(0xB3, 1, self.state["phase"], self.state["code"], session,
            self.state["next_offset"], self.state["size"], operation, b"\0\0\0")
        if self.duplicate_notifications and self.old_ack:
            self.callback(None, bytearray(self.old_ack))
        self.callback(None, bytearray(reply))
        self.old_ack = reply


class TransportTests(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.private = ec.generate_private_key(ec.SECP256R1())
        self.data = catalog()

    async def transfer(self, fake, private=None):
        async with scanner.UpdateClient(fake, timeout=0.01, attempts=3) as updater:
            await updater.install(artifact(self.data), self.data, private or self.private)
        self.assertEqual(bytes(fake.payload), self.data)
        self.assertEqual(fake.commits, 1)

    async def test_minimum_mtu_transfer(self):
        fake = FakeScanner(self.private, mtu=23)
        await self.transfer(fake)
        self.assertLessEqual(max(map(len, fake.received)), 20)
        self.assertEqual(scanner.HEADER.unpack_from(fake.received[0])[1], scanner.STATUS)

    async def test_negotiated_mtu_and_stale_ack_filtering(self):
        fake = FakeScanner(self.private)
        fake.duplicate_notifications = True
        await self.transfer(fake)
        self.assertGreater(max(map(len, fake.received)), 20)

    async def test_lost_notification_recovers_from_status_without_duplicate_data(self):
        fake = FakeScanner(self.private)
        fake.drop_once = scanner.DATA
        await self.transfer(fake)
        writes = [p for p in fake.received if p[1] == scanner.DATA]
        self.assertEqual(len(writes), 1)

    async def test_lost_ack_and_status_retry_identical_chunk(self):
        fake = FakeScanner(self.private)
        fake.drop_once = scanner.DATA
        fake.fail_recovery_once = True
        await self.transfer(fake)
        writes = [p for p in fake.received if p[1] == scanner.DATA]
        self.assertEqual(len(writes), 2)
        self.assertEqual(writes[0], writes[1])

    async def test_lost_write_retries_without_skipping_bytes(self):
        fake = FakeScanner(self.private)
        fake.drop_once = scanner.DATA
        fake.drop_before_apply = True
        await self.transfer(fake)
        self.assertEqual(len([p for p in fake.received if p[1] == scanner.DATA]), 2)

    async def test_wrong_owner_stops_before_manifest(self):
        fake = FakeScanner(self.private)
        other = ec.generate_private_key(ec.SECP256R1())
        with self.assertRaises(scanner.CompanionError):
            await self.transfer(fake, other)
        self.assertEqual(fake.commits, 0)
        self.assertFalse(fake.envelope)

    async def test_closed_window_prevents_mutation(self):
        fake = FakeScanner(self.private)
        fake.state["window_open"] = False
        with self.assertRaises(scanner.CompanionError):
            await self.transfer(fake)
        self.assertFalse(fake.envelope)

    async def test_final_commit_loss_polls_before_repeating_mutation(self):
        fake = FakeScanner(self.private)
        fake.drop_once = scanner.COMMIT
        fake.fail_recovery_once = True
        await self.transfer(fake)
        self.assertEqual(len([p for p in fake.received if p[1] == scanner.COMMIT]), 1)

    async def test_slow_commit_gets_time_without_filling_command_queue(self):
        class SlowScanner(FakeScanner):
            async def write_gatt_char(self, uuid, packet, response=True):
                if packet[1] == scanner.COMMIT:
                    async def finish():
                        await asyncio.sleep(0.1)
                        await super(SlowScanner, self).write_gatt_char(uuid, packet, response)
                    asyncio.create_task(finish())
                    return
                await super().write_gatt_char(uuid, packet, response)

        fake = SlowScanner(self.private)
        await self.transfer(fake)
        self.assertEqual(len([p for p in fake.received if p[1] == scanner.COMMIT]), 1)

    async def test_second_mutation_uses_the_rotated_nonce(self):
        fake = FakeScanner(self.private)
        async with scanner.UpdateClient(fake, timeout=0.01) as updater:
            await updater.install(artifact(self.data), self.data, self.private)
            self.assertEqual(fake.manifest["nonce"], "11" * 16)
            await updater.install(artifact(self.data), self.data, self.private)
            self.assertEqual(fake.manifest["nonce"], "22" * 16)
        self.assertEqual(fake.commits, 2)

    async def test_disconnect_keeps_commit_unconfirmed(self):
        fake = FakeScanner(self.private)
        fake.disconnect_data = True
        with self.assertRaises(scanner.CompanionError):
            await self.transfer(fake)
        self.assertEqual(fake.commits, 0)

    async def test_enrollment_waits_for_matching_physical_confirmation(self):
        fake = FakeScanner(self.private, mtu=23, owner=False)
        fake.auto_confirm = True
        async with scanner.UpdateClient(fake, timeout=0.01) as updater:
            result = await updater.enroll(self.private)
        self.assertTrue(result["has_owner"])
        self.assertEqual(bytes(fake.key), release.public_key_bytes(self.private))

    async def test_enrollment_recovers_a_commit_ack_lost_before_confirmation(self):
        fake = FakeScanner(self.private, owner=False)
        fake.drop_once = scanner.ENROLL_COMMIT
        fake.auto_confirm = True
        async with scanner.UpdateClient(fake, timeout=0.01) as updater:
            result = await updater.enroll(self.private)
        self.assertTrue(result["has_owner"])

    async def test_boot_confirmation_waits_for_trial_health_commit(self):
        state = FakeScanner(self.private).state
        reads = []

        class BootClient:
            def __init__(self, *args, **kwargs): pass
            async def __aenter__(self): return self
            async def __aexit__(self, *args): pass
            async def read_gatt_char(self, uuid):
                reads.append(uuid)
                return release.json_bytes({**state, "trial_boot": len(reads) == 1})

        with patch.dict(sys.modules, {"bleak": SimpleNamespace(BleakClient=BootClient)}), \
             patch.object(scanner.asyncio, "sleep", new=AsyncMock()):
            result = await scanner.confirm_firmware_boot(object(), "0.2.0", release.fingerprint(self.private), timeout=1)
        self.assertTrue(result)
        self.assertEqual(len(reads), 2)


if __name__ == "__main__":
    unittest.main()
