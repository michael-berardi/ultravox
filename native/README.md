# UltraVox native layer

Microphone recording, media decoding and the speech engines in C. macOS 14 or later on Apple silicon; Linux (glibc 2.35, as in Ubuntu 22.04) and Windows 10 or later on x86-64.

- `include/uv_native.h`: the C interface
- `src/lib.clack`: the same for Clack (`clack.toml` makes this folder a package)
- `vendor/UPSTREAM.txt`: the C sources from others, with version, origin and licence
- `../libwhisper/build.sh`: makes `libwhisper.a`, which the package links on Linux and Windows. Run it first: `../libwhisper/build.sh linux ../libwhisper/out/linux`, or the same with `windows`

What the systems do differently is in one file for each: `port_posix.c` and `port_windows.c`, `microphone_macos.m`, `microphone_linux.c` and `microphone_windows.c`, `media_macos.c` and `media.c`. All else is shared.

## Formats

| Files | macOS | Linux and Windows |
|---|---|---|
| WAV | `c/pcm.c` | the same |
| MP3, M4A, M4B, MP4, M4V, MOV, AAC, FLAC, AIFF, CAF | AudioToolbox | `c/media.c` with `mp3.c` (dr_mp3), `aac.c`, `alac.c`, `flac.c` |
| Ogg, Opus, OGA | `c/ogg.c`; Opus and FLAC packets go to AudioToolbox, Vorbis to libvorbis | `c/ogg.c` with libopus, `flac.c` and libvorbis |
| MKV, WebM | nestegg; packets as above | the same |

The type comes from the content of a file, never from its name.

Our own decoders give what macOS gives: the same length and never more than 1 step of 32768 apart, for every file in `test/fixtures` and `tests/fixtures`. Differences: of HE-AAC they decode the LC part, which reaches up to half of its sample rate; IMA ADPCM in AIFF-C is refused by name.

## Microphones

- Linux: PulseAudio, which PipeWire speaks too, and ALSA where neither runs. Both libraries are opened at run time. The names UltraVox 0.13 saved (`cpal:default`, `cpal:pulse` and other ALSA names) still work.
- Windows: WASAPI in shared mode.
- When a chosen device disappears, the recording ends. When the default one does, audio just stops on macOS, goes on with the next default under PulseAudio, and ends on Windows. What was recorded is always kept.

## Speech

- Phonon-2 is a pair of libraries in `third_party/phonon2`, checked by SHA-256. They belong into `Contents/Frameworks` of the app on macOS, into a folder `phonon2` beside the program on Windows, and there or in `../lib/ultravox/phonon2` on Linux. On x86-64 they need a processor with AVX2 and FMA; without, the error says so.
- Whisper (`uv_whisper_transcribe`, Linux and Windows only) runs on any x86-64 processor and uses SSE4.2 or AVX2 where there is one.

## Rules

- Features (`c/mel.c`) must stay the same bits as those the model was measured with. `tests/test_speech.c` holds their checksum. No fast-math, no fused multiply-add.
- The engine's libraries keep pointers into the loaded model until they are destroyed, and share one thread pool: threads are set once per process and one decode runs at a time.
- Paths are UTF-8 everywhere, on Windows too. Files go through `uv_open` and the other calls of `c/port.h`, never through `fopen`.

## Tests

`tests/run.sh` builds and runs them on macOS, Linux and Windows; `SANITIZE=address,undefined` or `SANITIZE=thread` makes a checking build. From a Mac, `SYSTEM=Linux tests/run.sh` uses Linack when installed, otherwise Docker. The default is `linux/amd64`; override with `LINUX_PLATFORM` or choose `LINUX_RUNNER=docker`. For Windows, `SYSTEM=windows CC=x86_64-w64-mingw32-gcc tests/run.sh` prefers PicoSoft when installed. Use `RUN=wine` for Wine or `COMPILE_ONLY=1 OUT=/path/to/output` to build without running. The recording test needs `_heapwalk`, available in PicoSoft 0.1.1 on macOS but not on Linux. `WHISPER=<folder of libwhisper.a>` adds those of Whisper, and `ULTRAVOX_TEST_WHISPER_MODEL=<ggml-base.bin>` runs them with a real model. `clack test` runs those of the Clack package.

No real microphone is opened: recording is tested with a source of its own, a pretend CoreAudio, and on Linux a PulseAudio server that the test starts for itself.
