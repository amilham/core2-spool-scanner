#!/usr/bin/env python3
"""Regenerate compact CC0 TigerTag reference tables from the pinned vendor data."""
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DATA = ROOT / "vendor/type2/tigertag/database"
OUT = ROOT / "lib/Type2Tags/src/TigerRegistry.inc"
lines = [
    "// Generated from TigerTag registry ef799d7e29edc2537379d661a123a10f37b41e46.",
    "// Registry data: CC0-1.0; see vendor/type2/tigertag/LICENSING.md.",
    "// Regenerate with tests/type2/generate_registry.py.",
    "struct Ref { uint32_t id; const char* name; };",
    "struct MaterialRef { uint32_t id; const char* label; const char* type; };",
]
for filename, array, field in [
    ("id_brand.json", "kBrands", "name"),
    ("id_aspect.json", "kAspects", "label"),
    ("id_measure_unit.json", "kUnits", "label"),
]:
    rows = sorted(json.loads((DATA / filename).read_text()), key=lambda row: row["id"])
    lines.append(f"static const Ref {array}[] = {{")
    for row in rows:
        name = "SUNLU" if array == "kBrands" and row["id"] == 51857 else row[field]
        lines.append("    {%d, %s}," % (row["id"], json.dumps(name, ensure_ascii=False)))
    lines.append("};")
lines.append("static const MaterialRef kMaterials[] = {")
for row in sorted(json.loads((DATA / "id_material.json").read_text()), key=lambda row: row["id"]):
    lines.append("    {%d, %s, %s}," % (
        row["id"], json.dumps(row["label"], ensure_ascii=False),
        json.dumps(row["material_type"], ensure_ascii=False)))
lines.append("};")
OUT.write_text("\n".join(lines) + "\n")
print(f"Generated {OUT.relative_to(ROOT)}")
