#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Validate, build, and publish scanner release feeds and payloads."""
from __future__ import annotations

import argparse
from contextlib import suppress
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import ssl
import stat
import subprocess
import tempfile
from typing import Any
import urllib.error
import urllib.parse
import urllib.request

HARDWARE = "m5stack-core2-rfid2"
LIMITS = {"firmware": 0x300000, "catalog": 256 * 1024, "registration": 4096}
FEED_LIMIT = 64 * 1024
VERSION_RE = re.compile(r"[A-Za-z0-9._-]{1,32}\Z", re.ASCII)
SHA_RE = re.compile(r"[0-9a-f]{64}\Z", re.ASCII)


class ReleaseError(Exception):
    """Release metadata, payload, or local identity needs attention."""


def json_object(data: bytes) -> dict[str, Any]:
    def unique(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError(f"Duplicate JSON key: {key}")
            result[key] = value
        return result

    def bad_number(value):
        raise ValueError(f"Invalid JSON number: {value}")

    try:
        value = json.loads(data.decode("utf-8"), object_pairs_hook=unique, parse_constant=bad_number)
    except (UnicodeError, ValueError, RecursionError) as error:
        raise ReleaseError(f"Invalid JSON: {error}") from error
    if not isinstance(value, dict):
        raise ReleaseError("Expected a JSON object")
    return value


def json_bytes(value: Any) -> bytes:
    return json.dumps(value, ensure_ascii=True, allow_nan=False, sort_keys=True,
                      separators=(",", ":")).encode("utf-8")


def version(value: Any) -> str:
    if not isinstance(value, str) or not VERSION_RE.fullmatch(value):
        raise ReleaseError("Version must contain 1–32 ASCII letters, digits, '.', '_', or '-'")
    return value


def firmware_version(value: str) -> tuple[int, int, int, str]:
    match = re.fullmatch(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-([A-Za-z0-9.-]+))?", value)
    if not match:
        raise ReleaseError("Firmware version must use major.minor.patch, optionally with a prerelease suffix")
    return (*map(int, match.group(1, 2, 3)), match.group(4) or "")


def require_https(url: Any) -> str:
    if not isinstance(url, str) or len(url) > 4096:
        raise ReleaseError("Provide a valid HTTPS URL")
    parsed = urllib.parse.urlsplit(url)
    if parsed.scheme.lower() != "https" or not parsed.hostname or parsed.username or parsed.password or parsed.fragment:
        raise ReleaseError("Release URLs must use HTTPS, with a hostname and without embedded credentials or fragments")
    return url


class _HttpsRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        require_https(newurl)
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def download(url: str, limit: int, *, expected_size: int | None = None) -> bytes:
    require_https(url)
    opener = urllib.request.build_opener(_HttpsRedirect(),
        urllib.request.HTTPSHandler(context=ssl.create_default_context()))
    request = urllib.request.Request(url, headers={"User-Agent": "BambuSpoolScanner/0.2",
                                                  "Accept-Encoding": "identity"})
    try:
        with opener.open(request, timeout=30) as response:
            require_https(response.geturl())
            declared = response.headers.get("Content-Length")
            if declared is not None:
                try:
                    count = int(declared)
                except ValueError as error:
                    raise ReleaseError("Server returned an invalid Content-Length") from error
                if count < 0 or count > limit or (expected_size is not None and count != expected_size):
                    raise ReleaseError("Download size conflicts with the release metadata or size limit")
            result = bytearray()
            while True:
                chunk = response.read(min(65536, limit + 1 - len(result)))
                if not chunk:
                    break
                result.extend(chunk)
                if len(result) > limit:
                    raise ReleaseError("Download exceeds its permitted size")
    except (urllib.error.URLError, TimeoutError, OSError) as error:
        raise ReleaseError(f"HTTPS download failed: {error}") from error
    if expected_size is not None and len(result) != expected_size:
        raise ReleaseError("Download ended before the advertised size was received")
    return bytes(result)


def read_limited(path: Path, limit: int) -> bytes:
    with path.expanduser().open("rb") as stream:
        result = stream.read(limit + 1)
    if not result or len(result) > limit:
        raise ReleaseError(f"{path}: payload must contain 1–{limit} bytes")
    return result


def _text(obj: dict, key: str, maximum: int, *, required: bool = True) -> str | None:
    value = obj.get(key)
    if value is None and not required:
        return None
    if (not isinstance(value, str) or not value.strip() or len(value.encode("utf-8")) > maximum
            or any(ord(char) < 32 or ord(char) == 127 for char in value)):
        raise ReleaseError(f"{key} must contain 1–{maximum} UTF-8 bytes without control characters")
    return value


def validate_catalog(data: bytes) -> dict[str, Any]:
    if not 0 < len(data) <= LIMITS["catalog"]:
        raise ReleaseError("Catalog exceeds the 256 KiB limit")
    catalog = json_object(data)
    if type(catalog.get("schema_version")) is not int or catalog["schema_version"] != 1:
        raise ReleaseError("Catalog schema_version must be 1")
    version(catalog.get("version"))
    entries = catalog.get("entries")
    if not isinstance(entries, list) or len(entries) > 2048:
        raise ReleaseError("Catalog entries must be an array of at most 2048 products")
    keys = set()
    allowed = {"brand", "material_id", "variant_id", "color_rgba", "color_name",
               "filament_code", "product_name", "source"}
    for entry in entries:
        if not isinstance(entry, dict) or set(entry) - allowed:
            raise ReleaseError("Catalog entry contains unsupported fields")
        brand = _text(entry, "brand", 48)
        material = _text(entry, "material_id", 48)
        variant = _text(entry, "variant_id", 64)
        color = entry.get("color_rgba", "")
        if color and (not isinstance(color, str) or not re.fullmatch(r"#[0-9A-F]{8}", color)):
            raise ReleaseError("Catalog color_rgba qualifiers must be uppercase #RRGGBBAA")
        if "color_rgba" in entry and not color:
            raise ReleaseError("An optional color_rgba qualifier must have a value when present")
        labels = [_text(entry, name, maximum, required=False) for name, maximum in
                  (("color_name", 80), ("filament_code", 40), ("product_name", 100))]
        _text(entry, "source", 240, required=False)
        if not any(labels):
            raise ReleaseError("A catalog entry needs color_name, filament_code, or product_name")
        key = (brand, material, variant, color)
        if key in keys:
            raise ReleaseError(f"Duplicate catalog product key: {key}")
        keys.add(key)
    return catalog


def validate_firmware(data: bytes) -> None:
    if not 24 <= len(data) <= LIMITS["firmware"]:
        raise ReleaseError("Firmware application image must fit the 3 MiB OTA slot")
    if data[0] != 0xE9 or data[12:14] != b"\0\0":
        raise ReleaseError("Expected an ESP32 application image for the Core2")


@dataclass(frozen=True)
class Artifact:
    kind: str
    version: str
    size: int
    sha256: str
    url: str | None = None

    @classmethod
    def parse(cls, kind: str, value: Any) -> "Artifact":
        if kind not in ("firmware", "catalog") or not isinstance(value, dict):
            raise ReleaseError("Unsupported release artifact")
        ver = version(value.get("version"))
        if kind == "firmware":
            firmware_version(ver)
        size = value.get("size")
        if type(size) is not int or not 0 < size <= LIMITS[kind]:
            raise ReleaseError(f"Invalid {kind} artifact size")
        digest = value.get("sha256")
        if not isinstance(digest, str) or not SHA_RE.fullmatch(digest):
            raise ReleaseError("Artifact sha256 must contain 64 lowercase hexadecimal digits")
        return cls(kind, ver, size, digest, require_https(value.get("url")))

    def validate(self, data: bytes) -> bytes:
        if len(data) != self.size or hashlib.sha256(data).hexdigest() != self.sha256:
            raise ReleaseError(f"{self.kind} payload size/SHA-256 conflicts with the release feed")
        if self.kind == "catalog":
            if validate_catalog(data)["version"] != self.version:
                raise ReleaseError("Catalog version conflicts with the release feed")
        else:
            validate_firmware(data)
        return data

    def fetch(self) -> bytes:
        if self.url is None:
            raise ReleaseError("Artifact needs a download URL")
        return self.validate(download(self.url, LIMITS[self.kind], expected_size=self.size))

    def metadata(self) -> dict[str, Any]:
        return {key: value for key, value in vars(self).items() if key != "kind" and value is not None}


def parse_feed(data: bytes) -> dict[str, Artifact]:
    if len(data) > FEED_LIMIT:
        raise ReleaseError("Release feed exceeds 64 KiB")
    value = json_object(data)
    if type(value.get("schema_version")) is not int or value["schema_version"] != 1:
        raise ReleaseError("Release feed schema_version must be 1")
    if value.get("hardware") != HARDWARE:
        raise ReleaseError(f"Release feed must target {HARDWARE}")
    artifacts = value.get("artifacts")
    if not isinstance(artifacts, dict) or not artifacts or set(artifacts) - {"firmware", "catalog"}:
        raise ReleaseError("Release feed must contain firmware and/or catalog artifacts")
    return {kind: Artifact.parse(kind, entry) for kind, entry in artifacts.items()}


def local_artifact(kind: str, path: Path, release_version: str | None = None) -> tuple[Artifact, bytes]:
    data = read_limited(path, LIMITS[kind])
    if kind == "catalog":
        ver = validate_catalog(data)["version"]
        if release_version is not None and release_version != ver:
            raise ReleaseError("--version must match the catalog JSON version")
    else:
        validate_firmware(data)
        ver = version(release_version)
        firmware_version(ver)
    return Artifact(kind, ver, len(data), hashlib.sha256(data).hexdigest()), data


def atomic_write(path: Path, data: bytes, *, replace: bool = False, mode: int = 0o600) -> None:
    path = path.expanduser().absolute()
    temporary = None
    try:
        descriptor, temporary = tempfile.mkstemp(prefix=f".{path.name}.", dir=path.parent)
        with os.fdopen(descriptor, "wb") as stream:
            if hasattr(os, "fchmod"):
                os.fchmod(stream.fileno(), mode)
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        if replace:
            os.replace(temporary, path)
        else:
            os.link(temporary, path)
        with suppress(OSError):
            directory = os.open(path.parent, os.O_RDONLY)
            try:
                os.fsync(directory)
            finally:
                os.close(directory)
    finally:
        if temporary and os.path.exists(temporary):
            os.unlink(temporary)


def owner_key(path: Path, *, create: bool = False):
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric import ec
    path = path.expanduser().absolute()
    if create:
        path.parent.mkdir(parents=True, mode=0o700, exist_ok=True)
    if not path.exists():
        if not create:
            raise ReleaseError(f"Owner key is missing: {path}. Run enroll on the original owner computer.")
        private = ec.generate_private_key(ec.SECP256R1())
        encoded = private.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                        serialization.NoEncryption())
        try:
            atomic_write(path, encoded)
        except FileExistsError:
            pass
    flags = os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0)
    descriptor = os.open(path, flags)
    with os.fdopen(descriptor, "rb") as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode):
            raise ReleaseError("Owner key must be a regular local file")
        if os.name == "posix" and info.st_mode & 0o077:
            raise ReleaseError(f"Restrict owner-key access first: chmod 600 {path}")
        raw = stream.read(16385)
    if len(raw) > 16384:
        raise ReleaseError("Owner key file exceeds its size limit")
    try:
        private = serialization.load_pem_private_key(raw, password=None)
    except (TypeError, ValueError) as error:
        raise ReleaseError("Owner key file needs a valid unencrypted PKCS8 P-256 private key") from error
    if not isinstance(private, ec.EllipticCurvePrivateKey) or not isinstance(private.curve, ec.SECP256R1):
        raise ReleaseError("Owner key must use the P-256 curve")
    return private


def public_key_bytes(private) -> bytes:
    from cryptography.hazmat.primitives import serialization
    return private.public_key().public_bytes(serialization.Encoding.X962,
                                             serialization.PublicFormat.UncompressedPoint)


def fingerprint(private) -> str:
    return hashlib.sha256(public_key_bytes(private)).hexdigest().upper()


def signed_envelope(private, artifact: Artifact, nonce: str) -> bytes:
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import ec
    if not re.fullmatch(r"[0-9a-f]{32}", nonce):
        raise ReleaseError("Scanner returned an invalid update-session nonce")
    manifest = json_bytes({"schema_version": 1, "hardware": HARDWARE,
        "kind": artifact.kind, "version": version(artifact.version), "size": artifact.size,
        "sha256": artifact.sha256, "nonce": nonce})
    if len(manifest) > 1024:
        raise ReleaseError("Signed manifest exceeds 1024 bytes")
    signature = private.sign(manifest, ec.ECDSA(hashes.SHA256()))
    envelope = json_bytes({"manifest": manifest.decode("utf-8"), "signature": signature.hex()})
    if len(envelope) > 2048:
        raise ReleaseError("Signed update envelope exceeds 2048 bytes")
    return envelope


def build_release(args) -> Path:
    require_https(args.base_url)
    if urllib.parse.urlsplit(args.base_url).query:
        raise ReleaseError("Release base URL must be a directory URL without a query string")
    artifacts = parse_feed(read_limited(args.previous_feed, FEED_LIMIT)) if args.previous_feed else {}
    prepared = []
    for kind, path, ver in (("firmware", args.firmware, args.firmware_version),
                            ("catalog", args.catalog, None)):
        if path is None:
            continue
        artifact, data = local_artifact(kind, path, ver)
        filename = f"{kind}-{artifact.version}.{'bin' if kind == 'firmware' else 'json'}"
        artifact = Artifact(kind, artifact.version, artifact.size, artifact.sha256,
                            args.base_url.rstrip("/") + "/" + filename)
        artifacts[kind] = artifact
        prepared.append((filename, data))
    if not prepared:
        raise ReleaseError("Provide --firmware and/or --catalog for this release")
    output = args.output.expanduser().absolute()
    output.mkdir(parents=True, exist_ok=False)
    for filename, data in prepared:
        atomic_write(output / filename, data, mode=0o644)
    feed = {"schema_version": 1, "hardware": HARDWARE,
            "artifacts": {kind: artifact.metadata() for kind, artifact in artifacts.items()}}
    atomic_write(output / "feed.json", json.dumps(feed, indent=2).encode() + b"\n", mode=0o644)
    notes = ("Bambu Core2 Scanner release\n\n" + "\n".join(
        f"- {a.kind} {a.version}: {a.size} bytes; SHA-256 {a.sha256}" for a in artifacts.values()) +
        "\n\nThe HTTPS feed authenticates the download location. Each owner's companion signs the "
        "verified payload for that scanner at installation time.\n")
    atomic_write(output / "release-notes.md", notes.encode(), mode=0o644)
    return output


def publish_release(args) -> None:
    if not shutil.which("gh"):
        raise ReleaseError("Install GitHub CLI and authenticate with gh auth login before publishing")
    if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", args.repository):
        raise ReleaseError("Repository must use OWNER/REPOSITORY form")
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._/-]{0,127}", args.tag):
        raise ReleaseError("Provide a release tag using letters, digits, '.', '_', '/', or '-'")
    root = args.directory.expanduser().absolute()
    artifacts = parse_feed(read_limited(root / "feed.json", FEED_LIMIT))
    files = [root / "feed.json"]
    for artifact in artifacts.values():
        expected_prefix = f"https://github.com/{args.repository}/releases/download/{args.tag}/"
        if artifact.url.startswith(expected_prefix):
            name = artifact.url[len(expected_prefix):]
            if "/" in name or not name:
                raise ReleaseError("Asset URL must name a file in this release")
            path = root / name
            artifact.validate(read_limited(path, LIMITS[artifact.kind]))
            files.append(path)
    files.extend(path.expanduser().absolute() for path in args.asset)
    for path in files:
        if not path.is_file():
            raise ReleaseError(f"Missing release asset: {path}")
    command = ["gh", "release", "create", args.tag, "--repo", args.repository,
               "--title", args.title or f"Scanner {args.tag}",
               "--notes-file", str(root / "release-notes.md")]
    if not args.publish:
        command.append("--draft")
    else:
        command.append("--latest")
    command.extend(map(str, files))
    subprocess.run(command, check=True)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    build = commands.add_parser("build", help="Create payloads, feed.json, and release notes")
    build.add_argument("--firmware", type=Path)
    build.add_argument("--firmware-version")
    build.add_argument("--catalog", type=Path)
    build.add_argument("--previous-feed", type=Path, help="Retain unchanged artifacts from this feed")
    build.add_argument("--base-url", required=True)
    build.add_argument("--output", type=Path, required=True)
    publish = commands.add_parser("publish", help="Upload a prepared release through GitHub CLI")
    publish.add_argument("--directory", type=Path, required=True)
    publish.add_argument("--repository", required=True)
    publish.add_argument("--tag", required=True)
    publish.add_argument("--title")
    publish.add_argument("--asset", type=Path, action="append", default=[])
    publish.add_argument("--publish", action="store_true", help="Publish immediately; default creates a draft")
    args = parser.parse_args(argv)
    try:
        if args.command == "build":
            print(build_release(args))
        else:
            publish_release(args)
        return 0
    except (ReleaseError, OSError, subprocess.SubprocessError) as error:
        print(f"Release needs attention: {error}", file=__import__("sys").stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
