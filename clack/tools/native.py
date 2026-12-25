#!/usr/bin/env python3
"""Makes the C and C++ archives that the app links on Linux and Windows: python3 -I tools/native.py [--windows]

libwhisper/out/<system>/libwhisper.a is whisper.cpp, clack/compat/reqwest/vendor/<system>-x86_64 is OpenSSL. The Mac's app has
neither. Without --windows it is for Linux on x86-64, and runs on Linux with GCC for that. What is made of the same sources stays.
NUM_JOBS          how many compilers run at a time (default 6)
"""
import hashlib, os, pathlib, subprocess, sys

REPO = pathlib.Path(__file__).resolve().parent.parent.parent
SOURCE = REPO / "libwhisper"
OPENSSL = REPO / "clack/compat/reqwest"
CROSS = {"linux": "x86_64-linux-gnu-", "windows": "x86_64-w64-mingw32-"}


def of():
    """What the archive is made of: whisper.cpp with everything in it, and the two files beside it."""
    digest = hashlib.sha256()
    for file in sorted([*SOURCE.glob("*.*"), *(SOURCE / "whisper.cpp/src").rglob("*"), *(SOURCE / "whisper.cpp/include").rglob("*"), *(SOURCE / "whisper.cpp/ggml").rglob("*")]):
        if file.is_file():
            digest.update(f"{file.relative_to(SOURCE).as_posix()}\0{file.stat().st_size}\0".encode() + file.read_bytes())
    return digest.hexdigest()


def made(folder, name, now, command, env):
    stamp = folder / "made-of"
    if (folder / name).is_file() and stamp.is_file() and stamp.read_text() == now:
        return
    stamp.unlink(missing_ok=True)
    if subprocess.run(command, env=env).returncode:
        sys.exit(f"native.py: {name} was not built")
    stamp.write_text(now)


def main(args):
    if args not in ([], ["--windows"]):
        sys.exit(__doc__)
    system = "windows" if args else "linux"
    if not args and not sys.platform.startswith("linux"):
        sys.exit("native.py: this system is not Linux; --windows makes those for Windows")
    if not (SOURCE / "whisper.cpp/src/whisper.cpp").is_file():
        sys.exit("native.py: whisper.cpp is missing: git submodule update --init libwhisper/whisper.cpp")
    jobs = os.environ.get("NUM_JOBS", "6")
    made(SOURCE / "out" / system, "libwhisper.a", of(), ["sh", str(SOURCE / "build.sh"), system, str(SOURCE / "out" / system)], {**os.environ, "JOBS": jobs, "TOOL_PREFIX": CROSS[system]})
    script = OPENSSL / "scripts/build_openssl.py"
    made(OPENSSL / f"vendor/{system}-x86_64", "lib/libssl.a", hashlib.sha256(script.read_bytes()).hexdigest(),
         [sys.executable, "-I", str(script), "--target", f"{system}-x86_64", "--jobs", jobs, "--force", *(["--cross-prefix", CROSS[system]] if system == "linux" else [])], None)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
