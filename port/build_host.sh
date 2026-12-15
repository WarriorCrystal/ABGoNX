#!/usr/bin/env bash
# Compile the runtime + platform layer and link with the recompiled engine (run build_gen.sh first).
# usage: bash build_host.sh [target]
set -euo pipefail
cd "$(dirname "$0")"
TARGET=${1:-win64}
CC=../tools/llvm-mingw/bin/clang.exe
OBJ=build/$TARGET/obj
HOST=build/$TARGET/host
mkdir -p "$HOST"
rm -f "$HOST"/*.o "$HOST"/icon.res      # every source is rebuilt below; this drops objects of removed files
SDL=../tools/SDL2-2.32.10/x86_64-w64-mingw32
ANGLE=../tools/msys64/ucrt64           # ANGLE (GLES2 on Direct3D) and its runtime DLLs, from MSYS2
FLAGS="-I$SDL/include/SDL2 -I$ANGLE/include -O2 -g -ffp-contract=off -fno-strict-aliasing -fwrapv -Wall -Wno-unused-function -Irt -Igen -Ihost"
for src in rt/rt.c host/*.c mods/*.c; do
    o=$HOST/$(basename "$src" .c).o
    "$CC" $FLAGS -c "$src" -o "$o"
done
# the exe's icon: pc/abgo.ico, made from the APK's launcher icon by build.ps1 (scripts/make_icons.py); SDL shows it on the window
../tools/llvm-mingw/bin/llvm-windres.exe --target=x86_64-w64-mingw32 -I pc pc/abgo.rc -O coff -o $HOST/icon.res
"$CC" -o build/$TARGET/abgo.exe $HOST/*.o $HOST/icon.res $OBJ/*.o $SDL/lib/libSDL2.dll.a -static -lpthread
cp -u $SDL/bin/SDL2.dll $ANGLE/bin/libEGL.dll $ANGLE/bin/libGLESv2.dll $ANGLE/bin/libgcc_s_seh-1.dll \
      $ANGLE/bin/libstdc++-6.dll $ANGLE/bin/libwinpthread-1.dll $ANGLE/bin/zlib1.dll build/$TARGET/
echo "built build/$TARGET/abgo.exe ($(du -h build/$TARGET/abgo.exe | cut -f1))"
