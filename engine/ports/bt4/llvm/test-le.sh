#!/usr/bin/env bash
# WiiU-PORT-LAB: build the wpl-le plugin and check that PPC32 + wpl-le (under qemu-ppc) prints what x86 prints,
# and that PPC32 without the pass does not (the probe really depends on byte order).
# Needs the BT4 user sysroot (scripts/bt4-host-build.sh: clang/opt/llc 22, LLVM headers, qemu-ppc) and ziglang.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
R="${WPL_BT4_DEPS:-$HOME/.local/share/wiiu-port-lab/bt4deps}/root"
export PATH="$R/usr/lib/llvm-22/bin:$R/usr/bin:$HOME/.local/bin:$PATH"
export LD_LIBRARY_PATH="$R/usr/lib/x86_64-linux-gnu:$R/usr/lib/llvm-22/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
OUT="${WPL_LE_OUT:-$HOME/.cache/wpl/le-test}"; mkdir -p "$OUT"; cd "$OUT"
g++ -std=c++17 -O2 -fPIC -shared -fno-rtti -I"$R/usr/lib/llvm-22/include" "$HERE/wpl_le.cpp" -o wpl_le.so
export WPL_LE_PLUGIN="$OUT/wpl_le.so"
"$HERE/ppc-le-cc.sh" --no-le -c "$HERE/../platform/wpl_libc_le.c" -o wpl_libc_le.o  # native C library wrappers
# tests named *window*: built with -wpl-window, W = 0x30000000 (a native variable)
echo 'unsigned wpl_window = 0x30000000u;' > wpl_window.c && "$HERE/ppc-le-cc.sh" --no-le -c wpl_window.c -o wpl_window.o
fail=0
for t in "$HERE"/tests/*.c; do
    n=$(basename "$t" .c)
    two=""; tb=""
    if grep -q WPL_TWO_UNITS "$t"; then  # the file is two units: as it is and, from a copy, with -DWPL_PART_B
        two=1; tb="$OUT/$n.b.c"; cp "$t" "$tb"  # (the copy: each unit has its own source file name, as in a program)
    fi
    case "$n" in
        *window*) if [ -n "$two" ]; then
                      python3 -m ziglang cc -target x86-linux-musl -static -O2 -w -c "$t" -o "$n.a.x86.o"
                      python3 -m ziglang cc -target x86-linux-musl -static -O2 -w -DWPL_PART_B -c "$tb" -o "$n.b.x86.o"
                      python3 -m ziglang cc -target x86-linux-musl -static "$n.a.x86.o" "$n.b.x86.o" -o "$n.x86"
                  else
                      python3 -m ziglang cc -target x86-linux-musl -static -O2 -w "$t" -o "$n.x86"  # (32-bit pointers, as the PPC build)
                  fi ;;
        *) gcc -O2 -w "$t" -o "$n.x86" -lm -lpthread ;;
    esac
    ./"$n.x86" w data_"$n".bin >/dev/null 2>&1 || true
    ./"$n.x86" data_"$n".bin > "$n.x86.out"
    for m in le no-le; do
        flag=""; [ $m = no-le ] && flag=--no-le
        libc=""; [ $m = le ] && libc=wpl_libc_le.o
        case "$n" in *window*) [ $m = le ] && { flag=--window; libc="wpl_libc_le.o wpl_window.o"; } ;; esac
        if [ -n "$two" ]; then
            objs="$n.$m.a.o $n.$m.b.o"
            if [ "$flag" = --window ]; then  # the real signatures, from the units' bitcode before the pass
                "$HERE/ppc-le-cc.sh" --raw -c "$t" -o "$n.pa.o" 2>/dev/null
                "$HERE/ppc-le-cc.sh" --raw -DWPL_PART_B -c "$tb" -o "$n.pb.o" 2>/dev/null
                python3 "$HERE/protos.py" write "$n.protos" "$n.pa.bc" "$n.pb.bc" >/dev/null
            fi
            opt_flags=""; [ "$flag" = --window ] && opt_flags="-wpl-protos=$OUT/$n.protos"
            WPL_OPT_FLAGS="$opt_flags" "$HERE/ppc-le-cc.sh" $flag -c "$t" -o "$n.$m.a.o" 2>/dev/null
            WPL_OPT_FLAGS="$opt_flags" "$HERE/ppc-le-cc.sh" $flag -DWPL_PART_B -c "$tb" -o "$n.$m.b.o" 2>/dev/null
        else
            objs="$n.$m.o"
            "$HERE/ppc-le-cc.sh" $flag -c "$t" -o "$n.$m.o" 2>/dev/null
        fi
        python3 -m ziglang cc -target powerpc-linux-musleabihf -static $objs $libc -o "$n.$m.ppc"
        qemu-ppc ./"$n.$m.ppc" data_"$n".bin > "$n.$m.out"
    done
    if cmp -s "$n.x86.out" "$n.le.out" && ! cmp -s "$n.x86.out" "$n.no-le.out"; then
        echo "PASS $n"
    else
        echo "FAIL $n"; diff "$n.x86.out" "$n.le.out" | head -20; fail=1
    fi
done
exit $fail
