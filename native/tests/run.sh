#!/bin/sh
# Builds and runs the tests of the native layer. No microphone is opened. SANITIZE=address,undefined or thread for a checking build.
set -eu
cd "$(dirname "$0")/.."
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
flags="-mmacosx-version-min=14.0 -fobjc-arc -O2 -g -Wall -Wextra -Werror -Iinclude -Ivendor/libogg/include -Ivendor/libvorbis/include -Ivendor/libvorbis/lib -Ivendor/nestegg/include"
frameworks="-framework AudioToolbox -framework CoreAudio -framework CoreFoundation -framework Foundation"
if [ -n "${SANITIZE:-}" ]; then flags="$flags -fsanitize=$SANITIZE"; fi
# libvorbis 1.3.7 shifts a set bit into the sign bit; harmless with clang, and the file stays as released
if [ "${SANITIZE:-}" = address,undefined ]; then flags="$flags -fno-sanitize=shift"; fi
all="c/pcm.c c/decode.c c/ogg.c c/mkv.c c/vorbis.c c/mel.c c/recorder.c c/coreaudio.m"
clang $flags -c -o "$out/clack.o" c/clack.c
clang $flags -o "$out/record" tests/test_record.c "$out/clack.o" $all c/phonon.c c/unpack.c $frameworks
clang $flags -o "$out/coreaudio" tests/test_coreaudio.m c/recorder.c c/pcm.c $frameworks
clang $flags -o "$out/media" tests/test_media.c $all c/phonon.c $frameworks
clang $flags -o "$out/unpack" tests/test_unpack.c c/unpack.c c/pcm.c $frameworks
clang $flags -o "$out/speech" tests/test_speech.c $all $frameworks
failed=0
for t in record coreaudio media speech unpack; do "$out/$t" || failed=1; done
exit $failed
