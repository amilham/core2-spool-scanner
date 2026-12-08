#!/usr/bin/env python3
"""Compile and exercise the actual portable Type2Tags parser and NDEF encoder."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import random
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FIXTURES = ROOT / "tests/type2/fixtures"
CASES = []


def test(name):
    def register(fn):
        CASES.append((name, fn))
        return fn
    return register


def check(condition, message="assertion failed"):
    if not condition:
        raise AssertionError(message)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--arduinojson", type=Path,
                        default=ROOT / ".pio/libdeps/core2/ArduinoJson/src")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="type2-tests-") as temp:
        tmp = Path(temp)
        binary = tmp / "type2-native"
        flags = ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-pedantic"]
        if os.environ.get("BAMBU_TEST_SANITIZE") == "1":
            flags[1] = "-O0"
            flags += ["-fsanitize=undefined", "-fno-sanitize-recover=all", "-g"]
        subprocess.run(["g++", *flags, "-I" + str(ROOT / "lib/Type2Tags/src"),
                        "-I" + str(args.arduinojson.resolve()),
                        str(ROOT / "tests/type2/native_cli.cpp"),
                        str(ROOT / "lib/Type2Tags/src/Type2Tags.cpp"),
                        "-o", str(binary)], check=True)

        def command(*values):
            return json.loads(subprocess.check_output([str(binary), *map(str, values)], text=True))

        def decode(data, *options):
            path = tmp / "tag.bin"
            path.write_bytes(data)
            return command("decode", path, *options)

        def fixture(name, *options):
            return command("decode", FIXTURES / (name + ".bin"), *options)

        def encode(value, capacity=496):
            path = tmp / "payload.json"
            path.write_bytes(value if isinstance(value, bytes) else
                             (value if isinstance(value, str) else json.dumps(value)).encode())
            return command("encode", path, capacity)

        def blank(size=540):
            data = bytearray(size)
            data[:8] = bytes.fromhex("041122BB33445566")
            data[12:16] = bytes.fromhex({180: "E1101200", 540: "E1103E00", 924: "E1106D00"}[size])
            return data

        def with_ndef(payload, size=540):
            e = encode(payload, {180: 144, 540: 496, 924: 872}[size])
            check(e["ok"], e["error"])
            data = blank(size)
            value = bytes.fromhex(e["hex"])
            data[16:16 + len(value)] = value
            return data

        basic = {"protocol": "openspool", "version": "1.0", "type": "PLA",
                 "color_hex": "FFAABB", "brand": "Polymaker", "min_temp": "190", "max_temp": "230"}

        expected_hashes = {
            "elegoo_grey_pla": "be87db0725416f0904f6b079f593ae688c26f55ff92498dcfe2269dc9d1ce42b",
            "elegoo_red_pla": "63dc65fa76bb69b02f2b79576fc7022a54f32d20a2dc8673f406e03c2c3a177e",
            "elegoo_dark_blue_pla": "5145052a1e3ddbf53335e699aa60c8f33ef0c41ff446d6ae57c30172951233c9",
            "sunlu_roasted_chestnut_tigertag_plus": "3d6d3ff830928ec861cd5708970717cdf5ea11ccb1a949018580369ccaa3911d",
            "elegoo_grey_tigertag": "67fd8a657ea9ff1004fb5545515e49cb4e5e9c9a2e8a38bd675b8d63664580fb",
        }

        @test("five original binary fixtures retain pinned SHA-256 hashes")
        def _():
            for name, digest in expected_hashes.items():
                check(hashlib.sha256((FIXTURES / (name + ".bin")).read_bytes()).hexdigest() == digest, name)

        for name, uid, color in [
            ("elegoo_grey_pla", "537EC000A00004", "#747C7EFF"),
            ("elegoo_red_pla", "535CBAA6740001", "#FF0000FF"),
            ("elegoo_dark_blue_pla", "5356AEA6740001", "#106DD7FF"),
        ]:
            @test("actual ELEGOO factory sample: " + name)
            def _(name=name, uid=uid, color=color):
                value = fixture(name)
                check(value["ok"] and not value["needs_registration"])
                r = value["record"]
                expected = {"brand": "ELEGOO", "format": "elegoo_canvas", "material_type": "PLA",
                            "detailed_type": "PLA", "material_id": "00", "variant_id": "0000",
                            "color_rgba": color, "weight_g": 1000, "diameter_mm": 1.75,
                            "hotend_min_c": 190, "hotend_max_c": 230, "tag_uid": uid,
                            "spool_id": "UID_" + uid, "capture_complete": True,
                            "manufacturer_serial": None, "production_date": None,
                            "production_date_raw": "0036C800", "remaining_weight_g": None}
                for key, wanted in expected.items(): check(r[key] == wanted, f"{name} {key}: {r[key]}")
                check(len(r["raw_pages"]) == 36 and r["pages_read"] == 36)

        @test("actual SUNLU TigerTag+ retains raw color/product, timestamp and unverified signature")
        def _():
            r = fixture("sunlu_roasted_chestnut_tigertag_plus")["record"]
            expected = {"brand": "SUNLU", "format": "tigertag_plus", "material_id": "954B",
                        "variant_id": "E945086E", "material_type": "PLA", "detailed_type": "PLA Basic",
                        "color_rgba": "#3E2B2EFF", "nominal_weight_g": 1000, "diameter_mm": 1.75,
                        "hotend_min_c": 200, "hotend_max_c": 240, "drying_temperature_c": 50,
                        "drying_hours": 6, "bed_min_c": 50, "bed_max_c": 60,
                        "production_date": "2025-09-28T07:01:01Z", "remaining_weight_g": None}
            for key, wanted in expected.items(): check(r[key] == wanted, key)
            check(r["tigertag"]["signature_status"] == "present_unverified")
            check(r["tigertag"]["reported_remaining_weight_g"] is None)

        @test("actual basic TigerTag on NTAG215, without assigned product or signature")
        def _():
            r = fixture("elegoo_grey_tigertag")["record"]
            check(r["format"] == "tigertag" and r["brand"] == "ELEGOO")
            check(r["color_rgba"] == "#BCBCBCFF" and r["material_type"] == "PLA")
            check(r["variant_id"] == "FFFFFFFF" and r["manufacturer_product_id"] is None)
            check(r["tigertag"]["signature_status"] == "absent")
            check(len(r["raw_pages"]) == 126 and r["user_memory_bytes"] == 504)

        @test("same product contents on different UIDs remain separate inventory items")
        def _():
            a = fixture("elegoo_grey_pla")["record"]
            b = fixture("elegoo_grey_pla", "--uid", "04112233445566")["record"]
            check(a["spool_id"] != b["spool_id"] and a["color_rgba"] == b["color_rgba"])
            check(b["manufacturer_serial"] is None)

        @test("ELEGOO missing required page retains diagnostics and prompts registration")
        def _():
            r = fixture("elegoo_grey_pla", "--omit", "20")["record"]
            check(r["format"] == "elegoo_canvas" and r["needs_registration"])
            check(r["color_rgba"] is None and r["material_type"] is None and not r["capture_complete"])
            check(r["raw_pages"][16] is None)

        @test("missing optional ELEGOO production page preserves readable material")
        def _():
            r = fixture("elegoo_red_pla", "--omit", "24")["record"]
            check(not r["needs_registration"] and r["material_type"] == "PLA")
            check(r["production_date_raw"] is None and not r["capture_complete"])

        @test("malformed packed-decimal ELEGOO material prompts review")
        def _():
            d = bytearray((FIXTURES / "elegoo_grey_pla.bin").read_bytes())
            d[0x49] = 0x8A
            r = decode(d)["record"]
            check(r["needs_registration"] and r["material_type"] is None)

        @test("implausible ELEGOO diameter is retained only as raw data")
        def _():
            d = bytearray((FIXTURES / "elegoo_grey_pla.bin").read_bytes())
            d[0x5C:0x5E] = b"\xff\xff"
            check(decode(d)["record"]["diameter_mm"] is None)

        @test("future ELEGOO subtype retains actual material and raw subtype")
        def _():
            d = bytearray((FIXTURES / "elegoo_grey_pla.bin").read_bytes())
            d[0x4D] = 0xFE
            r = decode(d)["record"]
            check(not r["needs_registration"] and r["variant_id"] == "00FE" and r["material_type"] == "PLA")

        @test("TigerTag missing required page prompts review without fabricated fields")
        def _():
            r = fixture("sunlu_roasted_chestnut_tigertag_plus", "--omit", "8")["record"]
            check(r["needs_registration"] and r["color_rgba"] is None and not r["capture_complete"])

        @test("partial signature stays unread while core TigerTag metadata survives")
        def _():
            r = fixture("sunlu_roasted_chestnut_tigertag_plus", "--omit", "30")["record"]
            check(not r["needs_registration"] and r["material_type"] == "PLA")
            check(r["tigertag"]["signature_status"] == "unread")

        @test("unknown TigerTag material/brand/diameter/unit retain IDs and null unknown values")
        def _():
            d = bytearray((FIXTURES / "sunlu_roasted_chestnut_tigertag_plus.bin").read_bytes())
            d[0x18:0x1A] = b"\xff\xfe"
            d[0x1D:0x20] = b"\xff\xff\xfe"
            d[0x27] = 0xFE
            r = decode(d)["record"]
            check(not r["needs_registration"] and r["material_id"] == "FFFE")
            for key in ("brand", "material_type", "diameter_mm", "weight_g"): check(r[key] is None, key)

        @test("resin type avoids interpreting curing fields as filament temperatures")
        def _():
            d = bytearray((FIXTURES / "sunlu_roasted_chestnut_tigertag_plus.bin").read_bytes())
            d[0x1C] = 173
            r = decode(d)["record"]
            check(r["needs_registration"] and r["drying_hours"] is None and r["diameter_mm"] is None)

        @test("zero TigerTag timestamp remains unknown")
        def _():
            d = bytearray((FIXTURES / "sunlu_roasted_chestnut_tigertag_plus.bin").read_bytes())
            d[0x30:0x34] = bytes(4)
            check(decode(d)["record"]["production_date"] is None)

        @test("largest timestamp uses a 64-bit-safe date conversion beyond 2038")
        def _():
            import datetime
            d = bytearray((FIXTURES / "sunlu_roasted_chestnut_tigertag_plus.bin").read_bytes())
            d[0x30:0x34] = b"\xff" * 4
            wanted = (datetime.datetime(2000, 1, 1, tzinfo=datetime.timezone.utc) +
                      datetime.timedelta(seconds=0xFFFFFFFF)).strftime("%Y-%m-%dT%H:%M:%SZ")
            check(decode(d)["record"]["production_date"] == wanted)

        @test("TigerTag reported remaining quantity stays separate from current measured mass")
        def _():
            d = bytearray((FIXTURES / "sunlu_roasted_chestnut_tigertag_plus.bin").read_bytes())
            d[0x5C:0x5F] = (450).to_bytes(3, "big")
            r = decode(d)["record"]
            check(r["tigertag"]["reported_remaining_weight_g"] == 450 and r["remaining_weight_g"] is None)

        @test("malformed UTF-8 TigerTag message yields valid JSON and raw retention")
        def _():
            d = bytearray((FIXTURES / "sunlu_roasted_chestnut_tigertag_plus.bin").read_bytes())
            d[0x40:0x43] = b"\xed\xa0\x80"
            check(decode(d)["record"]["tigertag"]["message"] is None)

        @test("blank NTAG215/216 prompts registration and is eligible for explicit writing")
        def _():
            for size in (540, 924):
                r = decode(blank(size))["record"]
                check(r["format"] == "unknown" and r["needs_registration"] and r["tag_blank"])
                check(r["writable_blank"] and r["capture_complete"])

        @test("blank NTAG213 registers by UID and stays outside writer scope")
        def _():
            r = decode(blank(180))["record"]
            check(r["tag_blank"] and r["needs_registration"] and not r["writable_blank"])

        @test("empty NDEF TLV is accepted as blank")
        def _():
            d = blank(); d[16:20] = bytes.fromhex("0300FE00")
            check(decode(d)["record"]["writable_blank"])

        @test("hidden data beyond empty NDEF prevents overwriting")
        def _():
            d = blank(); d[16:20] = bytes.fromhex("0300FE00"); d[500] = 1
            check(not decode(d)["record"]["writable_blank"])

        @test("CC read-only state and static locks prevent writing")
        def _():
            for pos, value in ((15, 15), (10, 1), (11, 1)):
                d = blank(); d[pos] = value
                check(not decode(d)["record"]["writable_blank"])

        @test("partial blank captures prevent writing")
        def _():
            check(not decode(blank(), "--omit", "100")["record"]["writable_blank"])

        @test("valid CC fallback reads bounded memory while writer requires known NTAG")
        def _():
            r = decode(blank(), "--no-version")["record"]
            check(r["memory_capacity_source"] == "capability_container" and len(r["raw_pages"]) == 124)
            check(r["capture_complete"] and not r["writable_blank"])

        @test("unknown capacity yields system/UID diagnostic without guessed user pages")
        def _():
            d = blank(); d[12:16] = bytes(4)
            r = decode(d, "--no-version")["record"]
            check(r["raw_pages"] == [] and r["needs_registration"] and not r["capture_complete"])

        @test("oversized CC caps memory and marks capture incomplete")
        def _():
            d = blank(924); d[14] = 0xFF
            r = decode(d, "--no-version")["record"]
            check(len(r["raw_pages"]) == 222 and r["memory_capacity_capped"] and not r["capture_complete"])

        @test("invalid UID and out-of-bounds requested capture are rejected")
        def _():
            for options in [("--uid", "001122"), ("--uid", "0011223344"), ("--user-pages", "223")]:
                check(not decode(blank(), *options)["ok"])

        @test("all read plans finish at user-memory boundary and cover every user page")
        def _():
            for count in (1, 2, 3, 4, 36, 124, 126, 218, 222):
                plan = command("plan", count)["plan"]
                covered = set()
                for page in plan:
                    check(page + 3 < 4 + count and page >= 0)
                    covered.update(range(page, page + 4))
                check(set(range(4, 4 + count)) <= covered)
            check(command("plan", 0)["plan"] == [] and command("plan", 223)["plan"] == [])

        @test("basic OpenSpool NDEF encoder/decoder roundtrip matches published fields")
        def _():
            r = decode(with_ndef(basic))["record"]
            check(r["format"] == "openspool" and r["brand"] == "Polymaker")
            check(r["material_type"] == "PLA" and r["color_rgba"] == "#FFAABBFF")
            check(r["hotend_min_c"] == 190 and r["hotend_max_c"] == 230)

        @test("owner extensions retain identity separation and JSON escaping")
        def _():
            p = dict(basic, name='A "quoted" spool\nβ', spool_id="OTHER_SPOOL", manufacturer_serial="S-12",
                     batch="B-9", verification_code="verify-42", manufacturer_sku="SKU-5", weight_g=750,
                     diameter_mm=1.75)
            r = decode(with_ndef(p, 924))["record"]
            check(r["name"] == p["name"] and r["external_spool_id"] == "OTHER_SPOOL")
            check(r["spool_id"] == "UID_04112233445566" and r["manufacturer_serial"] == "S-12")
            check(r["batch"] == r["manufacturer_batch"] == "B-9")
            check(r["manufacturer_sku"] == "SKU-5" and r["verification_code"] == "verify-42")
            check(r["weight_g"] == 750 and r["diameter_mm"] == 1.75)

        @test("long NDEF payload and extended TLV length decode safely")
        def _():
            p = dict(basic, name="x" * 120, manufacturer_sku="y" * 120)
            d = with_ndef(p, 924)
            check(d[17] == 255)
            check(decode(d)["record"]["name"] == p["name"])

        @test("registration nominal_weight_g extension roundtrips with a coherent weight alias")
        def _():
            r = decode(with_ndef(dict(basic, nominal_weight_g=750,
                                      verification_code="V" * 160), 924))["record"]
            check(r["nominal_weight_g"] == r["weight_g"] == 750)
            check(r["verification_code"] == "V" * 160)

        @test("encoder rejects oversized record before any tag write")
        def _():
            e = encode(dict(basic, extra="z" * 600), 496)
            check(not e["ok"] and e["hex"] == "")

        @test("encoder rejects malformed JSON, bad envelope/color and trailing objects")
        def _():
            for p in ("{", json.dumps(basic) + "{}", json.dumps(basic) + " junk",
                      dict(basic, version="9.0"), dict(basic, color_hex="GG1122"),
                      dict(basic, type=""), b'{"x":"\xff"}'):
                check(not encode(p)["ok"], str(p))

        @test("truncated NDEF payload remains a raw registration candidate")
        def _():
            d = with_ndef(basic)
            d[17] = 250
            r = decode(d)["record"]
            check(r["needs_registration"] and r["material_type"] is None)

        @test("missing NDEF page cannot create a partially decoded record")
        def _():
            r = decode(with_ndef(basic), "--omit", "15")["record"]
            check(r["needs_registration"] and r["material_type"] is None)

        @test("chunked NDEF records stay diagnostic")
        def _():
            d = with_ndef(basic); d[18] |= 0x20
            check(decode(d)["record"]["needs_registration"])

        @test("opaque existing Type2 data prompts registration and stays protected from writes")
        def _():
            d = blank(); d[16:24] = bytes.fromhex("4F50415155453132")
            r = decode(d)["record"]
            check(r["format"] == "unknown" and r["needs_registration"] and not r["writable_blank"])

        @test("deterministic malformed radio payloads remain bounded, valid JSON")
        def _():
            rng = random.Random(918273)
            source = (FIXTURES / "sunlu_roasted_chestnut_tigertag_plus.bin").read_bytes()
            for _ in range(100):
                d = bytearray(source)
                for _ in range(rng.randrange(1, 12)):
                    d[rng.randrange(16, 160)] = rng.randrange(256)
                r = decode(d)["record"]
                check(len(r["raw_pages"]) == 36 and r["spool_id"] == "UID_1DECA5B60D1080")

        failed = 0
        for name, fn in CASES:
            try:
                fn()
                print("PASS", name)
            except Exception as exc:
                failed += 1
                print("FAIL", name, str(exc))
        print(f"Type 2 portable tests: {len(CASES) - failed}/{len(CASES)} named cases passed")
        if failed:
            raise SystemExit(1)


if __name__ == "__main__":
    main()
