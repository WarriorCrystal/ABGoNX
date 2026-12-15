#!/usr/bin/env bash
# Switch homebrew build: the runtime + platform layer (devkitA64 GCC, libnx, SDL2, mesa) linked with the
# recompiled engine built by `bash build_gen.sh switch`, packed as build/switch/abgo.nro.
# usage: bash build_switch.sh          NRO only; gen/, assets/ and fs/ go next to it on the SD card
#        bash build_switch.sh romfs    NRO with the read-only data inside (build/switch/romfs), see stage_romfs
#        (build_nsp.sh packs the same ELF and RomFS as an installable NSP)
set -euo pipefail
cd "$(dirname "$0")"
DKP=$(cd ../tools/msys64/opt/devkitpro && pwd -W)     # Windows form (D:/...): the tools are native Windows programs
export DEVKITPRO=$DKP
CC=$DKP/devkitA64/bin/aarch64-none-elf-gcc.exe
OBJ=build/switch/obj
HOST=build/switch/host
mkdir -p "$HOST"
rm -f "$HOST"/*.o
ARCH="-march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE"
FLAGS="-g -O2 -ffunction-sections $ARCH -D__SWITCH__ -D_REENTRANT -isystem $DKP/libnx/include \
-I$DKP/portlibs/switch/include -I$DKP/portlibs/switch/include/SDL2 \
-ffp-contract=off -fno-strict-aliasing -fwrapv -Wall -Wno-unused-function -Wno-unused-variable -Irt -Igen -Ihost"
for src in rt/rt.c host/*.c mods/*.c; do
    o=$HOST/$(basename "$src" .c).o
    "$CC" $FLAGS -c "$src" -o "$o" &
done
wait
ls $HOST/*.o | wc -l
"$CC" -specs=$DKP/libnx/switch.specs $ARCH -g -o build/switch/abgo.elf $HOST/*.o $OBJ/*.o \
    -L$DKP/portlibs/switch/lib -L$DKP/libnx/lib -lSDL2 -lEGL -lglapi -ldrm_nouveau -lstdc++ -lnx -lpthread -lm \
    -Wl,-Map,build/switch/abgo.map -Wl,--wrap=SDL_SetWindowSize
# (--wrap: SDL's own resize when the console is docked goes through the port, which refuses it: platform_sdl.c)
# RomFS: gen/ (engine image), assets/ (the APK's, without data.save), fs/ (the downloaded content only: the
# content packs, their indexes and default avatars; never saves or other per-install files). build.ps1 puts the
# APK's assets in ../work/assets and the content in ../work/content.
stage_romfs() {
    local R=build/switch/romfs F=../work/content/data/data/com.rovio.angrybirdsgo/files
    local S=$R/fs/data/data/com.rovio.angrybirdsgo/files
    mkdir -p $R/gen $R/assets $S
    cp -u gen/image.bin gen/imports.txt gen/image_map.txt $R/gen/
    cp -ru ../work/assets/. $R/assets/
    cp -ru $F/data $F/avatarAssets $S/
    cp -u $F/assets.xal_remote $F/cache_assets.xal $S/
    echo "romfs staged: $(du -sh $R | cut -f1)"
}
ROMFS=
if [ "${1:-}" = romfs ]; then stage_romfs; ROMFS=--romfsdir=build/switch/romfs; fi
$DKP/tools/bin/nacptool.exe --create "Angry Birds Go!" "ABGo port" "1.8.7" build/switch/abgo.nacp
ICON=
[ -f switch/icon.jpg ] && ICON=--icon=switch/icon.jpg    # made by build.ps1 from the APK's icon
$DKP/tools/bin/elf2nro.exe build/switch/abgo.elf build/switch/abgo.nro --nacp=build/switch/abgo.nacp $ICON $ROMFS
echo "built build/switch/abgo.nro ($(du -h build/switch/abgo.nro | cut -f1))"
