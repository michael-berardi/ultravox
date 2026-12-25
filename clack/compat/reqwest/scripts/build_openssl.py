#!/usr/bin/env python3
"""Fetch, verify, and build static OpenSSL 3.5 LTS for Linux x86_64 or Windows x86_64.

Usage:
  python3 scripts/build_openssl.py --target linux-x86_64
  python3 scripts/build_openssl.py --target windows-x86_64
"""
import argparse
import hashlib
import os
import pathlib
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request

VERSION = "3.5.10"
URL = f"https://github.com/openssl/openssl/releases/download/openssl-{VERSION}/openssl-{VERSION}.tar.gz"
SHA256 = "809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03"

HERE = pathlib.Path(__file__).resolve().parent
REQWEST = HERE.parent
VENDOR = REQWEST / "vendor"

COMMON_OPTS = [
    "no-shared",
    "no-tests",
    "no-docs",
    "no-apps",
    "no-legacy",
    "no-ssl3",
    "no-tls1",
    "no-tls1_1",
    "no-comp",
    "no-dso",
    "no-engine",
    "no-dynamic-engine",
    "no-srp",
    "no-psk",
    "no-ocsp",
    "no-ct",
    "no-cms",
    "no-ts",
    "no-rfc3779",
    "no-seed",
    "no-idea",
    "no-rc2",
    "no-rc4",
    "no-rc5",
    "no-md2",
    "no-md4",
    "no-mdc2",
    "no-whirlpool",
    "no-rmd160",
    "no-bf",
    "no-cast",
    "no-camellia",
    "no-aria",
    "no-sm2",
    "no-sm3",
    "no-sm4",
    "no-gost",
    "no-dtls",
    "no-dtls1",
    "no-dtls1_2",
    "no-quic",
    "no-afalgeng",
    "no-async",
]


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def ensure_tarball(cache_path: pathlib.Path) -> pathlib.Path:
    if cache_path.is_file():
        got = sha256_file(cache_path)
        if got == SHA256:
            return cache_path
        sys.exit(f"SHA-256 mismatch for {cache_path}: got {got}, expected {SHA256}")
    cache_path.parent.mkdir(parents=True, exist_ok=True)
    tmp = cache_path.with_suffix(".part")
    print(f"Downloading {URL} ...", flush=True)
    urllib.request.urlretrieve(URL, tmp)
    got = sha256_file(tmp)
    if got != SHA256:
        tmp.unlink(missing_ok=True)
        sys.exit(f"SHA-256 mismatch after download: got {got}, expected {SHA256}")
    tmp.replace(cache_path)
    return cache_path


def run(cmd, cwd=None, env=None):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run(cmd, cwd=cwd, env=env, check=True)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--target", required=True, choices=["linux-x86_64", "windows-x86_64"])
    p.add_argument("--tarball", type=pathlib.Path, default=None)
    p.add_argument("--jobs", type=int, default=6)
    p.add_argument("--force", action="store_true")
    p.add_argument("--cross-prefix", default="")
    args = p.parse_args()

    out = VENDOR / args.target
    made = out / "VERSION"  # an older OpenSSL is not taken for this one
    if not args.force and made.is_file() and made.read_text() == VERSION and all((out / "lib" / f).is_file() for f in ("libssl.a", "libcrypto.a")):
        print(f"Already built: {out}")
        return

    tarball = args.tarball or (pathlib.Path.home() / ".cache" / "ultravox-vendor" / f"openssl-{VERSION}.tar.gz")
    ensure_tarball(tarball)

    staging = VENDOR / f".build-{args.target}"
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir(parents=True)
    try:
        with tarfile.open(tarball, "r:gz") as tf:
            # Python 3.11.0, which Ubuntu 22.04 has, does not know the filter. The archive is the one with SHA256.
            tf.extractall(staging, **({"filter": "data"} if hasattr(tarfile, "data_filter") else {}))
        src = staging / f"openssl-{VERSION}"
        prefix = staging / "install"

        if args.target == "linux-x86_64":
            cfg = [
                "perl", str(src / "Configure"),
                "linux-x86_64",
                *([f"--cross-compile-prefix={args.cross_prefix}"] if args.cross_prefix else []),
                f"--prefix={prefix}",
                "--libdir=lib",
                "--openssldir=/etc/ssl",
                *COMMON_OPTS,
                "-fPIC",
            ]
        else:
            cfg = [
                "perl", str(src / "Configure"),
                "mingw64",
                "--cross-compile-prefix=x86_64-w64-mingw32-",
                f"--prefix={prefix}",
                "--libdir=lib",
                "--openssldir=ssl",
                *COMMON_OPTS,
            ]

        env = {**os.environ}
        run(cfg, cwd=src, env=env)
        run(["nice", "make", f"-j{args.jobs}", "build_libs"], cwd=src, env=env)
        run(["make", "install_dev"], cwd=src, env=env)

        if out.exists():
            shutil.rmtree(out)
        out.mkdir(parents=True)
        shutil.copytree(prefix / "include", out / "include")
        (out / "lib").mkdir()
        shutil.copy2(prefix / "lib" / "libssl.a", out / "lib" / "libssl.a")
        shutil.copy2(prefix / "lib" / "libcrypto.a", out / "lib" / "libcrypto.a")
        shutil.copy2(src / "LICENSE.txt", out / "LICENSE.txt")
        made.write_text(VERSION)
        print(f"Built OpenSSL {VERSION} for {args.target} -> {out}")
    finally:
        shutil.rmtree(staging, ignore_errors=True)


if __name__ == "__main__":
    main()
