#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Exercise production UpdateManager with real host cryptography and I/O faults."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
compiler = shutil.which("g++") or shutil.which("clang++")
if not compiler:
    raise SystemExit("A C++17 compiler and OpenSSL development library are required.")
with tempfile.TemporaryDirectory(prefix="scanner-update-tests-") as temporary:
    flags = ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-deprecated-declarations"]
    if os.environ.get("BAMBU_TEST_SANITIZE") == "1":
        flags[1] = "-O0"
        flags += ["-fsanitize=undefined", "-fno-sanitize-recover=undefined"]
    binary = Path(temporary) / "test_update"
    subprocess.run([
        compiler, *flags,
        "-I" + str(root / "tests/update"), "-I" + str(root / "tests/storage"),
        "-I" + str(root / "include"), "-I" + str(root / ".pio/libdeps/core2/ArduinoJson/src"),
        str(root / "src/UpdateManager.cpp"), str(root / "tests/update/test_update.cpp"),
        "-lcrypto", "-o", str(binary),
    ], check=True)
    for mode in ("main", "trial-before-begin", "trial-confirm", "trial-rollback-failure", "corrupt-owner", "owner-commit-failure"):
        subprocess.run([str(binary), mode, str(Path(temporary) / mode)], check=True)
