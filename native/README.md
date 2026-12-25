# UltraVox native layer

Microphone recording, media decoding and the Phonon-2 speech engine in C and Objective-C. macOS 14 or later on Apple silicon.

- `include/uv_native.h`: the C interface
- `src/lib.clack`: the same for Clack (`clack.toml` makes this folder a package)
- `vendor/UPSTREAM.txt`: the three C sources from others, with version, origin and licence

## Formats

| Files | Read by |
|---|---|
| WAV | `c/pcm.c` |
| MP3, M4A, M4B, MP4, M4V, MOV, AAC, FLAC, AIFF, CAF | AudioToolbox |
| Ogg, Opus, OGA | `c/ogg.c`; Opus and FLAC packets go to AudioToolbox, Vorbis to libvorbis |
| MKV, WebM | nestegg; packets as above |

The type comes from the content of a file, never from its name.

## Rules

- Features (`c/mel.c`) must stay the same bits as those the model was measured with. `tests/test_speech.c` holds their checksum. No fast-math, no fused multiply-add.
- The engine's libraries keep pointers into the loaded model until they are destroyed, and share one thread pool: threads are set once per process and one decode runs at a time.
- With the system's default microphone, audio just stops when the device disappears; a chosen device ends the recording. Both keep what was recorded.

## Tests

`tests/run.sh` builds and runs them; `SANITIZE=address,undefined` or `SANITIZE=thread` makes a checking build. `clack test` runs those of the Clack package. No microphone is opened: recording is tested with a source of its own and a pretend CoreAudio.
