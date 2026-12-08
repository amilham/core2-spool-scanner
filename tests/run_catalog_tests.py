#!/usr/bin/env python3
"""Test production catalog, registration and inventory code with injected I/O faults."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
compiler = shutil.which("g++") or shutil.which("clang++")
if not compiler:
    raise SystemExit("A C++17 compiler is required.")
with tempfile.TemporaryDirectory(prefix="spool-catalog-tests-") as temporary:
    flags = ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror"]
    if os.environ.get("BAMBU_TEST_SANITIZE") == "1":
        flags[1] = "-O0"
        flags += ["-fsanitize=undefined", "-fno-sanitize-recover=undefined"]
    binary = Path(temporary) / "test_catalog"
    subprocess.run([compiler, *flags,
        "-I" + str(root / "tests/storage"), "-I" + str(root / "include"),
        "-I" + str(root / "lib/BambuCore/src"),
        "-I" + str(root / ".pio/libdeps/core2/ArduinoJson/src"),
        *map(str, [root / "src/CatalogManager.cpp", root / "src/Inventory.cpp",
                   root / "src/Registration.cpp", root / "tests/storage/test_catalog_registration.cpp"]),
        "-lcrypto", "-o", str(binary)], check=True)
    subprocess.run([str(binary), str(Path(temporary) / "filesystem")], check=True)
