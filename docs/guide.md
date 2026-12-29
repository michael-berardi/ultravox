# UltraVox guide

The details behind the [README](../README.md).

## The core is free; Pro is optional

The UltraVox core is complete, free, and MIT-licensed: transcription, dictation, history, the manual custom dictionary, themes' free set, UltraTerm voice handoff, and the update checker. You never pay for the core.

An optional **UltraVox Pro license** unlocks the Pro features in the official build. Buying one supports signing, notarization, packaging, maintenance, and continued improvements; it is not required to use UltraVox.

| | Core (free, open source) | Pro license (optional) |
|---|---|---|
| License | MIT source | Unlocks Pro features in the official build |
| Platforms | macOS 14 or newer on Apple silicon; Windows 10 or 11 and Linux on x86-64 | Same |
| Transcription | Microphone, local files, and supported URLs | Same |
| Manual custom dictionary | Included; terms and aliases stay on device | Same |
| Retex vocabulary | Not unlocked; Retex is never invoked | macOS: explicitly selected vaults only; read-only local scan |
| Themes | Midnight, Olive, Nord Frost, Vapor, and the other free themes | The complete theme collection |
| Meeting mode | Not unlocked | System audio and microphone capture |
| Lecture mode | Not unlocked | System audio only; microphone excluded |
| Voice Studio | Not unlocked | macOS: on-device voice cloning and speech generation |
| Updates | Public release assets and checksums | Same, plus the authenticated Pareto release channel |

Pro licenses are bought and activated in **Settings → Pro**, which also offers a 14-day trial on the current device. A Pro entitlement is a server-signed, device-bound token; it unlocks Pro features in the official build only.

## Voice Studio

Voice Studio on macOS, part of Pro, is powered by FluidAudio PocketTTS. Create a local voice from dictation recordings or an imported WAV (up to ten seconds of reference audio), then generate 24 kHz mono speech from text using a cloned or built-in voice. Models download on first use; cloning and synthesis run on-device. Clone only voices you have permission to use. See the [Voice Studio guide](voice-studio.md) for language packs, CLI commands, storage, and limitations.

## Requirements

- **macOS:** 14+ on Apple Silicon; macOS 15+ for Meeting mode, Lecture mode, and system-audio capture
- **Windows:** 10 or 11 on x86-64. The window needs Microsoft's WebView2, which Windows 11 has and Windows 10 usually has; UltraVox says so when it is missing
- **Linux:** x86-64 with GTK 3 and WebKitGTK 4.1, from Ubuntu 22.04 on (`sudo apt install libwebkit2gtk-4.1-0 libfuse2`). Without FUSE, start the AppImage with `--appimage-extract-and-run`. A Pro license needs a secret service, such as GNOME Keyring
- English transcription on Windows and Linux needs a processor with AVX2, as most since 2013 have
- Microphone permission for speech recording
- On the Mac, Accessibility permission when inserting transcripts into another app or using a modifier-only global shortcut
- On the Mac, Screen Recording permission for Meeting mode and Lecture mode
- Optional on macOS for Pro Retex vocabulary: an installed `retex` command and one or more vault directories explicitly selected in **Settings → Dictionary**

## Install

Download the [UltraVox v0.15.13 release](https://github.com/michael-berardi/ultravox/releases/tag/v0.15.13) and verify it against the SHA-256 file next to it.

Since 0.13.8 UltraVox uses the bundle identifier `com.paretocybernetics.ultravox`. Versions before 0.13.8 cannot install it through their built-in updater, so download it once by hand. On first launch it moves your settings, history, models and recordings forward, and macOS asks for each permission again.

On a Mac use `UltraVox-macos-arm64.pkg`, or `UltraVox-macos-arm64.zip` if you prefer to copy the app yourself.

`UltraVox-windows-x86_64-setup.exe` installs for your user, without administrator rights. It has no publisher's signature yet, so check its SHA-256; Windows may ask before it runs it. `UltraVox-linux-x86_64.AppImage` is the whole app in one file: `chmod +x` it and start it from where it should stay, because updates replace that file.

macOS packages are Developer ID signed, notarized by Apple, and staple-verified. The app installs to `/Applications/UltraVox.app`. Building from source gives you the same core without the Pro module; see [Build from source](#build-from-source). Development builds (`pnpm app:dev`) use a separate identity and do not share the permissions you gave the official app.

## Quick start

1. Launch UltraVox and grant only the permissions needed for your workflow.
2. Download English (Phonon-2). Windows and Linux also offer multilingual Whisper.
3. On the Mac, set a global shortcut in **Settings → Shortcut**.
4. Press the shortcut, speak, then press it again to transcribe. On Windows and Linux use the record button; the text goes to the clipboard.
5. With an active UltraVox Pro license, use **Meeting mode** for system audio plus microphone, or **Lecture mode** for system audio only.

## Licensing

UltraVox source is available under the [MIT License](../LICENSE). The Pro module linked into official builds is proprietary: it is not part of this repository and is licensed separately by Pareto Cybernetics. Pro services, private release infrastructure, and commercial entitlements are provided separately as well.

The MIT license does not grant rights to the UltraVox or Pareto Cybernetics names, logos, or other brand assets. Third-party rights remain with their respective owners. See [LEGAL_NOTICES.md](../LEGAL_NOTICES.md) and [`apps/desktop/LEGAL_NOTICES.md`](../apps/desktop/LEGAL_NOTICES.md) for bundled notices.

No secrets, signing identities, or service credentials belong in the public repository.

## Build from source

You need a Mac with Apple silicon, Xcode 16 or its Command Line Tools, Python 3.11, Node.js 22 and pnpm 10.27.0. UltraVox's backend is written in [Clack](https://github.com/michael-berardi/clack) (0.7.0 or later) and its window comes from [Bezel](https://github.com/michael-berardi/bezel) (0.6.1 or later); build both from source first, as their own guides say.

```bash
git clone https://github.com/michael-berardi/ultravox.git
cd ultravox
pnpm install --frozen-lockfile

export CLACK=/path/to/clack/build/clack   # the compiler
export BEZEL_SOURCE=/path/to/bezel        # the checkout, with build/bezel in it

# Checks and tests
pnpm desktop:check
pnpm app:test
pnpm --filter ultravox-desktop test

# Build build/UltraVox.app (the Pro module is not included)
pnpm app:build
```

Source builds do not include the Pro module. Do not install a locally built app over an official installation when testing macOS permission continuity: signing identity affects permission grants.

## Architecture

- **React** draws the interface, in the web view of the system (WebKit, WebView2 on Windows, WebKitGTK on Linux).
- **Bezel** provides the window, tray menu, shortcuts and app bundle.
- **Clack** handles application state, history, the dictionary, permissioned Retex runs, downloads and the command line (`clack/`).
- **C and Objective-C** record the microphone and decode media files (`native/`), with one small file for each system.
- **Swift and FluidAudio** provide macOS permissions, accessibility, meetings, system audio and Voice Studio speech synthesis.
- **Phonon-2** (a 164 MB English model by Fermion Research, run in-process on the CPU) provides English transcription; **whisper.cpp** provides other languages on Windows and Linux.
- **The Pro module** (`clack/app/src/pro/`, `apps/desktop/src/pro/`) is compiled only into official builds and stays locked without a valid entitlement; the open-source build links stubs in its place.

Optional platform integrations degrade safely when metadata or permissions are unavailable. Transcription history and audio stay on the device.

## Contributing

Issues and focused pull requests are welcome.

1. Search existing issues before opening a duplicate.
2. Describe the user-visible behavior, operating system version, and reproduction steps.
3. Keep changes scoped and include tests for new observable behavior.
4. Run the checks in [Build from source](#build-from-source) before submitting.

Please do not include recordings, transcripts, credentials, private URLs, or personal system details in issues.

## License and acknowledgements

UltraVox source is available under the [MIT License](../LICENSE); the Pro module in official builds is proprietary and licensed separately. It builds on open-source work including:

- [OpenSuperWhisper](https://github.com/Starmel/OpenSuperWhisper)
- [whisper.cpp](https://github.com/ggerganov/whisper.cpp)
- [Phonon-2](https://huggingface.co/FermionResearch/Phonon-2) by Fermion Research (CC-BY-4.0, derived from NVIDIA Parakeet TDT 0.6B v3; native engine Apache-2.0)
- [FluidAudio](https://github.com/FluidInference/FluidAudio)
- [voice-glow](https://libraries.dev/voice) by Jakub Antalik (MIT)

Third-party licenses and notices remain with their respective projects. See [`apps/desktop/LEGAL_NOTICES.md`](../apps/desktop/LEGAL_NOTICES.md) for bundled notices.
