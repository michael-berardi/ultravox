#!/usr/bin/env python3
"""Fetch and SHA-256 verify the pinned SQLite 3.55.0 amalgamation into vendor/."""
import argparse
import hashlib
import pathlib
import sys
import urllib.request
import zipfile

VERSION = "3.55.0"
ZIP_NAME = "sqlite-amalgamation-3550000.zip"
URL = f"https://www.sqlite.org/2026/{ZIP_NAME}"
SHA256 = "c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782"

HERE = pathlib.Path(__file__).resolve().parent
VENDOR = HERE.parent / "vendor"


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--archive", type=pathlib.Path, default=None)
    p.add_argument("--force", action="store_true")
    args = p.parse_args()

    if not args.force and (VENDOR / "sqlite3.c").is_file() and (VENDOR / "sqlite3.h").is_file():
        print(f"Already present: {VENDOR}")
        return

    archive = args.archive or (pathlib.Path.home() / ".cache" / "ultravox-vendor" / ZIP_NAME)
    if archive.is_file():
        got = sha256_file(archive)
        if got != SHA256:
            sys.exit(f"SHA-256 mismatch for {archive}: got {got}, expected {SHA256}")
    else:
        archive.parent.mkdir(parents=True, exist_ok=True)
        tmp = archive.with_suffix(".part")
        print(f"Downloading {URL} ...", flush=True)
        urllib.request.urlretrieve(URL, tmp)
        got = sha256_file(tmp)
        if got != SHA256:
            tmp.unlink(missing_ok=True)
            sys.exit(f"SHA-256 mismatch after download: got {got}, expected {SHA256}")
        tmp.replace(archive)

    VENDOR.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(archive, "r") as zf:
        for name in ("sqlite3.c", "sqlite3.h"):
            member = f"sqlite-amalgamation-3550000/{name}"
            (VENDOR / name).write_bytes(zf.read(member))
            print(f"Extracted {name} ({sha256_file(VENDOR / name)})")


if __name__ == "__main__":
    main()
