#!/bin/sh
# Builds and runs the tests of the native layer on macOS, Linux and Windows. No microphone is opened.
# SANITIZE=address,undefined or thread: a checking build. SYSTEM=windows CC=x86_64-w64-mingw32-gcc: build for Windows elsewhere;
# WHISPER=<folder of ../libwhisper/build.sh>: also those of whisper.c. COMPILE_ONLY=1 builds and runs nothing; the programs stay in OUT.
# RUN=<program> runs the tests with it (RUN=wine), RUN= runs nothing. Without RUN, Windows programs built on macOS or Linux run in
# PicoSoft where it is installed. SYSTEM=Linux on another system builds and tests in a Linux container: LINUX_RUNNER=linack or docker
# (linack where installed), LINUX_PLATFORM (default linux/amd64, as shipped), LINUX_IMAGE (default debian:trixie-slim; gcc and PulseAudio are installed in it when missing).
set -eu
cd "$(dirname "$0")/.."
system=${SYSTEM:-$(uname -s)}
if [ "$system" = Linux ] && [ "$(uname -s)" != Linux ]; then
    runner=${LINUX_RUNNER:-}
    if [ -z "$runner" ]; then if command -v linack >/dev/null; then runner=linack; else runner=docker; fi; fi
    case $runner in linack|docker) ;; *) echo "LINUX_RUNNER is linack or docker, not $runner" >&2; exit 2 ;; esac
    command -v "$runner" >/dev/null || { echo "tests for Linux need $runner, which is not installed" >&2; exit 2; }
    if [ -n "${CC:-}${RUN:-}" ]; then echo "CC and RUN do not reach the Linux container; use LINUX_IMAGE" >&2; exit 2; fi
    repo=$(cd .. && pwd)
    set -- --rm --platform "${LINUX_PLATFORM:-linux/amd64}" -v "$repo:$repo:ro" -w "$repo/native" -e "SANITIZE=${SANITIZE:-}" -e "COMPILE_ONLY=${COMPILE_ONLY:-}"
    if [ -n "${OUT:-}" ]; then mkdir -p "$OUT"; o=$(cd "$OUT" && pwd); set -- "$@" -v "$o:$o" -e "OUT=$o"; fi
    if [ -n "${WHISPER:-}" ]; then w=$(cd "$WHISPER" && pwd); set -- "$@" -v "$w:$w:ro" -e "WHISPER=$w"; fi
    if [ "$runner" = linack ]; then set -- "$@" --memory "${LINUX_MEMORY:-6G}"; fi
    exec "$runner" run "$@" "${LINUX_IMAGE:-debian:trixie-slim}" sh -ec '
        if ! command -v cc >/dev/null || ! command -v pulseaudio >/dev/null || ! command -v pactl >/dev/null; then
            apt-get update -qq
            DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends gcc libc6-dev pulseaudio pulseaudio-utils >/dev/null
        fi
        exec sh tests/run.sh'
fi
if [ -n "${OUT:-}" ]; then out=$OUT; mkdir -p "$out"; else out=$(mktemp -d); trap 'rm -rf "$out"' EXIT; fi
flags="-O2 -g -Wall -Wextra -Werror -Iinclude -Ivendor/libogg/include -Ivendor/libvorbis/include -Ivendor/libvorbis/lib -Ivendor/nestegg/include"
speech="c/pcm.c c/decode.c c/ogg.c c/mkv.c c/vorbis.c c/mel.c c/recorder.c"
own="c/opus.c c/media.c c/codecs.c c/aac.c c/alac.c c/flac.c c/mp3.c c/port_other.c"
exe=
case $system in
Darwin)
    CC=${CC:-clang}
    flags="$flags -mmacosx-version-min=14.0 -fobjc-arc"
    libs="-framework AudioToolbox -framework CoreAudio -framework CoreFoundation -framework Foundation"
    all="$speech c/port_posix.c c/media_macos.c c/microphone_macos.m" ;;
Linux)
    CC=${CC:-cc}
    flags="$flags -std=gnu11 -D_GNU_SOURCE -pthread -Wno-unused-result -Wno-format-zero-length -Wno-format-truncation"
    libs="-ldl -lm"
    all="$speech c/port_posix.c $own c/microphone_linux.c" ;;
MINGW*|MSYS*|windows)
    CC=${CC:-gcc}
    flags="$flags -std=gnu11 -D_GNU_SOURCE -Wno-unknown-pragmas -Wno-format-zero-length -Wno-format-truncation"
    libs="-static -lole32 -lpthread"
    exe=.exe
    all="$speech c/port_windows.c $own c/microphone_windows.c" ;;
*) echo "no tests for $system" >&2; exit 2 ;;
esac
if [ -n "${SANITIZE:-}" ]; then flags="$flags -fsanitize=$SANITIZE"; fi
# libvorbis 1.3.7 shifts a set bit into the sign bit; harmless with clang and gcc, and the file stays as released
if [ "${SANITIZE:-}" = address,undefined ]; then flags="$flags -fno-sanitize=shift"; fi
build() {                               # object files of the sources given, six at a time
    made=
    for source; do
        case $source in c/opus.c) more="-w -Ivendor/opus/include -Ivendor/opus/celt -Ivendor/opus/silk -Ivendor/opus" ;; *) more= ;; esac
        $CC $flags $more -c -o "$out/$(basename "$source").o" "$source" & made="$made $!"
        set -- $made
        if [ $# -ge 6 ]; then finish $made; made=; fi
    done
    finish $made
}
finish() { for job; do wait "$job" || exit 1; done; }
build $all c/phonon.c c/unpack.c c/clack.c
objects=$(for source in $all; do echo "$out/$(basename "$source").o"; done)
$CC $flags -o "$out/record$exe" tests/test_record.c "$out/clack.c.o" "$out/phonon.c.o" "$out/unpack.c.o" $objects $libs
$CC $flags -o "$out/media$exe" tests/test_media.c "$out/phonon.c.o" $objects $libs
$CC $flags -o "$out/unpack$exe" tests/test_unpack.c "$out/unpack.c.o" $objects $libs
$CC $flags -o "$out/speech$exe" tests/test_speech.c $objects $libs
tests="record media speech unpack"
if [ "$system" = Darwin ]; then
    $CC $flags -o "$out/microphone" tests/test_microphone_macos.m "$out/recorder.c.o" "$out/pcm.c.o" "$out/port_posix.c.o" $libs
    tests="$tests microphone"
fi
if [ "$system" = Linux ]; then
    $CC $flags -o "$out/microphone" tests/test_microphone_linux.c $objects $libs
    tests="$tests microphone"
fi
if [ -n "${WHISPER:-}" ]; then
    $CC $flags -I../libwhisper/whisper.cpp/ggml/include -c -o "$out/whisper.c.o" c/whisper.c
    $CC $flags -o "$out/whisper$exe" tests/test_whisper.c "$out/whisper.c.o" "$out/phonon.c.o" $objects "$WHISPER/libwhisper.a" -lstdc++ $libs
    tests="$tests whisper"
fi
compile_only() { echo "compiled, not run ($1): $tests"; exit; }
if [ -n "${COMPILE_ONLY:-}" ]; then compile_only "COMPILE_ONLY"; fi
if [ "$system" = windows ]; then
    case $(uname -s) in
    MINGW*|MSYS*) if [ -n "${RUN+set}" ] && [ -z "$RUN" ]; then compile_only "RUN is empty"; fi ;;
    *)
        if [ -z "${RUN+set}" ] && command -v picosoft >/dev/null; then RUN="picosoft run --lf"; fi
        if [ -z "${RUN:-}" ]; then compile_only "no RUN and no PicoSoft"; fi ;;
    esac
fi
failed=0
for t in $tests; do ${RUN:-} "$out/$t$exe" || { echo "$t: failed with $?" >&2; failed=1; }; done
exit $failed
