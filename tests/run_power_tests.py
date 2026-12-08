#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Exercise the portable activity, dimming, and sleep policy on the host."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile


def main():
    root = Path(__file__).resolve().parents[1]
    compiler = shlex.split(os.environ.get("CXX", "g++"))
    if not compiler or not shutil.which(compiler[0]):
        raise SystemExit("A C++17 compiler is required (set CXX to choose it).")
    flags = ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-pedantic"]
    if os.environ.get("BAMBU_TEST_SANITIZE") == "1":
        flags[1] = "-O0"
        flags += ["-fsanitize=undefined", "-fno-sanitize-recover=undefined"]
    with tempfile.TemporaryDirectory(prefix="scanner-power-tests-") as temporary:
        binary = Path(temporary) / "test_power"
        subprocess.run([
            *compiler, *flags,
            "-I" + str(root / "lib/ScannerPower/src"),
            str(root / "lib/ScannerPower/src/ScannerPower.cpp"),
            str(root / "tests/power/test_power.cpp"),
            "-o", str(binary),
        ], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
