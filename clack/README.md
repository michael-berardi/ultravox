# UltraVox's backend

In Clack, on the Bezel app shell.

| Folder | What it is |
|---|---|
| `app` | the app: start and end, tray, hotkeys and windows (`src/lib.clack`), commands, state, updates, Pro, voice socket |
| `control` | `ultravox-control`, the command line in the app |
| `core` | audio, transcription, history, settings, model downloads. The speech engine and decoders are in `../native` |
| `bridge` | the Swift library in `../swift`, called from Clack |
| `desktop` | windows, events, menus and dialogs under the names Tauri gave them, on Bezel |
| `compat`, `library` | packages with the names of crates, and what they stand on; from UltraTerm |
| `tools` | the dispatcher, the build and the tests |

## Build and test

    pnpm install --frozen-lockfile && pnpm --filter ultravox-desktop build    # the page
    python3 -I clack/tools/build.py --release                                 # UltraVox.app with ultravox-control in it
    python3 -I clack/tools/test.py                                            # every test; with names only those, like app core

`build.py --help` lists the rest: where it looks for Bezel and the compiler, the open-source build, the signing identity. A release needs minutes; without `--release` it is much quicker.

Test an app with `--identifier com.example.test` and another `HOME`, and start it with `--headless`: no window, no hotkeys, no voice socket, and nothing of the installed app is touched.

## Look at the page

    UltraVox.app/Contents/MacOS/ultravox --mirror --screenshot /tmp/ultravox.png

A hidden copy that cannot change anything; Bezel's guide lists the options. `--headless` runs the real commands, so use it with a test identifier and `HOME`.

## What to know

- A package does not see the features a program is built with. `build.py` settles them in a copy of the source; `[features]` in `app/clack.toml` is only for `clack test`.
- `#[command]` functions run on the main thread, `async fn` ones on a thread of their own.
- On the Mac one UltraVox per user is held by a lock file, not by Bezel's single instance, which would bring the window up when UltraTerm starts UltraVox in the background. On Windows and Linux it is Bezel's, and a second launch shows the window.
- Without a certificate the app is signed for this Mac only and without the hardened runtime, which would refuse the speech engine's libraries.
