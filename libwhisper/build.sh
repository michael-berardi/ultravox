#!/bin/sh
# Makes libwhisper.a for Linux or Windows on x86-64: whisper.cpp (the submodule) with the arithmetic three
# times: for any such processor, for those with SSE4.2, and for those with AVX2, FMA and F16C. choose.c takes one when the program runs.
#   libwhisper/build.sh linux out/linux          (in Linux; gcc, g++ and binutils)
#   libwhisper/build.sh windows out/windows      (anywhere with x86_64-w64-mingw32-gcc)
# TOOL_PREFIX=x86_64-linux-gnu- names other tools, JOBS=2 runs fewer than six compilers at a time.
# Link it with -lm and -lpthread, and on Windows with -lstdc++ and -static.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
[ $# = 2 ] || { echo "usage: build.sh linux|windows <folder>" >&2; exit 2; }
case $1 in
linux) tool=${TOOL_PREFIX:-}; CC=${tool}gcc; CXX=${tool}g++; system="-fPIC -pthread" ;;
windows) tool=${TOOL_PREFIX:-x86_64-w64-mingw32-}; CC=${tool}gcc; CXX=${tool}g++; system="-D_WIN32_WINNT=0x0A00" ;;
*) echo "build.sh: unknown system $1" >&2; exit 2 ;;
esac
mkdir -p "$2"; out=$(cd "$2" && pwd)
src=$here/whisper.cpp; ggml=$src/ggml/src
[ -f "$src/src/whisper.cpp" ] || { echo "build.sh: whisper.cpp is missing: git submodule update --init libwhisper/whisper.cpp" >&2; exit 1; }
work=$out/objects; rm -rf "$work" "$out/libwhisper.a"; mkdir -p "$work/shared" "$work/any" "$work/sse42" "$work/avx2"
flags="-O3 -DNDEBUG -D_GNU_SOURCE $system -fvisibility=hidden -w -I$src/include -I$src/ggml/include -I$ggml -I$ggml/ggml-cpu -DGGML_USE_CPU -DGGML_USE_LLAMAFILE -DGGML_USE_CPU_REPACK -ffile-prefix-map=$here=libwhisper"

compile() {                             # <folder> <flags> sources...
    folder=$work/$1; more=$2; shift 2; made=
    for source; do
        case $source in *.c) command="$CC -std=gnu11" ;; *) command="$CXX -std=gnu++17" ;; esac
        $command $flags $more -c -o "$folder/$(echo "${source#"$here"/}" | tr '/' '_').o" "$source" & made="$made $!"
        set -- $made
        if [ $# -ge "${JOBS:-6}" ]; then finish $made; made=; fi
    done
    finish $made
}
finish() { for job; do wait "$job" || exit 1; done; }
cpu="$ggml/ggml-cpu/ggml-cpu.c $ggml/ggml-cpu/ggml-cpu.cpp $ggml/ggml-cpu/repack.cpp $ggml/ggml-cpu/hbm.cpp $ggml/ggml-cpu/quants.c $ggml/ggml-cpu/traits.cpp
$ggml/ggml-cpu/amx/amx.cpp $ggml/ggml-cpu/amx/mmq.cpp $ggml/ggml-cpu/binary-ops.cpp $ggml/ggml-cpu/unary-ops.cpp $ggml/ggml-cpu/vec.cpp $ggml/ggml-cpu/ops.cpp
$ggml/ggml-cpu/llamafile/sgemm.cpp $ggml/ggml-cpu/arch/x86/quants.c $ggml/ggml-cpu/arch/x86/repack.cpp"
compile shared "" "$here/choose.c" "$src/src/whisper.cpp" $ggml/ggml.c $ggml/ggml.cpp $ggml/ggml-alloc.c $ggml/ggml-backend.cpp $ggml/ggml-backend-reg.cpp \
    $ggml/ggml-opt.cpp $ggml/ggml-threading.cpp $ggml/ggml-quants.c $ggml/gguf.cpp
compile any "" $cpu
compile sse42 "-msse4.2 -DGGML_SSE42" $cpu
compile avx2 "-msse4.2 -mavx -mavx2 -mfma -mf16c -mbmi2 -DGGML_SSE42 -DGGML_AVX -DGGML_AVX2 -DGGML_FMA -DGGML_F16C -DGGML_BMI2" $cpu

# Each copy gets names of its own: all it defines, also what the compiler made from C++ headers, so that no processor
# ever runs a function made for a newer one. The linker joins such functions of several files by group (Linux; dissolved
# here) or by the name of their section (Windows; renamed too).
for copy in any sse42 avx2; do
    if [ "$1" = linux ]; then ${tool}ld -r --force-group-allocation -o "$work/$copy.o" "$work/$copy"/*.o; rm "$work/$copy"/*; mv "$work/$copy.o" "$work/$copy/ggml-cpu-$copy.o"; fi
    ${tool}nm --defined-only -g "$work/$copy"/*.o | awk -v p="${copy}_" 'NF == 3 { print $3, p $3 }' | sort -u > "$work/$copy.names"
    for object in "$work/$copy"/*.o; do
        ${tool}objdump -h "$object" | awk -v p="${copy}_" '$2 ~ /^\.[a-z]+\$/ { new = $2; sub(/\$/, "$" p, new); if (!seen[$2]++) print $2, new }' > "$work/sections"
        awk '{ print "--rename-section '\''" $1 "=" $2 "'\''" }' "$work/sections" > "$work/options"
        cat "$work/$copy.names" "$work/sections" > "$work/names"
        ${tool}objcopy --redefine-syms="$work/names" @"$work/options" "$object"
        mv "$object" "$work/$copy/$copy-$(basename "$object")"
    done
done
${tool}ar rcs "$out/libwhisper.a" "$work"/shared/*.o "$work"/any/*.o "$work"/sse42/*.o "$work"/avx2/*.o
# The C++ library goes in too on Linux, so that a program does not need the libstdc++ of the system it runs on.
if [ "$1" = linux ]; then
    ln -s "$($CXX -print-file-name=libstdc++.a)" "$work/cxx.a"           # ar's scripts cannot say "+"
    (cd "$out" && printf 'OPEN libwhisper.a\nADDLIB objects/cxx.a\nSAVE\nEND\n' | ${tool}ar -M)
    ${tool}ar t "$out/libwhisper.a" | grep -q '^ios_init.o' || { echo "build.sh: libstdc++.a is missing" >&2; rm "$out/libwhisper.a"; exit 1; }
fi
rm -rf "$work"
echo "$out/libwhisper.a"
