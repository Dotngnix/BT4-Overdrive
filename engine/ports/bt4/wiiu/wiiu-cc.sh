#!/usr/bin/env bash
# WiiU-PORT-LAB: compile C for the Wii U (Espresso, 32-bit big-endian PowerPC, EABI) with clang, against
# devkitPPC's newlib and WUT headers, optionally through the wpl-le pass with the address window.
#   wiiu-cc.sh [--game PROTOS | --raw | --native] -c file.c -o file.o [cflags...]
#     --game PROTOS  wpl-le -wpl-window -wpl-protos=PROTOS (the game's code: LE memory, game addresses)
#     --raw          clang's bitcode only (file.bc), for protos.py
#     --native       no pass (platform code that talks to Cafe OS)
# Float: -msoft-float, as the validated Linux build (the game's float operations run on softfloat_ps2); devkitPPC's
# libgcc provides the soft-float helpers. Needs WPL_LE_PLUGIN, clang/opt/llc 22 and DEVKITPRO (default: the copy
# in ~/.local/share/wiiu-port-lab/devkitpro, see scripts/wiiu-toolchain.sh).
set -euo pipefail
MODE=native; PROTOS=""
case "${1:-}" in
    --game) MODE=game; PROTOS="$2"; shift 2 ;;
    --raw) MODE=raw; shift ;;
    --native) MODE=native; shift ;;
esac
DKP="${DEVKITPRO:-$HOME/.local/share/wiiu-port-lab/devkitpro}"
RES=$(clang -print-resource-dir)
args=(); out=""; src=""
while [ $# -gt 0 ]; do
    case "$1" in
        -o) out="$2"; shift 2 ;;
        -c) shift ;;
        *.c|*.i) src="$1"; shift ;;
        *) args+=("$1"); shift ;;
    esac
done
TGT=(-target powerpc-unknown-eabi -mcpu=750 -msoft-float -fno-pic -ffunction-sections -fdata-sections
     -D__WIIU__ -D__WUT__ -DESPRESSO -nostdinc -isystem "$RES/include"
     -isystem "$DKP/wut/include" -isystem "$DKP/devkitPPC/powerpc-eabi/include")
bc="${out%.o}.bc"
clang "${TGT[@]}" "${args[@]}" -O2 -Xclang -disable-llvm-passes -emit-llvm -c "$src" -o "$bc"
case $MODE in
    raw) exit 0 ;;
    game) opt -load-pass-plugin="$WPL_LE_PLUGIN" -wpl-window -wpl-protos="$PROTOS" \
              -passes='function(mem2reg),wpl-le,default<O2>' "$bc" -o "$bc" ;;
    native) opt -passes='default<O2>' "$bc" -o "$bc" ;;
esac
# -use-ctors: WUT's start-up walks .ctors (crtbegin's __do_global_ctors_aux, from the end), as GCC emits them;
# .init_array.<priority> entries would run in reverse priority order.
llc -O2 -mcpu=750 -filetype=obj -relocation-model=static -use-ctors -function-sections -data-sections "$bc" -o "$out"
# elf2rpl cannot place clang's (empty) .note.GNU-stack section: "Failed to calculate offset for section"
llvm-objcopy --remove-section=.note.GNU-stack "$out"
