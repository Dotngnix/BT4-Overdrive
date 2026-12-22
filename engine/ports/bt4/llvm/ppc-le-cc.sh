#!/usr/bin/env bash
# WiiU-PORT-LAB: compile C for 32-bit big-endian PowerPC Linux (musl) through the wpl-le pass.
#   ppc-le-cc.sh [--no-le | --window | --raw] -c file.c -o file.o [cflags...]   (--window: wpl-le with -wpl-window;
#   --raw: only clang's bitcode, file.bc, before any pass: what protos.py reads)
# WPL_OPT_FLAGS: extra opt options (e.g. -wpl-protos=FILE).
# Needs: clang/opt/llc 22 on PATH, WPL_LE_PLUGIN=path/to/wpl_le.so, python ziglang (musl headers).
set -euo pipefail
LE=1; WIN=(); RAW=0; [ "${1:-}" = "--no-le" ] && { LE=0; shift; }; [ "${1:-}" = "--window" ] && { WIN=(-wpl-window); shift; }
[ "${1:-}" = "--raw" ] && { RAW=1; shift; }
ZIG_LIB=$(python3 -m ziglang env | sed -n 's/.*\.lib_dir = "\(.*\)",/\1/p')
RES=$(clang -print-resource-dir)
args=(); out=""; src=""
while [ $# -gt 0 ]; do
    case "$1" in
        -o) out="$2"; shift 2 ;;
        -c) shift ;;
        *.c) src="$1"; shift ;;
        *) args+=("$1"); shift ;;
    esac
done
TGT=(-target powerpc-unknown-linux-musl -mcpu=750 -nostdinc -isystem "$RES/include"
     -isystem "$ZIG_LIB/libc/include/powerpc-linux-musl" -isystem "$ZIG_LIB/libc/include/generic-musl"
     -isystem "$ZIG_LIB/libc/include/powerpc-linux-any" -isystem "$ZIG_LIB/libc/include/any-linux-any")
bc="${out%.o}.bc"
clang "${TGT[@]}" "${args[@]}" -O2 -Xclang -disable-llvm-passes -emit-llvm -c "$src" -o "$bc"
[ $RAW = 1 ] && exit 0
if [ $LE = 1 ]; then
    opt -load-pass-plugin="$WPL_LE_PLUGIN" "${WIN[@]}" ${WPL_OPT_FLAGS:-} -passes='function(mem2reg),wpl-le,default<O2>' "$bc" -o "$bc"
else
    opt -passes='default<O2>' "$bc" -o "$bc"
fi
llc -O2 -mcpu=750 -filetype=obj -relocation-model=static "$bc" -o "$out"
