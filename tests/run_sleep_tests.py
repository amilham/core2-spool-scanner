#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Exercise production sleep sequencing with GPIO/I2C/PMIC fault injection."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
compiler = shutil.which("g++") or shutil.which("clang++")
if not compiler:
    raise SystemExit("A C++17 compiler is required.")
flags = ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-pedantic"]
if os.environ.get("BAMBU_TEST_SANITIZE") == "1":
    flags[1] = "-O0"
    flags += ["-fsanitize=undefined", "-fno-sanitize-recover=undefined"]
with tempfile.TemporaryDirectory(prefix="scanner-sleep-tests-") as directory:
    binary = Path(directory) / "test_sleep"
    subprocess.run([compiler, *flags,
                    "-I" + str(root / "tests/sleep/mocks"), "-I" + str(root / "include"),
                    str(root / "src/ScannerSleep.cpp"), str(root / "tests/sleep/test_sleep.cpp"),
                    "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
