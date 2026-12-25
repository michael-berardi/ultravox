#!/usr/bin/env python3
"""Tests of the tools and the settings; nothing is built. python3 -I tools/test_tools.py"""
import contextlib, io, json, pathlib, plistlib, sys, tempfile, tomllib, unittest, unittest.mock

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import build, commands

ROOT = HERE.parent
REPO = ROOT.parent
PAGE = REPO / "apps/desktop"


def quiet(run, *args):
    out = io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
        code = run(*args)
    return code, out.getvalue()


class Commands(unittest.TestCase):
    def app(self, **files):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        src = pathlib.Path(folder.name) / "src"
        for name, text in files.items():
            file = src / (name.replace("__", "/") + ".clack")
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text(text)
        return src / "main.clack"

    def test_finds_commands_in_every_module(self):
        found = commands.commands(self.app(
            main='mod dispatch;\nmod a;\n#[path = "odd_name.clack"]\npub(crate) mod c;\n#[cfg(test)]\nmod missing;\n// #[command]\nfn no() {}\nconst S: &str = "\n#[command]\nfn text() {}";',
            a="pub mod b;\npub mod inner {\n    pub mod deeper { }\n    #[command]\n    pub fn within() { }\n}", a__b="#[command]\n#[allow(dead_code)]\n// why\npub(crate) fn deep(x: Vec<(String, u32)>, y: Option<HashMap<String, u8>>) -> Result<(), String> { }",
            odd_name="#[command(async)]\npub async fn odd() { }"))
        self.assertEqual({n: c["path"] for n, c in found.items()}, {"deep": "crate::a::b::deep", "within": "crate::a::inner::within", "odd": "crate::c::odd"})
        self.assertEqual(found["deep"]["args"], [("x", "Vec<(String, u32)>"), ("y", "Option<HashMap<String, u8>>")])
        self.assertTrue(found["odd"]["threaded"] and not found["deep"]["threaded"])

    def test_wrappers(self):
        found = commands.commands(self.app(main="""
#[command]
fn one(app: AppHandle, state: desktop::State<'_, Arc<Mutex<M>>>, record_path: Option<String>, sha256: String, window: desktop::Webview) -> Result<(), String> { }
#[command]
async fn two(mut session_id: String) -> Result<Vec<(String, ())>, Failure> { }
#[command]
fn three() { }
#[command]
fn four() -> Snapshot { }
"""))
        text = commands.dispatcher(found, ["main", "display-*"])
        for part in ('if !(window == "main" || window.starts_with("display-")) {',
                     'crate::one(desktop::handle(), desktop::handle().state(), ipc::optional(call, "recordPath")?, ipc::arg(call, "sha256")?, desktop::WebviewWindow::new(&call.window)) {\n        Ok(_) =>',
                     '"one" => ipc::now(one(&call)),', '"two" => ipc::later(call, two),',
                     'desktop::async_runtime::block_on(crate::two(ipc::arg(call, "sessionId")?)) {\n        Ok(value) => ipc::json(value),',
                     "    crate::three();", "    ipc::json(crate::four())"):
            self.assertIn(part, text)

    def test_refuses_what_it_cannot_do(self):
        for text in ("#[command]\nstruct A;", "#[command]\nfn a<T>(x: T) { }", "#[command]\nfn a() { }\n#[command]\nfn a() { }", "mod gone;"):
            with self.assertRaises(commands.Wrong):
                commands.commands(self.app(main=text))

    def test_the_public_app_has_the_same_commands(self):
        entry = ROOT / "app/src/lib.clack"
        public = commands.commands(entry, ())
        self.assertEqual(set(public), set(commands.commands(entry)))
        self.assertEqual(public["vs_speak"]["path"], "crate::pro_api::voice_studio::vs_speak")
        self.assertTrue(public["transcribe_file"]["threaded"])

    def test_dispatcher_is_up_to_date(self):
        code, said = quiet(commands.main, [str(ROOT / "app"), "--check"])
        self.assertEqual(code, 0, said)


class Build(unittest.TestCase):
    def test_features_are_settled(self):
        old = """#[cfg(feature = "ultravox-pro")]
mod a; // feature = "ultravox-pro" stays
#[cfg(not(any(feature = "ultravox-pro", unix)))]
fn b() { let s = "feature = \\"x\\""; if cfg!(feature = "local-qa") { } }
#[cfg_attr(feature = "local-qa", allow(dead_code))]
struct C;
"""
        new = build.settle(old, {"ultravox-pro"})
        self.assertEqual(new, old.replace('cfg(feature = "ultravox-pro")', "cfg(all())").replace('any(feature = "ultravox-pro", unix)', "any(all(), unix)")
                         .replace('cfg!(feature = "local-qa")', "cfg!(any())").replace('cfg_attr(feature = "local-qa"', "cfg_attr(any()"))
        self.assertIn("#[cfg(any())]\nmod a;", build.settle(old, set()))

    def test_no_feature_is_left_in_a_package(self):
        for name in ("app", "control"):
            for file in (ROOT / name / "src").rglob("*.clack"):
                self.assertNotRegex(commands.blank(build.settle(file.read_text(), {"ultravox-pro"})), r"cfg[^\n]*\bfeature\s*=", file.name)

    def test_info_plist_without_bezels_keys(self):
        with tempfile.TemporaryDirectory() as folder:
            to = pathlib.Path(folder) / "Info.plist"
            build.info_plist(PAGE / "macos/Info.plist", to)
            keys = plistlib.loads(to.read_bytes())
        self.assertNotIn("CFBundleName", keys)
        self.assertEqual(keys["CFBundleDisplayName"], "UltraVox")
        self.assertIn("NSMicrophoneUsageDescription", keys)


class Settings(unittest.TestCase):
    def setUp(self):
        self.text = (ROOT / "app/bezel.toml").read_text()
        self.bezel = tomllib.loads(self.text)

    def test_one_version_everywhere(self):
        version = json.loads((PAGE / "package.json").read_text())["version"]
        self.assertEqual(json.loads((REPO / "package.json").read_text())["version"], version)
        self.assertEqual(self.bezel["app"]["version"], version)
        for package in ("app", "bridge", "control", "core"):
            self.assertEqual(tomllib.loads((ROOT / package / "clack.toml").read_text())["package"]["version"], version, package)

    def test_what_saved_data_and_permissions_hang_on(self):
        self.assertEqual(self.bezel["bundle"]["identifier"], "com.paretocybernetics.ultravox")
        self.assertEqual(self.bezel["bundle"]["executable"], "ultravox")
        self.assertEqual(self.bezel["app"]["name"], "UltraVox")
        self.assertEqual(self.bezel["app"]["origin"], "tauri://localhost")

    def test_every_file_is_there(self):
        bundle = self.bezel["bundle"]
        for file in (bundle["icon"], bundle["info_plist"], bundle["entitlements"], *bundle["resources"], *self.bezel["native"]["clack_sources"],
                     *("third_party/phonon2/" + name for names in build.LIBRARIES.values() for name in names)):
            self.assertTrue((REPO / file).is_file(), file)

    def test_the_reminder_window_may_call(self):
        text = (ROOT / "app/src/lib.clack").read_text()
        for label in commands.WINDOWS[1:]:
            self.assertIn(f'"{label}"', text)
            self.assertIn(label, self.bezel["window_capabilities"])

    def test_a_program_for_a_newer_macos_is_refused(self):
        said = unittest.mock.Mock(stdout="cmd LC_BUILD_VERSION\n platform 1\n    minos 27.0\n      sdk 27.2\n")
        with unittest.mock.patch.object(build.subprocess, "run", return_value=said):
            build.oldest(pathlib.Path("ultravox-control"), "27.0")
            with self.assertRaisesRegex(SystemExit, "ultravox-control is built for macOS 27.0, not 14.0"):
                build.oldest(pathlib.Path("ultravox-control"), "14.0")

    def test_another_identifier(self):
        text = build.settings(self.text, PAGE, "com.example.x")
        new = tomllib.loads(text)
        self.assertEqual(new["bundle"]["identifier"], "com.example.x")
        self.assertNotIn(self.bezel["bundle"]["identifier"], text)
        self.assertIn("script-src 'self' 'sha256-", new["security"]["csp"])
        self.assertEqual(build.script_hashes("<script>a()</script><script src='x.js'></script>"), " 'sha256-qVpDBgj7bpq5hMAcGp3AOc79J3Y1Z4HvySTwKrWDoy4='")

    def test_a_second_launch(self):
        for system in build.LIBRARIES:
            for asked in (None, "com.example.x"):
                new = tomllib.loads(build.settings(self.text, PAGE, asked, system))
                self.assertEqual(new["app"].get("single_instance"), None if system == "macos" else new["bundle"]["identifier"])

    def test_linux_and_windows_have_the_engine_as_a_resource(self):
        for system, names in build.LIBRARIES.items():
            new = tomllib.loads(build.settings(self.text, PAGE, None, system))["bundle"]
            for name in names:
                self.assertEqual(new["resources"].get("third_party/phonon2/" + name), None if system == "macos" else "phonon2/" + name)
            self.assertEqual(new["icon"].endswith(".icns"), system == "macos")
            self.assertTrue((REPO / new["icon"]).is_file())
        self.assertIn('folder.join("phonon2")', (ROOT / "app/src/lib.clack").read_text())


if __name__ == "__main__":
    unittest.main()
