#!/usr/bin/env bash
# Switch NSP: packs the ELF from build_switch.sh with its RomFS (engine image, the APK's assets, seeded content)
# into an installable title, build/switch/abgo.nsp (program ID 0100ab6000000000).
# usage: bash build_nsp.sh [path/to/prod.keys]
#   The keys are your console's own (dumped with Lockpick_RCM); hacBrewPack needs them to sign and encrypt
#   the NCAs. They are read in place: only a filtered temporary copy is made, deleted when the script ends.
# Needs: bash build_switch.sh romfs (or plain build_switch.sh: the RomFS is staged here too).
# Installed titles keep their writable data in sdmc:/switch/abgo (saves, settings, run.log), like the NRO.
set -euo pipefail
cd "$(dirname "$0")"
DKP=$(cd ../tools/msys64/opt/devkitpro && pwd -W)     # Windows form (D:/...): the tools are native Windows programs
HBP=$(cd ../tools && pwd -W)/hacbrewpack.exe       # absolute: it runs from the work folder below
KEYS=${1:?usage: bash build_nsp.sh path/to/prod.keys}
TID=0100ab6000000000
B=build/switch
W=$B/nsp_work

[ -f "$B/abgo.elf" ] || { echo "no $B/abgo.elf: run build_switch.sh first"; exit 1; }
[ -f "$KEYS" ] || { echo "no keys at $KEYS"; exit 1; }
if [ ! -f "$B/romfs/gen/image.bin" ] || [ gen/image.bin -nt "$B/romfs/gen/image.bin" ]; then
    echo "staging the RomFS"
    R=$B/romfs F=../work/content/data/data/com.rovio.angrybirdsgo/files S=$B/romfs/fs/data/data/com.rovio.angrybirdsgo/files
    mkdir -p $R/gen $R/assets $S
    cp -u gen/image.bin gen/imports.txt gen/image_map.txt $R/gen/
    cp -ru ../work/assets/. $R/assets/
    cp -ru $F/data $F/avatarAssets $S/
    cp -u $F/assets.xal_remote $F/cache_assets.xal $S/
fi

rm -rf "$W"
mkdir -p "$W/exefs" "$W/control" "$W/nsp"
trap 'rm -rf "$W"' EXIT                         # the filtered key copy below never outlives the build
# hacBrewPack (2019) refuses keysets with newer entries of other lengths: keep the 16- and 32-byte keys only
tr -d '\r' < "$KEYS" | awk -F' *= *' 'length($2) == 32 || length($2) == 64' > "$W/keys.dat"
"$DKP/tools/bin/elf2nso.exe" "$B/abgo.elf" "$W/exefs/main" >/dev/null
"$DKP/tools/bin/npdmtool.exe" switch/abgo.npdm.json "$W/exefs/main.npdm" 2>&1 | grep -v 'field not present' || true
"$DKP/tools/bin/nacptool.exe" --create "Angry Birds Go!" "ABGo port" "1.8.7" "$W/control/control.nacp" --titleid=$TID
cp switch/icon.jpg "$W/control/icon_AmericanEnglish.dat"

# hacBrewPack writes its temp/NCA folders in the cwd: run it inside the work folder
( cd "$W" && "$HBP" -k keys.dat --titleid $TID --exefsdir exefs --romfsdir ../romfs --controldir control \
    --nologo --nspdir nsp --keygeneration 1 ) | grep -vE '^(Validating|Copying|Created)' || true
NSP=$(ls "$W"/nsp/*.nsp 2>/dev/null | head -1)
[ -n "$NSP" ] || { echo "hacBrewPack made no NSP"; exit 1; }
mv "$NSP" "$B/abgo.nsp"
echo "built $B/abgo.nsp ($(du -h "$B/abgo.nsp" | cut -f1))"
