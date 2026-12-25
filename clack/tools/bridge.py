#!/usr/bin/env python3
"""Builds the Swift library of UltraVox for the Clack package `bridge`.

    python3 -I tools/bridge.py [--debug] [--scratch DIR]

The result is bridge/lib/libUltraVoxMacOSBridge.a. Swift keeps its work in DIR (default: .build beside Package.swift), so a
second run only builds what changed. NUM_JOBS limits how much runs at once.
"""
import argparse, os, pathlib, shutil, subprocess, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
PACKAGE = ROOT.parent / "swift/UltraVoxMacOSBridge"
NAME = "libUltraVoxMacOSBridge.a"


def build(debug=False, scratch=None):
    kind = "debug" if debug else "release"
    scratch = pathlib.Path(scratch or PACKAGE / ".build").resolve()
    jobs = ["-j", os.environ["NUM_JOBS"]] if os.environ.get("NUM_JOBS") else []
    if subprocess.run(["swift", "build", "-c", kind, "--scratch-path", str(scratch), *jobs], cwd=PACKAGE).returncode:
        sys.exit("bridge.py: `swift build` failed for UltraVoxMacOSBridge")
    made = scratch / kind / NAME
    if not made.is_file():
        sys.exit(f"bridge.py: expected the Swift library at {made}; look at the product type in Package.swift")
    target = ROOT / "bridge/lib" / NAME
    target.parent.mkdir(exist_ok=True)
    fresh = target.with_suffix(".new")
    shutil.copyfile(made, fresh)
    os.replace(fresh, target)
    print(target)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--debug", action="store_true")
    p.add_argument("--scratch")
    a = p.parse_args()
    build(a.debug, a.scratch)
