#!/bin/sh
# Builds the release ZIPs (Apache-2.0):
#   release/make-release.sh VERSION WUHB RESOURCES OUT
#     WUHB       the engine's package (engine/: ppc_headless.py --wiiu all -> bt4_wiiu.wuhb)
#     RESOURCES  the decomp's release folder (port/build/release: fonts, port menu pictures, translations, mods)
#     OUT        where BT4-Overdrive-VERSION-{windows,linux}.zip are written
# Each ZIP: the installer, LEEME.txt and files/ (copied by the installer over the SD card's root):
#   files/wiiu/apps/bt4/bt4_wiiu.wuhb, files/bt4/{fonts,tbo/ui,tbo/bundled-mods,translations,mods,songs,stages,
#   textures/README.txt,licenses,a11y_es.txt}
# Left out on purpose: anything made from the game's disc (texture packs) and assets whose origin is not clearly
# free to share (extra costumes, emote and voice audio).
set -eu
V=${1:?version}; WUHB=${2:?wuhb}; RES=${3:?resources}; OUT=${4:?out}
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(dirname "$HERE")
"$ROOT/installer/build.sh"; "$ROOT/installer/build.sh" windows
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
F="$T/files"; mkdir -p "$F/wiiu/apps/bt4" "$F/bt4/tbo" "$F/bt4/textures" "$F/bt4/saves"
cp "$WUHB" "$F/wiiu/apps/bt4/bt4_wiiu.wuhb"
for d in fonts translations mods songs stages licenses; do cp -r "$RES/$d" "$F/bt4/$d"; done
cp -r "$RES/tbo/ui" "$RES/tbo/bundled-mods" "$F/bt4/tbo/"
cp "$RES/textures/README.txt" "$F/bt4/textures/"; cp "$RES/a11y_es.txt" "$F/bt4/"
cp "$ROOT/LICENSE" "$F/bt4/licenses/bt4-overdrive-installer-apache-2.0.txt"
cp "$ROOT/engine/LICENSE" "$F/bt4/licenses/bt4-overdrive-engine-agpl-3.0.txt"
printf 'BT4 Overdrive %s - creado por dotnginx\nCodigo fuente: https://github.com/Dotngnix/BT4-Overdrive\n' "$V" > "$F/bt4/BT4_OVERDRIVE.txt"
mkdir -p "$OUT"
for os in windows linux; do
    D="$T/BT4-Overdrive-$V-$os"; mkdir -p "$D"
    if [ $os = windows ]; then cp "$ROOT/installer/build/bt4ov-installer.exe" "$D/"; sed 's/$/\r/' "$HERE/LEEME.txt" > "$D/LEEME.txt"
    else cp "$ROOT/installer/build/bt4ov-installer" "$D/"; cp "$HERE/LEEME.txt" "$D/"; fi
    cp -r "$F" "$D/files"
    (cd "$T" && rm -f "$OUT/BT4-Overdrive-$V-$os.zip" && zip -qr -9 "$OUT/BT4-Overdrive-$V-$os.zip" "BT4-Overdrive-$V-$os")
    echo "$OUT/BT4-Overdrive-$V-$os.zip"
done
