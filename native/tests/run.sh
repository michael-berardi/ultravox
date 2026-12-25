#!/bin/sh
# Builds and runs the tests of the native layer on macOS, Linux and Windows. No microphone is opened.
# SANITIZE=address,undefined or thread: a checking build. SYSTEM=windows CC=x86_64-w64-mingw32-gcc: build for Windows elsewhere;
# WHISPER=<folder of ../libwhisper/build.sh>: also those of whisper.c. RUN=wine runs the programs, and without RUN they stay in OUT.
set -eu
cd "$(dirname "$0")/.."
system=${SYSTEM:-$(uname -s)}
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
if [ "$system" = windows ] && [ -z "${RUN:-}" ]; then exit; fi
failed=0
for t in $tests; do ${RUN:-} "$out/$t$exe" || failed=1; done
exit $failed
