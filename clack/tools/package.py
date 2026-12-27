#!/usr/bin/env python3
"""Stages the release files for Linux and Windows, on a Mac: python3 -I tools/package.py [linux] [windows]

Without a name both are made. Scripts/package-all.sh runs this after the Mac's files. In release/ are then
UltraVox-linux-x86_64.AppImage and UltraVox-windows-x86_64-setup.exe, each also under the names UltraVox-Light and UltraVox-Pro,
which old versions ask for, and each with its .sha256.

The Linux app is compiled for x86-64 in a Linack or Docker container on arm64, in clack/tools/linux/Dockerfile, with Clack and Bezel made there from the
commits that are checked out. The Windows app is built here with MinGW-w64 and NSIS (brew install mingw-w64 makensis).

OUTPUT_DIR       where the files go (default release/)
BEZEL_SOURCE     Bezel's checkout (default ~/dev/bezel)
CLACK_SOURCE     Clack's checkout, with build/clack in it (default ~/dev/clack)
LINUX_RUNNER     linack or docker (default linack where installed, else docker)
DOCKER_CONTEXT   the Docker to use, as for docker itself
"""
import hashlib, os, pathlib, shutil, subprocess, sys

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent.parent
FAMILIES = ("UltraVox", "UltraVox-Light", "UltraVox-Pro")
NAMES = {"linux": "-linux-x86_64.AppImage", "windows": "-windows-x86_64-setup.exe"}
IMAGE = "ultravox-linux-build"
PLATFORM = "linux/arm64"


def stop(why):
    sys.exit(f"package.py: {why}")


def run(*command, **more):
    if subprocess.run([str(c) for c in command], **more).returncode:
        stop(f"`{pathlib.Path(str(command[0])).name} {command[1]}` failed")


def runner():
    name = os.environ.get("LINUX_RUNNER") or ("linack" if shutil.which("linack") else "docker")
    if name not in ("linack", "docker"):
        stop(f"LINUX_RUNNER is linack or docker, not {name}")
    if not shutil.which(name):
        stop(f"the Linux build needs {name}, which is not installed")
    return name


def memory():
    return ("--memory", "6G") if runner() == "linack" else ()


def source(name, default):
    folder = pathlib.Path(os.environ.get(name, default)).expanduser().resolve()
    if not (folder / "clack.toml").is_file() and not (folder / "Makefile").is_file():
        stop(f"{name}: there is no checkout at {folder}")
    return folder


def commit(folder):
    if subprocess.run(["git", "-C", str(folder), "diff", "--quiet", "HEAD"]).returncode:
        stop(f"{folder} has changes that are not committed")
    return subprocess.run(["git", "-C", str(folder), "rev-parse", "HEAD"], capture_output=True, text=True, check=True).stdout.strip()


def linux_tools(clack, bezel):
    """Clack and Bezel for Linux from exactly these commits; kept for the next time."""
    cache = pathlib.Path.home() / ".cache/ultravox-linux-build"
    folder = cache / f"{commit(clack)[:12]}-{commit(bezel)[:12]}"
    if not (folder / "done").is_file():
        shutil.rmtree(cache, ignore_errors=True)
        for name, checkout in (("clack", clack), ("bezel", bezel)):
            (folder / name).mkdir(parents=True)
            packed = subprocess.Popen(["git", "-C", str(checkout), "archive", "HEAD"], stdout=subprocess.PIPE)
            run("tar", "-x", "-C", folder / name, stdin=packed.stdout)
            if packed.wait():
                stop(f"git archive failed in {checkout}")
        container(f"{IMAGE}-tools", folder, folder, "make -C clack -j4 && cd bezel && mkdir -p build && ../clack/build/clack build --release -o build/bezel .")
        (folder / "done").touch()
    return folder


def container(image, tools, work, script):
    jobs = ("-e", f"NUM_JOBS={os.environ['NUM_JOBS']}") if os.environ.get("NUM_JOBS") else ()
    run(runner(), "run", *memory(), "--rm", "--platform", PLATFORM, "--user", f"{os.getuid()}:{os.getgid()}", "-e", "HOME=/tmp", *jobs,
        "-e", f"CLACK={tools}/clack/build/clack", "-e", f"BEZEL_SOURCE={tools}/bezel", "-v", f"{tools}:{tools}", "-v", f"{REPO}:{REPO}", "-w", work, image,
        "bash", "-ec", script)


def linux(made):
    run(runner(), "build", *memory(), "--platform", PLATFORM, "--target", "tools", "-t", f"{IMAGE}-tools", HERE / "linux")
    run(runner(), "build", *memory(), "--platform", PLATFORM, "-t", IMAGE, HERE / "linux")
    tools = linux_tools(source("CLACK_SOURCE", "~/dev/clack"), source("BEZEL_SOURCE", "~/dev/bezel"))
    container(IMAGE, tools, REPO, f"python3.11 -I clack/tools/native.py && python3.11 -I clack/tools/build.py --release -o '{made}'")


def windows(made):
    env = {**os.environ, "CLACK": str(source("CLACK_SOURCE", "~/dev/clack") / "build/clack")}
    run(sys.executable, "-I", HERE / "native.py", "--windows", env=env)
    run(sys.executable, "-I", HERE / "build.py", "--windows", "--release", "-o", made, env=env)


def stage(made, out, name):
    """The one file under every name that a version of UltraVox asks for."""
    digest = hashlib.sha256(made.read_bytes()).hexdigest()
    for family in FAMILIES:
        target = out / (family + name)
        shutil.copyfile(made, target)
        target.chmod(0o755)
        target.with_name(target.name + ".sha256").write_text(f"{digest}  {target.name}\n")
        print(target)


def main(names):
    if set(names) - set(NAMES):
        sys.exit(__doc__)
    if not (REPO / "clack/app/src/pro").is_dir():
        stop("the official build needs the Pro module, which the public source does not have")
    if not (REPO / "apps/desktop/dist/index.html").is_file():
        stop("the page is not built: pnpm --filter ultravox-desktop build")
    out = pathlib.Path(os.environ.get("OUTPUT_DIR", REPO / "release")).resolve()
    out.mkdir(parents=True, exist_ok=True)
    work = REPO / "build/package"
    work.mkdir(parents=True, exist_ok=True)
    for name in names or NAMES:
        made = work / ("UltraVox" + NAMES[name])
        made.unlink(missing_ok=True)
        {"linux": linux, "windows": windows}[name](made)
        stage(made, out, NAMES[name])
        made.unlink()


if __name__ == "__main__":
    main(sys.argv[1:])
