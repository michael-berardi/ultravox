#!/usr/bin/env python3
"""Runs every test of the backend, one package after another: python3 -I tools/test.py [name ...]

Names are those of the folders (app, core, compat/toml ...), `control` and `tools`; without one all run.
CLACK   the compiler (default ~/dev/clack/build/clack)
"""
import os, pathlib, re, subprocess, sys

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
CLACK = str(pathlib.Path(os.environ.get("CLACK", "~/dev/clack/build/clack")).expanduser().resolve())


def packages():
    """The folders with a clack.toml that have tests; control needs its features settled, so build.py runs those."""
    found = {}
    for project in sorted([*ROOT.rglob("clack.toml"), ROOT.parent / "native/clack.toml"]):
        folder = project.parent
        name = "native" if folder == ROOT.parent / "native" else str(folder.relative_to(ROOT))
        if name != "control" and any("#[test]" in f.read_text() for f in (folder / "src").rglob("*.clack")):
            found[name] = ([CLACK, "test"], folder)
    found["control"] = ([sys.executable, "-I", str(HERE / "build.py"), "--test-control", "--skip-bridge"], ROOT)
    found["tools"] = ([sys.executable, "-I", str(HERE / "test_tools.py")], ROOT)
    return found


def main(names):
    every = packages()
    unknown = [n for n in names if n not in every]
    if unknown:
        sys.exit(f"test.py: there is no {', '.join(unknown)}; there are {', '.join(every)}")
    if not (ROOT / "bridge/lib/libUltraVoxMacOSBridge.a").is_file():
        if subprocess.run([sys.executable, "-I", str(HERE / "bridge.py")]).returncode:
            return 1
    failed = []
    for name in names or every:
        command, folder = every[name]
        done = subprocess.run(command, cwd=folder, capture_output=True, text=True, env={**os.environ, "CLACK": CLACK})
        said = done.stdout + done.stderr
        lines = re.findall(r"^(?:\d+ passed.*|Ran \d+ tests.*)$", said, re.M)
        print(f"{name}: {lines[-1] if lines else 'no result'}", flush=True)
        if done.returncode or not lines:
            failed.append(name)
            print(said[-6000:], flush=True)
    print(f"failed: {', '.join(failed)}" if failed else "all passed")
    return bool(failed)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
