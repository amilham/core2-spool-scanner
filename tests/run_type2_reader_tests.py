#!/usr/bin/env python3
"""Exercise actual TagReader.cpp against a bounded in-memory NFC transport."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument("--arduinojson", type=Path, default=ROOT / ".pio/libdeps/core2/ArduinoJson/src")
args = parser.parse_args()
flags = ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-pedantic"]
if os.environ.get("BAMBU_TEST_SANITIZE") == "1":
    flags[1] = "-O0"
    flags += ["-fsanitize=undefined", "-fno-sanitize-recover=all", "-g"]
with tempfile.TemporaryDirectory(prefix="type2-reader-tests-") as temp:
    binary = Path(temp) / "reader-tests"
    includes = [ROOT / "tests/type2/mocks", ROOT / "include", ROOT / "lib/Type2Tags/src",
                ROOT / "lib/BambuCore/src", args.arduinojson.resolve()]
    sources = [ROOT / "tests/type2/test_reader.cpp", ROOT / "src/TagReader.cpp",
               ROOT / "lib/Type2Tags/src/Type2Tags.cpp", ROOT / "lib/BambuCore/src/BambuKeys.cpp"]
    subprocess.run(["g++", *flags, *("-I" + str(p) for p in includes), *map(str, sources),
                    "-o", str(binary)], check=True)
    subprocess.run([str(binary), str(ROOT / "tests/type2/fixtures")], check=True)
