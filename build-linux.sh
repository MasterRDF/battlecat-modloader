#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")"

CXX="${CXX:-x86_64-w64-mingw32-g++}"
CC="${CC:-x86_64-w64-mingw32-gcc}"
CLANG="${CLANG:-clang}"
OUT="${1:-build/version.dll}"
mkdir -p "$(dirname "$OUT")"

CXXFLAGS=(-std=c++20 -O2 -Wall -Wextra -DNDEBUG -D_WINDOWS -D_USRDLL -Isrc -Ilib/miniz -Ilib/minhook/include)
CFLAGS=(-O2 -Wall -Wextra -DNDEBUG -Ilib/miniz -Ilib/minhook/include -Ilib/minhook/src)
SOURCES=(
  src/dllmain.cpp
  src/crc/bootstrap.cpp
  src/crc/memory.cpp
  src/crc/repatch.cpp
  src/crc/structural_finder.cpp
  src/crc/table.cpp
  src/hook/hook.cpp
  src/hook/protected.cpp
  src/hook/vmp.cpp
  src/log/logger.cpp
  src/mod/mod_files.cpp
  src/mod/mod_download.cpp
  src/mod/progress_window.cpp
  src/mod/mods_window.cpp
  src/mod/file_trace.cpp
  src/diag/crash_trace.cpp
)

OBJECTS=()
for source in "${SOURCES[@]}"; do
  object="build/obj/${source//\//_}.o"
  mkdir -p "$(dirname "$object")"
  "$CXX" "${CXXFLAGS[@]}" -c "$source" -o "$object"
  OBJECTS+=("$object")
done

# GCC does not support __try/__except; Clang emits Windows SEH for this small C wrapper.
"$CLANG" --target=x86_64-w64-windows-gnu -fms-extensions -O2 -Isrc -c src/diag/guarded_call.c -o build/obj/guarded_call.o
OBJECTS+=(build/obj/guarded_call.o)

CSOURCES=(
  lib/miniz/miniz.c lib/miniz/miniz_zip.c lib/miniz/miniz_tinfl.c lib/miniz/miniz_tdef.c
  lib/minhook/src/buffer.c lib/minhook/src/hook.c lib/minhook/src/trampoline.c lib/minhook/src/hde/hde64.c
)
for source in "${CSOURCES[@]}"; do
  object="build/obj/${source//\//_}.o"
  "$CC" "${CFLAGS[@]}" -c "$source" -o "$object"
  OBJECTS+=("$object")
done

"$CXX" -shared -static -o "$OUT" "${OBJECTS[@]}" modloader.def \
  -Wl,--output-def,"${OUT%.dll}.def" -Wl,--enable-stdcall-fixup \
  -lwinhttp -lbcrypt -lgdi32 -ldwmapi -lshell32 -luser32 -ladvapi32

echo "Built $OUT"
