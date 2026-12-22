#!/usr/bin/env python3
"""WiiU-PORT-LAB: print the order in which WUT's start-up runs an ELF's constructors.

WUT's __init calls crtbegin's __do_global_ctors_aux, which walks the .ctors list from __CTOR_END__ back to
crtbegin's -1. This reads that list from the ELF (the address comes from the walker's own `lis/addi r31`) and prints
the constructors in execution order. The Wii U build needs wpl_wiiu_memory (the window) first, then the start-up
fixups (wpl_data_fixups, wpl_le.fixup_ctor), then the program's own (ppc_headless.py --wiiu, wut_wpl.ld).
  ctor_order.py FILE.elf [--check]
"""
import os, re, struct, subprocess, sys

BIN = os.path.join(os.environ.get("DEVKITPRO", os.path.expanduser("~/.local/share/wiiu-port-lab/devkitpro")), "devkitPPC/bin/")

def order(elf):
    tool = lambda *a: subprocess.run([BIN + a[0]] + list(a[1:]), capture_output=True, text=True, check=True).stdout
    dis = tool("powerpc-eabi-objdump", "-d", "--disassemble=__do_global_ctors_aux", elf)
    hi = int(re.search(r"lis\s+r31,(-?\d+)", dis).group(1))
    lo = int(re.search(r"addi\s+r31,r31,(-?\d+)", dis).group(1))
    end = (((hi & 0xFFFF) << 16) + lo) & 0xFFFFFFFF
    sections = []
    for m in re.finditer(r"\]\s+(\S+)\s+PROGBITS\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)", tool("powerpc-eabi-readelf", "-SW", elf)):
        sections.append((int(m.group(2), 16), int(m.group(3), 16), int(m.group(4), 16)))
    data = open(elf, "rb").read()
    def word(a):
        for addr, off, size in sections:
            if addr <= a < addr + size:
                return struct.unpack(">I", data[off + a - addr: off + a - addr + 4])[0]
        raise SystemExit(f"0x{a:08x}: not in a loaded section")
    syms = {}
    for l in tool("powerpc-eabi-nm", elf).splitlines():
        p = l.split()
        if len(p) == 3 and p[1] in "tTwW":
            syms.setdefault(int(p[0], 16), p[2])
    out, a = [], end - 4
    while (v := word(a)) != 0xFFFFFFFF:
        out.append(syms.get(v, hex(v)))
        a -= 4
    return out

def main():
    names = order(sys.argv[1])
    for i, n in enumerate(names):
        print(i, n)
    if "--check" in sys.argv:
        # (newlib's register_fini, which only registers the destructors with atexit, may come before)
        rest = [n for n in names if n != "register_fini"]
        first_game = next(i for i, n in enumerate(rest) if n not in ("wpl_wiiu_memory", "wpl_data_fixups", "wpl_le.fixup_ctor"))
        fix = [i for i, n in enumerate(rest) if n in ("wpl_data_fixups", "wpl_le.fixup_ctor")]
        ok = rest[0] == "wpl_wiiu_memory" and fix and max(fix) < first_game
        print("order: OK" if ok else "order: WRONG (the window must come first, then the fixups, then the rest)")
        return 0 if ok else 1
    return 0

if __name__ == "__main__":
    sys.exit(main())
