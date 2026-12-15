#!/usr/bin/env bash
# Compile the recompiled engine (gen/funcs_*.c) in parallel into build/<target>/obj/.
# usage: bash build_gen.sh [target] [opt]   target: win64 (default) | switch   opt: -O1 (default; switch: -O2)
set -euo pipefail
cd "$(dirname "$0")"
TARGET=${1:-win64}
OPT=${2:--O1}
[ "$TARGET" = switch ] && OPT=${2:--O2}          # the console needs the speed: -O2, and no bring-up checks (below)
CC=../tools/llvm-mingw/bin/clang.exe
OUT=build/$TARGET/obj
TARGET_FLAGS=
if [ "$TARGET" = switch ]; then    # AArch64 objects linked by devkitA64 (build_switch.sh); newlib headers
    DKP=../tools/msys64/opt/devkitpro
    TARGET_FLAGS="--target=aarch64-none-elf -march=armv8-a+crc+crypto -mtune=cortex-a57 -fPIE -ffunction-sections \
-nostdinc -isystem $DKP/devkitA64/aarch64-none-elf/include -isystem $($CC -print-resource-dir)/include"
fi
mkdir -p "$OUT"
# RT_CHECK_SP: verify stack balance after every call (bring-up); set GEN_CHECKS= to drop it
GEN_CHECKS=${GEN_CHECKS--DRT_CHECK_SP}
[ "$TARGET" = switch ] && GEN_CHECKS=${GEN_CHECKS_SWITCH-}   # GEN_CHECKS_SWITCH=-DRT_CHECK_SP to debug there
FLAGS="$TARGET_FLAGS $OPT $GEN_CHECKS -ffp-contract=off -fno-math-errno -fno-strict-aliasing -fwrapv -w -Irt -Igen"   # no-math-errno: sqrt is one instruction (ARM vsqrt sets no errno)
JOBS=$(nproc 2>/dev/null || echo 8)

compile() {   # src obj
    if [ ! -f "$2" ] || [ "$1" -nt "$2" ] || [ rt/rt.h -nt "$2" ] || [ rt/neon.h -nt "$2" ] || [ rt/vfp.h -nt "$2" ]; then
        "$CC" $FLAGS -c "$1" -o "$2" 2> "$2.log" || { echo "FAILED $1"; head -20 "$2.log"; return 1; }
    fi
}
export -f compile; export CC FLAGS

start=$(date +%s)
ls gen/funcs_*.c gen/functab.c | xargs -P "$JOBS" -I{} bash -c 'compile {} '"$OUT"'/$(basename {} .c).o'
echo "compiled in $(( $(date +%s) - start ))s"
