# UltraVox macOS Bridge

What UltraVox needs of macOS, as a static Swift library with a small C interface. `clack/bridge` calls it.

## Capabilities

- FluidAudio PocketTTS voice cloning and speech synthesis (transcription runs in `native/`)
- Microphone and Screen Recording permission checks
- Accessibility trust, caret positioning, and text insertion
- Global recording and meeting shortcuts
- Native recording-status indicator windows
- ScreenCaptureKit meeting and system-audio-only lecture capture

The recording animation reads the existing native microphone level. It does not start a second capture stream.

## Build and test

`python3 -I clack/tools/bridge.py` builds the library; the app's build does so by itself. Its own tests:

```bash
cd swift/UltraVoxMacOSBridge
swift test
```

## License

MIT — see the repository root [`LICENSE`](../LICENSE).
