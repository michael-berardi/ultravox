# Changelog

## 0.15.17 (2027-01-02)

- Rebuilt with Clack 0.12.0 and Bezel 0.7.14.

## 0.15.16 (2027-01-02)

- Rebuilt with Clack 0.11.0 and Bezel 0.7.13.

## 0.15.15 (2027-01-01)

- Rebuilt with Clack 0.10.13 (fixing borrowed-view use-after-free in `splitn`/`rsplitn` and view-returning calls) and Bezel 0.7.13.

## 0.15.14 (2026-12-29)

- Rebuilt with Bezel 0.7.13 and Clack 0.10.12.

## 0.15.13 (2026-12-29)

- Rebuilt with Bezel 0.7.12 and Clack 0.10.12.

## 0.15.12 (2026-12-29)

- Rebuilt with Bezel 0.7.12 and Clack 0.10.11.

## 0.15.11 (2026-12-29)

- Rebuilt with Bezel 0.7.9 and Clack 0.10.11.

## 0.15.10 (2026-12-28)

- Rebuilt with Bezel 0.7.8 and Clack 0.10.10.

## 0.15.9 (2026-12-28)

- Rebuilt with Bezel 0.7.7 and Clack 0.10.9.

## 0.15.8 (2026-12-28)

- Detect when the running UltraVox app bundle has been replaced, moved, or deleted on disk (for example after an in-place update without restarting). Both recording and the `--speech-worker` transcription helper now fail immediately with a clear restart message instead of returning misleading microphone-mute or missing-binary errors.

## 0.15.7 (2026-12-28)

- Rebuilt with Clack 0.10.7 and Bezel 0.7.4.

## 0.15.6 (2026-12-27)

- Fixed custom dictionary fuzzy matching so versioned terms no longer corrupt other versions (for example `Model 5.5` no longer rewrites `Model 5.6` to `Model 5.5.6`), and prevented trailing plural stripping and cross-word fuzzy merging (`build plans`, `WidgetBot is`).
- Fixed spaced decimal dots produced by speech recognition (`5 .6` -> `5.6`), including when the custom dictionary is empty, and aligned decimal/hyphenated token handling in fuzzy matching.
- Added ASCII first-character and Unicode-safe length fast paths to dictionary replacement.

## 0.15.5 (2026-12-27)

- Updated the UltraVox app icon across macOS, Linux, and Windows to the new red-phosphor Pareto Cybernetics icon (keeping the macOS menu-bar template icon monochrome).

## 0.15.4 (2026-12-27)

- Built with Clack 0.10.4 and Bezel 0.7.3.
- Phonon-2 now runs in a transient `--speech-worker` child process that exits after 10 seconds idle, keeping the main UltraVox process around 35 MB RAM and returning 100% of model memory to the OS between transcriptions.
- Switched UltraVox's Bezel app origin to `bezel://ultravox`.
- Fixed UltraVox getting stuck in the "Transcribing" state when nothing is being transcribed: interrupted rows from a previous session are recovered to Failed (preserving Retry) on startup, background transcription watchers finalize abandoned or failed tasks, `get_app_status` reports real active transcription state, and deleting recordings clears active processing rows immediately.
- macOS: aligned the traffic-light window buttons vertically with the title bar header line.

## 0.15.3 (2026-12-26)

- Built with Clack 0.10.2 and Bezel 0.7.3.

## 0.15.2 (2026-12-26)

- Built with Clack 0.10.0 and Bezel 0.7.1.

## 0.15.1 (2026-12-25)

- Security: the packages that build UltraVox's window are updated (Vite, PostCSS, Nano ID, Browserslist, semver and source-map-js). GitHub listed 15 known faults in the old ones. They concern building UltraVox from its source: none of that code is in the app, and the window made with the new packages is the same byte for byte.
- Windows: an update that goes wrong brings the old version back in more cases: when the computer stops in the middle of it, and when something, such as a virus scanner, takes a new file away.

## 0.15.0 (2026-12-25)

- UltraVox for Windows and Linux is back, without Rust: the same app as on the Mac, on Bezel's window for each system. Windows 10 and 11, and Linux from Ubuntu 22.04, on 64-bit Intel and AMD processors.
- Windows and Linux: transcription in other languages finds the language by itself again. With the language on automatic, the versions before gave no text.
- Windows and Linux: cancelling now stops a transcription in another language too, and Whisper also runs on processors without AVX2.
- Windows and Linux: English transcription, media files (MP3, M4A, FLAC, Ogg, Opus, WebM and more), history, dictionary, Pro licenses in the system's credential store, and updates in the app work as on the Mac.
- A model download goes on by itself after a dropped or stalled connection, takes as long as it needs, and can be cancelled while nothing arrives. Before, Whisper models had to arrive whole within five minutes, and an error page of the server could be saved as a model.
- Windows: connections are checked by Windows itself, so they also work on a new computer that does not have all root certificates yet.
- Windows and Linux: the title bar follows UltraVox's theme, and starting UltraVox again shows the window of the one that runs.
- Linux: an update replaces the AppImage in one step, also when the download folder is on another disk, and the previous version comes back if the new one does not start.
- Windows: an update installs silently and starts UltraVox again.

## 0.14.0 (2026-12-25)

- UltraVox no longer contains Rust. The app behind the window is written in Clack and runs on Bezel instead of Tauri. The interface, your settings, history, models, shortcuts and macOS permissions stay as they are.
- Transcribes more files: AAC with 5.1 channels, MP4 files with Dolby Digital sound, and 24-bit WAV files stored in 32-bit containers.
- Microphone capture sizes its buffer once from the device's maximum frame count, sets AUHAL maximum frames per slice before initialization, and reports oversized dropped chunks without allocating on the audio thread.
- Refreshing the microphone list no longer leaks thread memory on each call.
- Launching with `--headless`, `--mirror`, or `--manifest` no longer collides with the running app's single-instance lock.
- `NO_PROXY=*` now bypasses HTTP and HTTPS proxies for IP-address URLs as well as hostnames.
- TLS certificate verification state stays alive until all Network.framework callbacks finish on connection teardown.
- File transcription invoked through `transcribe_file` runs on a background thread instead of blocking the interface.
- This version builds for the Mac only. Windows and Linux are being moved to Clack and Bezel too, and come back in a later version.

## 0.13.10 (2026-12-22)

- The Mac app is notarized by Apple again. The 0.13.9 download was not, so macOS refused to open it.
- Updating inside the app works again from 0.13.8. The 0.13.9 release lacked the checksum file the updater needs, so 0.13.8 never offered it. If you installed 0.13.9 by hand, this version is offered to you as well.
- The installer package is back, and the source of 0.13.9 and this version is published. Nothing else changed in the app.

## 0.13.9 (2026-12-20)

- On macOS, English (Phonon-2) is now the only transcription model. Existing multilingual selections switch to English. If Phonon-2 is not already installed, download it in the app.
- Windows and Linux still offer multilingual Whisper.

## 0.13.8 (2026-11-30)

### Identity
- UltraVox now uses the bundle identifier `com.paretocybernetics.ultravox` (development builds: `com.paretocybernetics.ultravox.dev`). On first launch it moves your settings, history, models, recordings and preferences from the identifier earlier versions used, rewrites the paths stored inside them, and never overwrites anything that already exists in the new location.
- macOS ties permissions to the identifier, so it asks for each permission again after the move; the permission panel explains why.
- Earlier versions cannot install 0.13.8 through their built-in updater. Download it once from the release page; later updates work in the app again.
- The startup guard of the temporary 0.13.3 identity bridge is removed: it would otherwise stop the new identity from opening.

## 0.13.7 (2026-11-27)

### Privacy
- A minute after launch, UltraVox now sweeps expired leftovers that a crash or force quit can strand: update staging, Retex output and atomic-write temporaries older than an hour, and interrupted model downloads and development sandboxes older than a day. Only exact UltraVox-owned names are matched in folders you can choose (`ULTRAVOX_DATA_DIR`, a shared models folder), so other files there are never removed.
- Interrupted model downloads are named after the full model file (`ggml-base.bin.part`), so the sweep can match them exactly. Partials left by earlier builds (`ggml-base.part`) are swept too.
- [PRIVACY.md](PRIVACY.md) now lists every local write and how long it lasts, including webview storage and how to clear it.

## 0.13.6 (2026-11-26)

Privacy hardening and update contract v1 ([docs/updates.md](docs/updates.md)).

### Updates
- **Check for updates automatically** (Settings → Updates, on by default) now turns the release check itself off, not just installs. The check runs at most once every 24 hours and is one anonymous GET with the fixed User-Agent `ultravox-update-check`. It sends no app version. It runs in the background with a 4-second timeout and records the cause of a failure, shown in Settings → Updates.
- **Install updates automatically** is now off by default. A saved choice to turn it on is kept.
- New update notice under the top bar when a check finds a newer release: "UltraVox <new> is available — you have <current>." with short release notes, **Install Update**, **Remind Me Later**, **Skip This Version** and an unchecked "Automatically download and install updates in the future" box. It does not block the window, shows at most once a day per version, and a skipped version stays quiet until a newer one exists.
- Settings → Updates is compact: one switch per row without captions, then the version on the left and **Check Now** on the right of the same row, with one result line after a check.
- Update downloads go to a temporary folder that is removed on success and on every failure, and the rollback copy of the previous version is removed once the new version has run for a minute.
- The private QA feed override accepts only plain-HTTP loopback URLs (no other host or credentials); consumer builds still ignore it.
- No update request runs with `ULTRAVOX_NO_UPDATE_CHECK=1`, in CI, under an agent host (`CLAUDECODE`, `CODEX_SANDBOX`, `GEMINI_CLI`) or in development mirror builds. An unreadable preference file keeps automatic checks off.
- Official Pro builds: the authenticated Pareto update channel is consulted only on **Check Now**, never by automatic checks, and is covered by the same opt-outs.
- Checksum, Developer ID, designated-requirement and notarization verification are unchanged.

### Privacy
- On Unix, the default app data directory and the recordings, models and Voice Studio directories are 0700. Settings, history, audio, voice and update files are 0600. A directory chosen with `ULTRAVOX_DATA_DIR` is used as-is, but UltraVox still applies 0700 to directories it uses there and 0600 to files it creates; symlinked directories keep their own permissions.
- Startup loads an installed model and never downloads one. Phonon-2 is fetched only after you pick an English model that is not installed, or click Download.
- `yt-dlp` media imports run with `--no-cache-dir`.
- Build and packaging scripts set `DO_NOT_TRACK=1` and `HOMEBREW_NO_ANALYTICS=1`.
- New [PRIVACY.md](PRIVACY.md) lists every network request, including the official build's licensing check, and every local store, with how to delete it. The README Privacy section is a five-line summary that links to it.

### Export
- `Scripts/export-open-source.sh` now fails an export that drops `docs/updates.md` (with its marker), `PRIVACY.md`, `CHANGELOG.md`, `private_fs.rs` or the gated update check.
