# UltraVox

UltraVox turns speech into text on your own computer. Dictate into other apps, or transcribe a recording, without uploading your voice.

[Website](https://paretocybernetics.com/projects/ultravox/) · [Download](https://github.com/michael-berardi/ultravox/releases/tag/v0.14.0) · [Guide](docs/guide.md) · [Changelog](CHANGELOG.md)

<p align="center">
  <img src="docs/recorder.png" alt="The UltraVox recording panel" width="360">
</p>

Use it for the things you would not send to someone else's server: a private message, notes about a client, an idea that is not ready. You download a speech model once. After that, transcription works without an internet connection.

## Install

You need macOS 14 or newer on Apple silicon. Download the installer, `UltraVox-macos-arm64.pkg`, from [UltraVox 0.14.0](https://github.com/michael-berardi/ultravox/releases/tag/v0.14.0) and open it. It is signed and checked by Apple.

If you have version 0.13.7 or older, download this version by hand once. Your settings, history, models and recordings move over, and macOS asks for permissions again. [Moving from an older version](docs/guide.md#install)

This version is for the Mac only. Windows and Linux are being moved to the same new base and come back in a later version. Until then you can use the last ones: [0.12.4 for Windows](https://github.com/michael-berardi/ultravox/releases/tag/v0.12.4) and [0.11.0 for Linux](https://github.com/michael-berardi/ultravox/releases/tag/v0.11.0). You can also [build UltraVox yourself](docs/guide.md#build-from-source) on a Mac.

## First use

1. Open UltraVox and allow the microphone and Accessibility. macOS needs the second one so that UltraVox can type into other apps.
2. Download the English speech model.
3. Choose a shortcut in **Settings → Shortcut**.
4. Press the shortcut, speak, and press it again. The text appears where you were typing. If it does not, paste it from the clipboard.

## What it does

- **Dictation** into other apps.
- **Transcription** of audio files, and of supported links if yt-dlp and FFmpeg are installed.
- **History** of what you said, kept on your computer.
- **Your own words.** Add names and terms it should spell correctly.

## Free and Pro

Everything above is free and open source. An optional **Pro** license adds meeting recording, lecture recording, a voice that sounds like you, and more themes. It works in the official app and has a 14-day trial. Meeting and lecture recording need macOS 15. [Compare them](docs/guide.md#the-core-is-free-pro-is-optional)

## Privacy

- No telemetry, analytics or crash reports. Your voice and text stay on your computer.
- UltraVox goes online for downloads you start and one anonymous update check a day, which you can turn off.
- The official app sends a random ID to our license service at launch and every 12 hours, even without Pro.
- Recordings and text stay until you delete them.
- [PRIVACY.md](PRIVACY.md) lists every request and file.

## Contributing

Reports and small pull requests are welcome. Please leave recordings, transcripts and personal details out of them. [How to help](docs/guide.md#contributing) · [Updates](docs/updates.md)

## License

[MIT](LICENSE), except for the Pro features in the official app, which are licensed separately. UltraVox builds on [other open-source work](docs/guide.md#license-and-acknowledgements), including OpenSuperWhisper, whisper.cpp and Phonon-2.

Part of [Pareto Cybernetics](https://paretocybernetics.com/projects/ultravox/).
