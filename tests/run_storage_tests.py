#!/usr/bin/env python3
"""Compile the production Inventory class against a host filesystem adapter."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arduinojson", type=Path, help="ArduinoJson src include directory")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    header = args.arduinojson or root / ".pio/libdeps/core2/ArduinoJson/src"
    if not (header / "ArduinoJson.h").is_file():
        parser.error("Run 'pio pkg install' first, or pass --arduinojson /path/to/ArduinoJson/src")
    compiler = shutil.which("g++") or shutil.which("clang++")
    if not compiler:
        parser.error("Install a C++17 compiler (g++ or clang++)")
    with tempfile.TemporaryDirectory(prefix="bambu-storage-tests-") as temporary:
        binary = Path(temporary) / "test_inventory"
        flags = ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("BAMBU_TEST_SANITIZE") == "1":
            # Debug instrumentation also avoids optimizer-specific diagnostics
            # in ArduinoJson's sentinel iterator under GCC + UBSan at -O1.
            flags[1] = "-O0"
            flags += ["-fsanitize=undefined", "-fno-sanitize-recover=undefined"]
        subprocess.run([
            compiler, *flags,
            "-I" + str(root / "tests/storage"), "-I" + str(root / "include"),
            "-I" + str(header), str(root / "src/Inventory.cpp"),
            str(root / "tests/storage/test_inventory.cpp"), "-o", str(binary),
        ], check=True)
        subprocess.run([str(binary), str(Path(temporary) / "filesystem")], check=True)


if __name__ == "__main__":
    main()
