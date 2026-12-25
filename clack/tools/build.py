#!/usr/bin/env python3
"""Builds UltraVox: UltraVox.app with ultravox-control in it, UltraVox.AppImage on Linux, or the setup program for Windows.

    python3 -I tools/build.py [-o OUT] [--release] [--no-bundle] [--control-only] [--identifier ID] [--open-source] [--local-qa] [--skip-bridge] [--windows]
    python3 -I tools/build.py --test-control

Bezel makes a program of its own source and adds single files of the app. UltraVox is a tree of modules with packages, so this
gives Bezel a copy of its source that has the app as a package, and runs `bezel build` on a folder with everything bezel.toml
names. Neither Bezel nor the repository is changed.

A package does not see the features a program is built with, so they are settled here, in the copy that is built.

-o OUT            UltraVox.app, UltraVox.AppImage or UltraVox-setup.exe; with --no-bundle or --control-only the program
--windows         for Windows x86_64, on a Mac or Linux with MinGW-w64 and NSIS
--test-control    run the tests of control, which need the features settled as well
--open-source     without UltraVox Pro; the public repository has nothing else
--local-qa        a private test build: ULTRAVOX_QA_UPDATE_FEED may name an update feed on this Mac
--identifier ID   another bundle id, for tests: its own saved data, its own single instance
--skip-bridge     use the Swift library that is there, tools/bridge.py does not run
BEZEL_SIGN_IDENTITY  the certificate; without it the app is signed for this Mac only, and without the hardened runtime
BEZEL_SOURCE      Bezel's checkout, with build/bezel in it (default ~/dev/bezel)
CLACK             the compiler (default ~/dev/clack/build/clack)
"""
import argparse, base64, hashlib, os, pathlib, plistlib, re, shutil, subprocess, sys, tempfile, tomllib

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent.parent
sys.path.insert(0, str(HERE))
import bridge, commands

# The speech engine's libraries, and what Bezel makes. The Mac's are signed with the app; on the others they are resources, in
# the folder that src/lib.clack names to the engine.
LIBRARIES = {
    "macos": ("libphonon2_enc-macos-arm64.dylib", "libphonon2_tdt-macos-arm64.dylib"),
    "linux": ("libphonon2_enc-linux-x86_64.so", "libphonon2_tdt-linux-x86_64.so"),
    "windows": ("phonon2_enc-windows-x64.dll", "phonon2_tdt-windows-x64.dll"),
}
# What the Mac has from the system is in the program elsewhere, with its licence.
LICENSES = {
    "libwhisper/whisper.cpp/LICENSE": "licenses/whisper.cpp.MIT.txt",
    "clack/compat/reqwest/licenses/openssl.Apache-2.0.txt": "licenses/openssl.Apache-2.0.txt",
    "clack/compat/reqwest/licenses/unicode.Unicode-3.0.txt": "licenses/unicode.Unicode-3.0.txt",
    "native/vendor/opus/COPYING": "licenses/opus.BSD.txt",
    "native/vendor/aac/LICENSE": "licenses/vo-aacenc.Apache-2.0.txt",
}
MADE = {"macos": "UltraVox.app", "linux": "UltraVox.AppImage", "windows": "UltraVox-setup.exe"}
TARGETS = {"macos": [], "linux": ["--target", "x86_64-unknown-linux-gnu"], "windows": ["--target", "x86_64-pc-windows-gnu"]}
ICON = "apps/desktop/macos/icons/icon.png"
# Bezel writes these itself, from bezel.toml.
BEZELS_KEYS = ("CFBundleIdentifier", "CFBundleExecutable", "CFBundleName", "CFBundleVersion", "CFBundleShortVersionString", "CFBundlePackageType",
               "CFBundleIconFile", "LSMinimumSystemVersion", "LSApplicationCategoryType", "NSHumanReadableCopyright")
CONDITION = re.compile(r'(#\[cfg\(|#\[cfg_attr\(|cfg!\()')
FEATURE = re.compile(r'feature\s*=\s*"([^"]+)"')


def stop(why):
    sys.exit(f"build.py: {why}")


def put(text, old, new, what):
    if text.count(old) != 1:
        stop(f"this Bezel is not the one this tool knows: {what}")
    return text.replace(old, new)


def settle(text, features):
    """Every feature in a condition becomes one that always or never holds."""
    out, at, clean = [], 0, commands.blank(text)
    for m in CONDITION.finditer(clean):
        if m.start() < at:
            continue
        end = commands.closing(clean, m.end() - 1)
        out += [text[at:m.start()], FEATURE.sub(lambda f: "all()" if f[1] in features else "any()", text[m.start():end])]
        at = end
    return "".join(out) + text[at:]


def staged(to, features):
    """A copy of every package, side by side as in the repository."""
    copy(REPO / "native", to / "native")
    (to / "libwhisper").symlink_to(REPO / "libwhisper")   # native names whisper.cpp's headers and archive there
    for name in ("app", "bridge", "compat", "control", "core", "desktop", "library"):
        copy(HERE.parent / name, to / "clack" / name)
    for project in (to / "clack").rglob("clack.toml"):
        for file in (project.parent / "src").rglob("*.clack"):
            old = file.read_text()
            new = settle(old, features)
            if new != old:
                file.write_text(new)
    return to / "clack"


def sdk(bezel, clack, package, folder):
    """Bezel's source with the app as a package, and the app's early() before Bezel reads the command line."""
    for part in ("src", "platform"):
        shutil.copytree(bezel / part, folder / part)
    project = (bezel / "clack.toml").read_text()
    if "[dependencies]" in project:
        stop("this Bezel is not the one this tool knows: it has packages")
    (folder / "clack.toml").write_text(f'{project}\n[dependencies]\n{package} = {{ path = "{clack / "app"}" }}\ndesktop = {{ path = "{clack / "desktop"}" }}\n')
    main = folder / "src" / "main.cl"
    start = "fn main() -> i32 {\n"
    early = f"    let early = {package}::early();\n    if early >= 0 {{ return early as i32; }}\n"
    text = put(main.read_text(), start, start + early, "main")
    main.write_text(text)


def script_hashes(page):
    """The scripts written in the page may run by their hash; the policy says 'self' for all others."""
    found = re.findall(r"<script(?![^>]*\ssrc=)[^>]*>(.*?)</script>", page, re.S)
    return "".join(f" 'sha256-{base64.b64encode(hashlib.sha256(s.encode()).digest()).decode()}'" for s in found)


def copy(source, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    # -c shares the blocks on APFS, so this costs neither time nor space
    how = "-Rc" if sys.platform == "darwin" else "-R"
    subprocess.run(["/bin/cp", how, str(source), str(target)], check=True)


def settings(text, web, identifier, system="macos"):
    text = put(text, "script-src 'self'", "script-src 'self'" + script_hashes((web / "index.html").read_text()), "script-src in bezel.toml")
    if identifier:
        text = re.sub(r'^identifier = ".*"$', f'identifier = "{identifier}"', text, flags=re.M)
    if system != "macos":
        one = re.search(r'^identifier = "(.*)"$', text, flags=re.M).group(1)  # a second launch shows the window of the first
        text = put(text, "[app]\n", f'[app]\nsingle_instance = "{one}"\n', "[app] in bezel.toml")
        text = re.sub(r'^icon = ".*"$', f'icon = "{ICON}"', text, flags=re.M)
        speech = "".join(f'"third_party/phonon2/{name}" = "phonon2/{name}"\n' for name in LIBRARIES[system])
        speech += "".join(f'"{source}" = "{name}"\n' for source, name in LICENSES.items())
        text = put(text, "[bundle.resources]\n", "[bundle.resources]\n" + speech, "[bundle.resources] in bezel.toml")
    return text


def info_plist(source, target):
    """The app's own keys, without those that Bezel writes."""
    keys = plistlib.loads(source.read_bytes())
    target.write_bytes(plistlib.dumps({k: v for k, v in keys.items() if k not in BEZELS_KEYS}))


def sign(path, identity, entitlements=None):
    run = ["codesign", "--force", "--sign", identity]
    # The hardened runtime takes no library that is signed for this Mac only, and Apple gives no timestamp for one.
    run += ["--timestamp=none"] if identity == "-" else ["--options", "runtime", "--timestamp"]
    if entitlements:
        run += ["--entitlements", str(entitlements)]
    if subprocess.run([*run, str(path)]).returncode:
        stop(f"codesign failed for {path.name}")


def finish(app, control, entitlements):
    """What Bezel has no place for: the speech engine's libraries, and the command line beside the app's program."""
    identity = os.environ.get("BEZEL_SIGN_IDENTITY") or "-"
    folder = app / "Contents/Frameworks"
    folder.mkdir(exist_ok=True)
    for name in LIBRARIES["macos"]:
        copy(REPO / "third_party/phonon2" / name, folder / name)
        sign(folder / name, identity)
    copy(control, app / "Contents/MacOS/ultravox-control")
    sign(app / "Contents/MacOS/ultravox-control", identity, entitlements)
    sign(app, identity, entitlements)
    if subprocess.run(["codesign", "--verify", "--deep", "--strict", str(app)]).returncode:
        stop("the signature of the finished app is not valid")


def oldest(program, minimum):
    """The compiler builds for the macOS it runs on unless told, and such a program need not start on an older one."""
    said = subprocess.run(["otool", "-l", str(program)], capture_output=True, text=True, check=True).stdout
    found = re.findall(r"^\s+minos (\S+)$", said, re.M)
    if found != [minimum]:
        stop(f"{program.name} is built for macOS {' '.join(found) or 'unknown'}, not {minimum}")


def replace(made, out):
    """The finished one takes the place of the last whole."""
    old = out.with_name(f".{out.name}.old")
    shutil.rmtree(old, ignore_errors=True)
    if out.is_dir():
        out.rename(old)
    out.parent.mkdir(parents=True, exist_ok=True)
    shutil.move(made, out)
    shutil.rmtree(old, ignore_errors=True)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-o", dest="out")
    for flag in ("--release", "--no-bundle", "--control-only", "--test-control", "--open-source", "--local-qa", "--skip-bridge", "--windows"):
        p.add_argument(flag, action="store_true")
    p.add_argument("--identifier")
    a = p.parse_args()
    if a.identifier and not re.fullmatch(r"[A-Za-z0-9-]+(\.[A-Za-z0-9-]+)+", a.identifier):
        stop("--identifier is like com.example.app")
    system = "windows" if a.windows else {"darwin": "macos", "linux": "linux"}.get(sys.platform) or stop(f"cannot build on {sys.platform}")
    if system != "macos" and (a.control_only or a.test_control):
        stop("ultravox-control is part of the Mac app only")
    bezel = pathlib.Path(os.environ.get("BEZEL_SOURCE", "~/dev/bezel")).expanduser().resolve()
    clack = pathlib.Path(os.environ.get("CLACK", "~/dev/clack/build/clack")).expanduser().resolve()
    app = HERE.parent / "app"
    text = (app / "bezel.toml").read_text()
    config = tomllib.loads(text)
    web, bundle = config["app"]["web"], config["bundle"]
    needed = [clack] if a.control_only or a.test_control else [bezel / "build" / "bezel", clack, REPO / web / "index.html"]
    for file in needed:
        if not file.is_file():
            stop(f"missing {file}" + (" (pnpm --filter ultravox-desktop build makes it)" if file.name == "index.html" else ""))
    if commands.main([str(app)]):
        return 1
    if system == "macos" and not a.skip_bridge:
        bridge.build()
    features = set() if a.open_source else set(commands.FEATURES)
    if a.local_qa:
        features.add("local-qa")
    out = pathlib.Path(a.out or ("ultravox-control" if a.control_only else "ultravox" if a.no_bundle else MADE[system])).resolve()
    release = ["--release"] if a.release else []
    bundled = not a.no_bundle
    with tempfile.TemporaryDirectory(prefix="ultravox-build-") as tmp:
        tmp = pathlib.Path(tmp).resolve()
        source = staged(tmp / "source", features)
        if a.open_source and commands.main([str(source / "app"), "--open-source"]):
            return 1
        if a.test_control:
            return subprocess.run([str(clack), "test"], cwd=source / "control").returncode
        control = tmp / "ultravox-control"
        minimum = bundle["minimum_macos"]
        if bundled and system == "macos":
            if subprocess.run([str(clack), "build", *release, "-o", str(control)], cwd=source / "control", env={**os.environ, "MACOSX_DEPLOYMENT_TARGET": minimum}).returncode:
                return 1
            oldest(control, minimum)
        if a.control_only:
            copy(control, out)
            return 0
        (tmp / "sdk").mkdir()
        sdk(bezel, source, tomllib.loads((app / "clack.toml").read_text())["package"]["name"], tmp / "sdk")
        root = tmp / "app"
        root.mkdir()
        config = tomllib.loads(settings(text, REPO / web, a.identifier, system))
        bundle = config["bundle"]
        files = [web, *config["native"]["clack_sources"], *([bundle["icon"], bundle["entitlements"], *bundle["resources"]] if bundled else [])]
        for f in files:
            copy(REPO / f, root / f)
        if bundled:
            info_plist(REPO / bundle["info_plist"], root / bundle["info_plist"])
        (root / "bezel.toml").write_text(settings(text, root / web, a.identifier, system))
        made = tmp / MADE[system] if bundled else out
        run = [str(bezel / "build" / "bezel"), "build", *TARGETS[system], *release, *([] if bundled else ["--no-bundle"]), "-o", str(made), str(root)]
        code = subprocess.run(run, env={**os.environ, "BEZEL_HOME": str(tmp / "sdk"), "CLACK": str(clack)}).returncode
        if code or not bundled:
            return code
        if system != "macos":
            out.parent.mkdir(parents=True, exist_ok=True)
            shutil.move(made, out)
            print(out)
            return 0
        oldest(made / "Contents/MacOS" / bundle["executable"], minimum)
        finish(made, control, REPO / bundle["entitlements"])
        replace(made, out)
        print(out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
