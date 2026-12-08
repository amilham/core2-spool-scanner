#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Small Mac launcher for the scanner's tested command-line companion."""
from datetime import datetime
from pathlib import Path
import subprocess
import sys

SCRIPT = Path(__file__).resolve().with_name("spool_scanner.py")
MENU = """
Spool scanner

  1  Export saved spools
  2  Pair this Mac
  3  Check for updates
  4  Install catalog updates
  5  Install firmware updates
  6  Register a spool with a sticker
  7  Inspect the last scanned tag
  8  Set the update-feed URL
  9  Install a local catalog file
  s  Show scanner status
  q  Quit
"""


def run(*arguments):
    return subprocess.call([sys.executable, str(SCRIPT), *map(str, arguments)])


def update_hint():
    print("On the Core2, tap SYNC, then UPDATE. Keep that screen open during this action.")


def register():
    # Gather the owner's descriptions before capturing a short-lived tag UID.
    print("Enter the spool's printed details. Press Enter to leave an optional field unknown.")
    arguments = ["register"]
    fields = [("brand", "Brand", True), ("name", "Product/name", True),
              ("material", "Material (PLA, PETG, ABS, etc.)", True),
              ("color-name", "Color name", False), ("color", "Color hex (#RRGGBB)", False),
              ("weight", "Nominal weight in grams", False), ("diameter", "Diameter in mm", False),
              ("serial", "Manufacturer serial number", False), ("sku", "Manufacturer SKU", False),
              ("batch", "Batch/lot", False), ("verification-code", "Manufacturer verification code", False)]
    for flag, label, required in fields:
        value = input(label + (" (required)" if required else "") + ": ").strip()
        while required and not value:
            value = input(label + ": ").strip()
        if value:
            arguments += ["--" + flag, value]
    portable = input("Write portable OpenSpool data to a blank NTAG215/216 sticker? [y/N]: ").strip().lower()
    if portable in ("y", "yes"):
        arguments.append("--write-tag")
    update_hint()
    input("Place the sticker against RFID2, tap RESCAN if needed, then press Enter here.")
    return run(*arguments)


def main():
    while True:
        print(MENU)
        choice = input("Choose an action: ").strip().lower()
        if choice in ("q", "quit", ""):
            return 0
        if choice == "1":
            directory = Path.home() / "Documents/BambuSpoolExports"
            directory.mkdir(parents=True, exist_ok=True)
            run("export", "--output", directory / datetime.now().strftime("spools-%Y%m%d-%H%M%S.json"))
        elif choice == "2":
            update_hint()
            run("enroll")
        elif choice in ("3", "4", "5"):
            if choice != "3":
                update_hint()
            run({"3": "check", "4": "catalog", "5": "firmware"}[choice])
        elif choice == "6":
            register()
        elif choice == "7":
            print("Scan a tag first. Last-tag inspection is available for 60 seconds.")
            run("inspect")
        elif choice == "8":
            feed = input("HTTPS feed URL: ").strip()
            if feed:
                run("configure", "--feed", feed)
        elif choice == "9":
            default = SCRIPT.parent.parent / "catalog.json"
            value = input(f"Catalog file path [Enter uses {default}]: ").strip()
            path = Path(value).expanduser() if value else default
            update_hint()
            run("catalog", "--file", path, "--force")
        elif choice == "s":
            run("status")
        else:
            print("Choose one of the actions shown above.")


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (KeyboardInterrupt, EOFError):
        print("\nScanner menu closed.")
