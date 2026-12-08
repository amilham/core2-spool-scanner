#!/usr/bin/env python3
"""Build the portable device code and verify fixtures, identities and HKDF.

Requires Python 3 and a C++11 compiler (CXX defaults to g++); uses only Python's
standard library. Set BAMBU_TEST_SANITIZE=1 for undefined-behavior sanitizer.
Each named unittest is counted once; parameter sets use unittest subtests.
"""
# SPDX-License-Identifier: GPL-3.0-only
import hashlib
import hmac
import json
import math
import os
from pathlib import Path
import re
import shlex
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
FIXTURES = ROOT / "tests" / "fixtures"
ALL_DATA = 0x7777777777777777
REQUIRED = (1 << 1) | (1 << 2) | (1 << 4) | (1 << 5)
SALT = bytes.fromhex("9A759CF2C4F7CAFF222CB9769B41BC96")


def reference_keys(uid, info=b"RFID-A\0", salt=SALT):
    """RFC 5869 extract/expand, independent Python SHA-256/HMAC primitives.

    Parameters match Bambu-Research-Group/RFID-Tag-Guide/deriveKeys.py:
    HKDF(uid, 6, master, SHA256, 16, context=b"RFID-A\\0").
    """
    prk = hmac.new(salt, uid, hashlib.sha256).digest()
    result, previous = b"", b""
    for counter in range(1, 4):
        previous = hmac.new(prk, previous + info + bytes([counter]), hashlib.sha256).digest()
        result += previous
    return result


EXPECTED = {
    "Bambu_pink.nfc": {
        "uid": "F58120A3", "spool_id": "9C0DD508634743EA9EAF252E44358938",
        "material_id": "GFA00", "variant_id": "A00-R3", "filament_code": "10204",
        "color_name": "Hot Pink", "material_type": "PLA", "detailed_type": "PLA Basic",
        "color_rgba": "#F5547CFF", "drying_temperature_c": 55, "drying_hours": 8,
        "hotend_min_c": 190, "hotend_max_c": 230, "production_date_raw": "2025_07_21_14_17",
        "production_code": "25_07_21_14", "width": 32.12, "length": 330,
    },
    "Bambu_red.nfc": {
        "uid": "FDEE5A3E", "spool_id": "1D52899CEF2441EA817729CFC590CF1A",
        "material_id": "GFA01", "variant_id": "A01-R4", "filament_code": "11202",
        "color_name": "Dark Red", "material_type": "PLA", "detailed_type": "PLA Matte",
        "color_rgba": "#BB3D43FF", "drying_temperature_c": 55, "drying_hours": 8,
        "hotend_min_c": 190, "hotend_max_c": 230, "production_date_raw": "2025_10_06_09_19",
        "production_code": "A2510060040", "width": 11.49, "length": 315,
    },
    "Bambu_wood.nfc": {
        "uid": "14FF06D5", "spool_id": "A125D3ED6F664AEB94D3DA558DE8D6B6",
        "material_id": "GFA16", "variant_id": "A16-W0", "filament_code": "13106",
        "color_name": "White Oak", "material_type": "PLA", "detailed_type": "PLA Wood",
        "color_rgba": "#D6CCA3FF", "drying_temperature_c": 60, "drying_hours": 6,
        "hotend_min_c": 190, "hotend_max_c": 230, "production_date_raw": "2024_12_04_18_34",
        "production_code": "24_12_04_18", "width": 15.36, "length": 330,
    },
    "Bambu_abs.nfc": {
        "uid": "97EF5001", "spool_id": "AEE8CB9EE9F54728934214526C535A70",
        "material_id": "GFB00", "variant_id": "B00-D1", "filament_code": "40102",
        "color_name": "Silver", "material_type": "ABS", "detailed_type": "ABS",
        "color_rgba": "#87909AFF", "drying_temperature_c": 80, "drying_hours": 8,
        "hotend_min_c": 240, "hotend_max_c": 270, "production_date_raw": "2025_05_15_14_32",
        "production_code": "25_05_15_14", "width": 66.25, "length": 398,
    },
    "Bambu_petg.nfc": {
        "uid": "37E42B2A", "spool_id": "D185CD49F5B04C87AB4F1637A6C61399",
        "material_id": "GFG02", "variant_id": "G02-K0", "filament_code": "33102",
        "color_name": "Black", "material_type": "PETG", "detailed_type": "PETG HF",
        "color_rgba": "#000000FF", "drying_temperature_c": 65, "drying_hours": 8,
        "hotend_min_c": 230, "hotend_max_c": 260, "production_date_raw": "2025_06_23_10_46",
        "production_code": "20250623", "width": 6.66, "length": 325,
    },
    "Bambu_translucent_blu.nfc": {
        "uid": "4709E27A", "spool_id": "566E769BF1F54CA5B33D5C6367736D36",
        "material_id": "GFG01", "variant_id": "G01-B0", "filament_code": "32600",
        "color_name": "Translucent Light Blue", "material_type": "PETG",
        "detailed_type": "PETG Translucent", "color_rgba": "#61B0FF80",
        "drying_temperature_c": 65, "drying_hours": 8, "hotend_min_c": 230,
        "hotend_max_c": 260, "production_date_raw": "2025_08_19_09_52",
        "production_code": "20250819", "width": 2.01, "length": 330,
    },
}


class BambuCoreTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory(prefix="bambu-native-")
        cls.addClassCleanup(cls.build.cleanup)
        cls.executable = Path(cls.build.name) / "native_cli"
        flags = ["-std=c++11", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic"]
        if os.environ.get("BAMBU_TEST_SANITIZE") == "1":
            flags += ["-fsanitize=undefined", "-fno-sanitize-recover=undefined"]
        command = shlex.split(os.environ.get("CXX", "g++")) + flags + [
            "-I", str(ROOT / "lib/BambuCore/src"),
            str(ROOT / "tests/native_cli.cpp"),
            str(ROOT / "lib/BambuCore/src/BambuCore.cpp"),
            str(ROOT / "lib/BambuCore/src/BambuKeys.cpp"),
            "-o", str(cls.executable),
        ]
        subprocess.run(command, check=True, cwd=ROOT)

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="bambu-fixture-")
        self.addCleanup(self.temp.cleanup)
        self.fixture = FIXTURES / "Bambu_pink.nfc"
        self.base = self.fixture.read_text()
        self.mutation_count = 0

    def run_cli(self, *arguments):
        return subprocess.run([str(self.executable), *map(str, arguments)],
                              capture_output=True, text=True, check=False)

    def decode(self, path=None, mask=None, uid=None):
        arguments = ["decode", path or self.fixture]
        if mask is not None:
            arguments += ["--mask", f"{mask:016X}"]
        if uid is not None:
            arguments += ["--uid", uid]
        process = self.run_cli(*arguments)
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertEqual(process.stderr, "")

        def invalid_constant(value):
            raise ValueError(f"Nonstandard JSON number: {value}")

        return json.loads(process.stdout, parse_constant=invalid_constant)

    def rejected(self, path=None, mask=None, uid=None, message=None):
        arguments = ["decode", path or self.fixture]
        if mask is not None:
            arguments += ["--mask", f"{mask:016X}"]
        if uid is not None:
            arguments += ["--uid", uid]
        process = self.run_cli(*arguments)
        self.assertEqual(process.returncode, 2, process.stderr)
        self.assertEqual(process.stdout, "")
        self.assertTrue(process.stderr.strip())
        if message:
            self.assertIn(message, process.stderr)

    def block(self, number):
        match = re.search(rf"^Block {number}: (.+)$", self.base, re.MULTILINE)
        return bytearray.fromhex(match.group(1))

    def changed(self, updates):
        content = self.base
        for number, value in updates.items():
            if not isinstance(value, str):
                self.assertEqual(len(value), 16)
                value = bytes(value).hex(" ").upper()
            content, count = re.subn(rf"^Block {number}: .+$", f"Block {number}: {value}",
                                    content, flags=re.MULTILINE)
            self.assertEqual(count, 1)
        self.mutation_count += 1
        path = Path(self.temp.name) / f"changed-{self.mutation_count}.nfc"
        path.write_text(content)
        return path

    def text(self, value, size=16):
        encoded = value.encode("ascii")
        self.assertLessEqual(len(encoded), size)
        return encoded.ljust(size, b"\0")

    def assert_fixture(self, filename):
        expected = EXPECTED[filename]
        record = self.decode(FIXTURES / filename)
        for field, value in expected.items():
            if field not in ("uid", "width", "length"):
                self.assertEqual(record[field], value, field)
        self.assertEqual(record["schema_version"], 1)
        self.assertEqual(record["identity_source"], "tray_id")
        self.assertEqual(record["tray_id"], expected["spool_id"])
        self.assertEqual(record["tag_uids"], [expected["uid"]])
        self.assertEqual(record["nominal_weight_g"], 1000)
        self.assertIsNone(record["remaining_weight_g"])
        self.assertEqual(record["diameter_mm"], 1.75)
        date = expected["production_date_raw"]
        self.assertEqual(record["production_date"],
                         date[:4] + "-" + date[5:7] + "-" + date[8:10] + "T" + date[11:13] + ":" + date[14:])
        self.assertTrue(record["capture_complete"])
        self.assertEqual(record["block_read_mask"], f"{ALL_DATA:016X}")
        self.assertEqual(len(record["raw_blocks"]), 64)
        self.assertEqual(record["raw_blocks"][9], expected["spool_id"])
        self.assertEqual(record["raw_blocks"][0][:8], expected["uid"])
        for block in range(64):
            if block % 4 == 3:
                self.assertIsNone(record["raw_blocks"][block])
            else:
                self.assertRegex(record["raw_blocks"][block], r"^[0-9A-F]{32}$")
        self.assertEqual(record["color_count"], 1)
        self.assertIsNone(record["secondary_color_rgba"])
        self.assertAlmostEqual(record["experimental"]["nozzle_diameter_mm"], 0.2, places=6)
        self.assertAlmostEqual(record["experimental"]["spool_width_mm"], expected["width"], places=4)
        self.assertEqual(record["experimental"]["filament_length_m"], expected["length"])
        self.assertNotIn("spool_width_mm", record)
        self.assertNotIn("serial_number", record)

    def test_required_blocks_must_be_marked_read(self):
        for block in (1, 2, 4, 5):
            with self.subTest(block=block):
                self.rejected(mask=ALL_DATA & ~(1 << block), message="required blocks")
        self.rejected(mask=0, message="required blocks")

    def test_minimum_capture_preserves_optional_unknowns(self):
        record = self.decode(mask=REQUIRED)
        self.assertEqual(record["spool_id"], "UID_F58120A3")
        self.assertEqual(record["identity_source"], "tag_uid")
        for field in ("tray_id", "production_date", "production_date_raw", "production_code",
                      "drying_temperature_c", "drying_hours", "hotend_min_c", "hotend_max_c",
                      "color_count", "secondary_color_rgba", "remaining_weight_g"):
            self.assertIsNone(record[field], field)
        self.assertFalse(record["capture_complete"])
        self.assertEqual(record["block_read_mask"], "0000000000000036")
        self.assertIsNone(record["raw_blocks"][0])
        self.assertIsNone(record["raw_blocks"][9])
        for field in ("nozzle_diameter_mm", "nozzle_diameter_raw_hex", "spool_width_mm",
                      "spool_width_raw", "filament_length_m", "bed_temperature_type", "bed_temperature_c"):
            self.assertIsNone(record["experimental"][field], field)

    def test_partial_capture_high_mask_bit(self):
        record = self.decode(mask=ALL_DATA & ~(1 << 62))
        self.assertFalse(record["capture_complete"])
        self.assertIsNone(record["raw_blocks"][62])
        self.assertEqual(record["spool_id"], EXPECTED["Bambu_pink.nfc"]["spool_id"])

    def test_mask_highest_bit_formats_without_truncation(self):
        record = self.decode(mask=ALL_DATA | (1 << 63))
        self.assertTrue(record["capture_complete"])
        self.assertEqual(record["block_read_mask"], "F777777777777777")
        self.assertRegex(record["raw_blocks"][63], r"^[0-9A-F]{32}$")

    def test_blank_tray_ids_use_uid_identity(self):
        for fill in (0, 255):
            with self.subTest(fill=fill):
                record = self.decode(self.changed({9: bytes([fill]) * 16}))
                self.assertEqual(record["spool_id"], "UID_F58120A3")
                self.assertEqual(record["identity_source"], "tag_uid")
                self.assertIsNone(record["tray_id"])
                self.assertIsNotNone(record["raw_blocks"][9])

    def test_tray_id_preserves_internal_zero_bytes(self):
        tray = bytes.fromhex("0011223300556677889900BBCCDDEE00")
        record = self.decode(self.changed({9: tray}))
        self.assertEqual(record["spool_id"], tray.hex().upper())
        self.assertEqual(len(record["spool_id"]), 32)

    def test_two_tag_uids_share_one_spool_identity(self):
        first = self.decode()
        second = self.decode(uid="01ABCDEF")
        self.assertEqual(first["spool_id"], second["spool_id"])
        self.assertNotEqual(first["tag_uids"], second["tag_uids"])

    def test_matching_filament_preserves_different_spool_identities(self):
        first = self.decode()
        tray = self.block(9)
        tray[15] ^= 1
        second = self.decode(self.changed({9: tray}))
        self.assertEqual(first["variant_id"], second["variant_id"])
        self.assertNotEqual(first["spool_id"], second["spool_id"])

    def test_unknown_material_and_full_eight_byte_ids(self):
        record = self.decode(self.changed({
            1: b"ABCDEF12GF123456", 2: self.text("UNLISTED-X"), 4: self.text("New material"),
        }))
        self.assertEqual(record["material_id"], "GF123456")
        self.assertEqual(record["variant_id"], "ABCDEF12")
        self.assertEqual(record["material_type"], "UNLISTED-X")
        self.assertEqual(record["detailed_type"], "New material")
        self.assertIsNone(record["filament_code"])
        self.assertIsNone(record["color_name"])
        self.assertEqual(record["color_rgba"], "#F5547CFF")

    def test_cyan_observed_variant_alias_preserves_tag_fields(self):
        # Observed Core2 scan: A00-B08 / GFA00 / #0086D6FF.
        # The RFID library documents both A00-B08 and A00-B8 as Cyan 10603.
        for variant in ("A00-B08", "A00-B8"):
            with self.subTest(variant=variant):
                identifiers = self.text(variant, 8) + self.text("GFA00", 8)
                color_block = bytes.fromhex("0086D6FFE80300000000E03F00000000")
                record = self.decode(self.changed({1: identifiers, 5: color_block}))
                self.assertEqual(record["variant_id"], variant)
                self.assertEqual(record["material_id"], "GFA00")
                self.assertEqual(record["color_rgba"], "#0086D6FF")
                self.assertEqual(record["color_name"], "Cyan")
                self.assertEqual(record["filament_code"], "10603")
                self.assertEqual(record["raw_blocks"][1], identifiers.hex().upper())
                self.assertEqual(record["raw_blocks"][5], color_block.hex().upper())

    def test_json_quotes_and_backslashes_round_trip(self):
        material = 'P"L\\A'
        detailed = 'PLA "Red\\Blue"'
        production = 'run "A"\\lot 7'
        record = self.decode(self.changed({2: self.text(material), 4: self.text(detailed),
                                          13: self.text(production)}))
        self.assertEqual(record["material_type"], material)
        self.assertEqual(record["detailed_type"], detailed)
        self.assertEqual(record["production_code"], production)

    def test_material_signature_is_required(self):
        identifiers = self.block(1)
        identifiers[8:10] = b"XX"
        self.rejected(self.changed({1: identifiers}), message="GF material ID")

    def test_required_text_rejects_nonprintable_and_hidden_suffix(self):
        for block in (b"PLA\x1f" + bytes(12), b"PLA\x00hidden" + bytes(6), bytes(16), b" " * 16):
            with self.subTest(block=block):
                self.rejected(self.changed({4: block}), message="printable text")

    def test_nonfinite_and_implausible_diameter_rejected(self):
        for value in (math.nan, math.inf, -math.inf, -1.75, 0, 1.5, 2.5, 3.1, 100000):
            with self.subTest(value=value):
                block = self.block(5)
                block[8:12] = struct.pack("<f", value)
                self.rejected(self.changed({5: block}), message="diameter")

    def test_supported_diameter_range_edges(self):
        for value in (1.6, 2.0, 2.7, 3.0):
            with self.subTest(value=value):
                block = self.block(5)
                block[8:12] = struct.pack("<f", value)
                self.assertAlmostEqual(self.decode(self.changed({5: block}))["diameter_mm"], value)

    def test_nonfinite_optional_nozzle_stays_null_with_raw_bytes(self):
        block = self.block(8)
        block[12:16] = struct.pack("<f", math.nan)
        record = self.decode(self.changed({8: block}))
        self.assertIsNone(record["experimental"]["nozzle_diameter_mm"])
        self.assertEqual(record["experimental"]["nozzle_diameter_raw_hex"], block[12:16].hex().upper())
        self.assertEqual(record["raw_blocks"][8], block.hex().upper())

    def test_invalid_dates_keep_raw_text(self):
        for value in ("2025_02_29_12_30", "2025_02_30_12_30", "2025_13_01_12_30",
                      "2025_01_01_24_30", "2025_01_01_12_60", "factory batch 42"):
            with self.subTest(value=value):
                record = self.decode(self.changed({12: self.text(value)}))
                self.assertIsNone(record["production_date"])
                self.assertEqual(record["production_date_raw"], value)

    def test_leap_day_formats_without_inventing_timezone(self):
        record = self.decode(self.changed({12: self.text("2024_02_29_23_59")}))
        self.assertEqual(record["production_date"], "2024-02-29T23:59")

    def test_binary_optional_text_preserves_raw_block(self):
        block = bytes(range(16))
        record = self.decode(self.changed({13: block}))
        self.assertIsNone(record["production_code"])
        self.assertEqual(record["raw_blocks"][13], block.hex().upper())

    def test_synthetic_secondary_color_uses_reverse_abgr(self):
        block = struct.pack("<HH", 2, 2) + bytes.fromhex("80332211") + bytes(8)
        record = self.decode(self.changed({16: block}))
        self.assertEqual(record["color_count"], 2)
        self.assertEqual(record["secondary_color_rgba"], "#11223380")
        self.assertEqual(record["color_rgba"], "#F5547CFF")

    def test_unknown_color_format_preserves_raw_block(self):
        block = struct.pack("<HH", 99, 2) + bytes.fromhex("80332211") + bytes(8)
        record = self.decode(self.changed({16: block}))
        self.assertIsNone(record["color_count"])
        self.assertIsNone(record["secondary_color_rgba"])
        self.assertEqual(record["raw_blocks"][16], block.hex().upper())

    def test_unknown_required_byte_does_not_become_zero(self):
        values = self.block(5).hex(" ").split()
        values[1] = "??"
        self.rejected(self.changed({5: " ".join(values)}), message="required blocks")

    def test_unknown_identity_byte_uses_uid_fallback(self):
        values = self.block(9).hex(" ").split()
        values[2] = "??"
        record = self.decode(self.changed({9: " ".join(values)}))
        self.assertEqual(record["spool_id"], "UID_F58120A3")
        self.assertIsNone(record["raw_blocks"][9])

    def test_long_uid_fallback_preserves_all_bytes(self):
        for uid in ("04112233445566", "0102030405060708090A"):
            with self.subTest(uid=uid):
                record = self.decode(mask=REQUIRED, uid=uid)
                self.assertEqual(record["spool_id"], "UID_" + uid)
                self.assertEqual(record["tag_uids"], [uid])

    def test_invalid_uid_lengths_rejected(self):
        for uid in ("", "01", "010203", "0102030405", "0102030405060708"):
            with self.subTest(uid=uid):
                self.rejected(uid=uid, message="UID length")

    def test_api_invalid_arguments_and_stale_output(self):
        process = self.run_cli("api-contract")
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertEqual(process.stdout, "OK\n")

    def test_hkdf_known_answer_all_sixteen_sectors(self):
        expected = (
            "94CB3D8B9CC05871B6F59A010CAA722331552B9B3A43E1A3585ED9430E37CBE2DFB1"
            "5D4770AB21FAF5CF71C35F754531CD692B89606D71E70AC5718D832504A5B8E70229"
            "A91540BC08ECCB2C9235B43140291B6A55C4B87E1E9D5E1E07E2F2F5"
        )
        process = self.run_cli("keys", "F58120A3")
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertEqual(process.stdout.strip(), expected)
        self.assertEqual(len(bytes.fromhex(expected)), 16 * 6)

    def test_hkdf_matches_independent_python_reference(self):
        uids = [record["uid"] for record in EXPECTED.values()] + [
            "00000000", "FFFFFFFF", "04112233445566", "0102030405060708090A",
        ]
        for uid in uids:
            with self.subTest(uid=uid):
                process = self.run_cli("keys", uid)
                self.assertEqual(process.returncode, 0, process.stderr)
                self.assertEqual(bytes.fromhex(process.stdout), reference_keys(bytes.fromhex(uid)))

    def test_hkdf_uid_order_and_info_terminator(self):
        uid = bytes.fromhex("F58120A3")
        actual = bytes.fromhex(self.run_cli("keys", uid.hex()).stdout)
        self.assertEqual(actual, reference_keys(uid))
        self.assertNotEqual(actual, reference_keys(uid[::-1]))
        self.assertNotEqual(actual, reference_keys(uid, info=b"RFID-A"))
        self.assertNotEqual(actual, reference_keys(SALT, salt=uid))


def fixture_test(filename):
    def test(self):
        self.assert_fixture(filename)
    return test


for fixture in EXPECTED:
    setattr(BambuCoreTests, "test_real_fixture_" + Path(fixture).stem.lower(), fixture_test(fixture))


if __name__ == "__main__":
    unittest.main(verbosity=2)
