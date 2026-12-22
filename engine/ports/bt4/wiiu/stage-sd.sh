#!/usr/bin/env bash
# WiiU-PORT-LAB: lay out an SD card (or Cemu's emulated one) for the Wii U build of the BT4 decomp.
#   ports/bt4/wiiu/stage-sd.sh SDROOT [--copy]
#     SDROOT   the card's root (Cemu: ~/.local/share/Cemu/sdcard; a real card: its mount point)
#     --copy   copy the game data (a real card; ~5.2 GB, FAT32-safe). Without it: symbolic links (Cemu)
#     --pak    as --copy, but the four archives (~116,000 files) as pzs4usN.pak files (wiiu/make-pak.py, read by
#              wiiu/pak_rt.c): about twenty files in all, a copy to the card in minutes instead of hours
# Result:
#   SDROOT/bt4/bt4_wiiu.dat        the table list (wiiu_main.c answers /proc/self/exe with SDROOT/bt4/bt4_wiiu)
#   SDROOT/bt4/gamedata            the installed game data (scripts/bt4-host-build.sh), from the user's own disc
#   SDROOT/bt4/{fonts,tbo,translations,mods,songs,stages,textures,licenses}, a11y_es.txt
#                                  what the PC package (port/build/release, port/tools/package.py) has next to its
#                                  program, found from SDL_GetBasePath (= SDROOT/bt4/): the TrueType fonts (costume
#                                  names, port menus), the port's menu pictures (without them the Tag Team emblem is a
#                                  white square), the extra costumes, the translations. Not its programs or libraries.
#   SDROOT/bt4/saves/              saves; log.txt and hash.txt are written here by the program
#   SDROOT/wiiu/apps/bt4/bt4_wiiu.wuhb  for Aroma and Cemu (a bare .rpx gets no SD card access in Cemu)
set -euo pipefail
SD="${1:?usage: $0 SDROOT [--copy]}"; MODE="${2:-}"
BUILD="${WPL_BT4_BUILD:-$HOME/.cache/wpl/bt4}"
RPX="$BUILD/port/build/wiiu/bt4_wiiu.wuhb"; DAT="$BUILD/port/build/wiiu/bt4_wiiu.dat"; DATA="${WPL_BT4_GAMEDATA:-$BUILD/BT4decomp-runtime/gamedata}"; REL="$BUILD/port/build/release"
RES="fonts tbo translations mods songs stages textures licenses a11y_es.txt"
for f in "$RPX" "$DAT"; do [ -f "$f" ] || { echo "missing $f: run ports/bt4/ppc_headless.py --wiiu all" >&2; exit 2; }; done
[ -d "$REL/fonts" ] || { echo "missing $REL: run scripts/bt4-host-build.sh (it makes the PC package)" >&2; exit 2; }
[ -d "$DATA/disc" ] || { echo "missing $DATA: run scripts/bt4-host-build.sh with your own disc" >&2; exit 2; }
mkdir -p "$SD/bt4/saves" "$SD/wiiu/apps/bt4"
cp "$DAT" "$SD/bt4/bt4_wiiu.dat"
rm -f "$SD/wiiu/apps/bt4/bt4_wiiu.rpx"; cp "$RPX" "$SD/wiiu/apps/bt4/bt4_wiiu.wuhb"
if [ "$MODE" = "--copy" ] || [ "$MODE" = "--pak" ]; then
    rm -f "$SD/bt4/gamedata"
    for r in $RES; do
        [ -e "$REL/$r" ] || continue
        [ -L "$SD/bt4/$r" ] && rm -f "$SD/bt4/$r"
        if [ -d "$REL/$r" ]; then mkdir -p "$SD/bt4/$r"; rsync -rL --inplace --size-only "$REL/$r/" "$SD/bt4/$r/"
        else cp -L "$REL/$r" "$SD/bt4/$r"; fi
    done
    # --inplace: each file written under its own name. rsync's default temporary name (.32767.bin.XXXXXX) is a long
    # FAT name taking several directory entries; pzs4us0 holds ~50,500 files in one folder and FAT32 allows 65,536
    # entries a folder, so the renames failed with "No space left on device" part way through.
    # --size-only: a second run copies only what is missing.
    if [ "$MODE" = "--pak" ]; then
        mkdir -p "$SD/bt4/gamedata"
        rm -rf "$SD/bt4/gamedata"/pzs4us[0-3]  # (loose folders of an earlier --copy: the packs replace them)
        python3 "$(dirname "$0")/make-pak.py" "$DATA" "$SD/bt4/gamedata"
        for d in "$DATA"/* "$DATA"/.[!.]*; do
            [ -e "$d" ] || continue
            case "$(basename "$d")" in pzs4us[0-3]) continue;; esac
            cp -rL "$d" "$SD/bt4/gamedata/"
        done
    elif command -v rsync >/dev/null; then rsync -r --inplace --size-only --info=progress2 "$DATA/" "$SD/bt4/gamedata/"; else cp -r "$DATA/." "$SD/bt4/gamedata/"; fi
    sync
else
    [ -e "$SD/bt4/gamedata" ] && [ ! -L "$SD/bt4/gamedata" ] && { echo "$SD/bt4/gamedata exists and is not a link" >&2; exit 2; }
    ln -sfn "$DATA" "$SD/bt4/gamedata"
    for r in $RES; do
        [ -e "$REL/$r" ] || continue
        [ -e "$SD/bt4/$r" ] && [ ! -L "$SD/bt4/$r" ] && { echo "$SD/bt4/$r exists and is not a link: left as it is" >&2; continue; }
        ln -sfn "$REL/$r" "$SD/bt4/$r"
    done
fi
rm -f "$SD/bt4/log.txt" "$SD/bt4/err.txt" "$SD/bt4/hash.txt"
echo "SD ready: $SD/bt4 ($(du -shL "$SD/bt4/gamedata" | cut -f1) of game data), package at $SD/wiiu/apps/bt4/bt4_wiiu.wuhb"
echo "Cemu: Cemu -g $SD/wiiu/apps/bt4/bt4_wiiu.wuhb; output: $SD/bt4/log.txt, err.txt and $SD/bt4/hash.txt"
