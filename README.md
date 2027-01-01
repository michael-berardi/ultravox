# UltraVox

Press a shortcut. Speak. Your words appear in the Mac app you’re using, without your voice leaving your device.

**After one model download, transcription works offline. The core is free and MIT-licensed; the Mac installer is under 7 MB, models extra.**

[Website](https://paretocybernetics.com/projects/ultravox/) · [Guide](docs/guide.md) · [Releases](https://github.com/michael-berardi/ultravox/releases) · [Changelog](CHANGELOG.md)

<p align="center">
  <img src="docs/recorder.png" alt="The UltraVox recording panel" width="360">
</p>

## Why UltraVox

- **Your words stay put.** Private messages, client notes and half-formed ideas are transcribed on your device, not someone else's server.
- **Speak where you type.** On the Mac, press a shortcut, talk, and the text lands in the app you were using.
- **More than dictation.** Transcribe audio files, and supported links when yt-dlp and FFmpeg are installed.
- **It learns your vocabulary.** Add the names and terms it should spell correctly.
- **History you control.** Past transcripts are kept on your computer until you delete them.

## Install

Download the file for your computer from [UltraVox 0.15.15](https://github.com/michael-berardi/ultravox/releases/tag/v0.15.15):

- **Mac** (macOS 14 or newer, Apple silicon): `UltraVox-macos-arm64.pkg`. Signed and notarized by Apple.
- **Windows** (10 or 11, x86-64): `UltraVox-windows-x86_64-setup.exe`. It is not signed yet: if Windows warns you, choose **More info**, then **Run anyway**.
- **Linux** (Ubuntu 22.04 or newer, x86-64): `UltraVox-linux-x86_64.AppImage`. Make it executable and start it. [What it needs](docs/guide.md#requirements)

Coming from 0.13.7 or older? Download by hand once; your data moves over and macOS asks for permissions again. [Upgrade notes](docs/guide.md#install) You can also [build it yourself](docs/guide.md#build-from-source).

## First use

1. Open UltraVox and allow the microphone. On the Mac, also allow Accessibility so it can type into other apps.
2. Download the English speech model.
3. On the Mac, choose a shortcut in **Settings → Shortcut**.
4. Press it, speak, and press it again. Your words appear where you were typing; if not, paste them.

On Windows and Linux, record with the button in the window and paste the text from the clipboard.

## Free and Pro

Everything above is free and open source. An optional **Pro** license adds meeting and lecture recording, Voice Studio and more themes, in the official app only, with a 14-day trial. Recording and Voice Studio are for the Mac; recording needs macOS 15. [Compare them](docs/guide.md#the-core-is-free-pro-is-optional)

## Compatibility and limitations

Mac transcription is English only. Windows and Linux add other languages with a second model, but have no global shortcut or typing into other apps yet. English transcription there needs a processor with AVX2.

## Privacy

- No telemetry, analytics or crash reports. Your voice and text stay on your computer.
- UltraVox goes online for downloads you start and one anonymous update check a day, which you can turn off.
- The official app sends a random ID to the license service at launch and every 12 hours, even without Pro.
- Recordings and text stay until you delete them.
- [PRIVACY.md](PRIVACY.md) lists every request and file.

## Contributing

Reports and small pull requests are welcome. Leave recordings, transcripts and personal details out of them. [How to help](docs/guide.md#contributing) · [Updates](docs/updates.md)

## License

[MIT](LICENSE), except for the Pro features in the official app, which are licensed separately. UltraVox builds on [other open-source work](docs/guide.md#license-and-acknowledgements), including OpenSuperWhisper, whisper.cpp and Phonon-2.

Part of [Pareto Cybernetics](https://paretocybernetics.com/projects/ultravox/).
