#!/usr/bin/env python3
"""BT4 route B, step 3c: a headless Linux PowerPC (32-bit big-endian) build of the decomp, through wpl-le.

Mirrors the decomp's port/tools/undefined.py + link.py for powerpc-linux-musl:
  game sources (portsrc.py, eeconst.py, bitfields_le.py copies)  -> clang -emit-llvm -> opt wpl-le,O2 -> llc
  newlib_libm, port/src/*.c, port/src/gs/*.c                     -> the same (everything we compile is LE-memory)
  port/data/*.s (blank tables)   -> `.long sym` kept, listed in wpl_data_fixups (byte-swapped at start-up)
  link: zig cc (lld) static, image base 0x20000000 (clear of the PS2 regions), --wrap=Progress_Main, stubs for
        every symbol still missing (a stub prints its name and exits, as in link.py).
C++ (settings window, ImGui) and anything that does not compile for powerpc is left out: stubs stand in.

  ppc_headless.py [--decomp DIR] [--jobs N] [--window W | --wiiu] [compile|link|all]
Output: <decomp>/port/build/ppc/bt4_ppc (+ .map, stubs.txt, failed.txt)
  --window W  the address window (wpl-le -wpl-window) with a fixed W -> port/build/ppc_w/bt4_ppc
  --wiiu      the Wii U: clang powerpc-unknown-eabi against devkitPPC's newlib and WUT, the window with W set at
              start-up by ports/bt4/wiiu/wiiu_main.c, linked by devkitPPC/WUT -> port/build/wiiu/bt4_wiiu.rpx
              (+ bt4_wiiu.wuhb, the package Cemu and Aroma run with SD card access, and bt4_wiiu.dat: offsets from
              __wpl_dat_base, the RPX's data is placed by the loader; ports/bt4/wiiu/stage-sd.sh lays out the card)
"""
import hashlib
import argparse, concurrent.futures, os, pathlib, re, shutil, subprocess, sys

HERE = pathlib.Path(__file__).resolve().parent
R = pathlib.Path(os.environ.get("WPL_BT4_DEPS", pathlib.Path.home() / ".local/share/wiiu-port-lab/bt4deps")) / "root"
DKP = pathlib.Path(os.environ.get("DEVKITPRO", pathlib.Path.home() / ".local/share/wiiu-port-lab/devkitpro"))
# Wii U: the game addresses the one MEM2 block covers (wiiu_main.c, decomp patch 0005): the heap from 0x3BE000,
# the port's region 0x02000000-0x10000000, the hardware registers 0x10000000 and the GS registers 0x12000000.
WIIU_GAME = (0x00300000, 0x12010000)


# As in the decomp's undefined.py: the expanded TAG TEAM game for every compiled file.
TAG_TEAM_FLAGS = ["-DBT4_TAG_TEAM_EXPANDED", "-DWPL_LOW_REGION"]  # (WPL_LOW_REGION: patches/0003, the port region as on x86-64)
# Everything is built with -msoft-float. On x86 the game, newlib_libm, vu0 and the soft half of port/src call
# softfloat_ps2.c (the PS2's float unit) and the rest (renderer, plat_libm, plat_fastvec, C library) uses IEEE
# hardware. Here the first group's calls and softfloat_ps2's definitions are renamed to ps2__addsf3 ...; the other
# objects keep __addsf3 ..., which compiler-rt provides (IEEE). The list is what softfloat_ps2.c defines.
# WiiU-PORT-LAB: the renderer's busy modules built hard-float on the Wii U. They use IEEE arithmetic on every
# platform (the PC build runs them on the hardware FPU), so nothing about the result changes; built soft-float, each
# of their float operations was a call into wiiu_fpabi.c's bridge, which moves the values between integer and
# floating-point registers through memory (load-hit-stores). No function with a float or double in its signature
# is called across this set's edge, directly or through a pointer (checked on the LLVM IR: tools in docs/PERFORMANCE
# notes); the C library they call is devkitPPC's, hard-float. WPL_RENDER_SOFT=1 builds them soft-float as before.
RENDER_HARD = {"gs_core.c", "gs_draw.c", "gs_vu1.c", "gs_gpu.c", "gs_sony.c", "gs_texpack.c", "menu_text.c"}
LIBM_INNER = [f"__ieee754_{n}f" for n in ("acos", "asin", "atan2", "pow", "rem_pio2", "sqrt")] + \
             [f"__kernel_{n}f" for n in ("cos", "sin", "tan", "rem_pio2")]
PS2_FLOAT = ["__addsf3", "__subsf3", "__mulsf3", "__divsf3", "__negsf2", "__eqsf2", "__nesf2", "__ltsf2", "__lesf2",
             "__gtsf2", "__gesf2", "__unordsf2", "__fixsfsi", "__fixunssfsi", "__floatsisf", "__floatunsisf"]


def zig_lib():
    out = subprocess.run([sys.executable, "-m", "ziglang", "env"], capture_output=True, text=True).stdout
    return re.search(r'\.lib_dir = "(.*)"', out).group(1)


class Build:
    def __init__(self, root, jobs, window=None, wiiu=False):
        self.root, self.jobs, self.window, self.wiiu = root, jobs, window, wiiu
        if wiiu:
            self.window = 0  # (the window, with W set at start-up: see make_dat and data)
        self.out = root / ("port/build/wiiu" if wiiu else "port/build/ppc" if window is None else "port/build/ppc_w")
        self.obj = self.out / "obj"
        self.obj.mkdir(parents=True, exist_ok=True)
        self.bf = root / "port/build/bf_le"
        self.plugin = os.environ.get("WPL_LE_PLUGIN", str(pathlib.Path.home() / ".cache/wpl/le-test/wpl_le.so"))
        zl = zig_lib()
        res = subprocess.run(["clang", "-print-resource-dir"], capture_output=True, text=True).stdout.strip()
        self.tgt = ["-target", "powerpc-unknown-linux-musl", "-mcpu=750", "-msoft-float", "-fsigned-char", "-DXXH_CPU_LITTLE_ENDIAN=1", "-nostdinc", "-isystem", f"{res}/include",
                    "-isystem", f"{zl}/libc/include/powerpc-linux-musl", "-isystem", f"{zl}/libc/include/generic-musl",
                    "-isystem", f"{zl}/libc/include/powerpc-linux-any", "-isystem", f"{zl}/libc/include/any-linux-any",
                    "-idirafter", str(R / "usr/include")]  # SDL3 and other arch-independent headers, last
        if wiiu:  # the same, for Cafe OS: EABI, newlib and WUT headers (soft float: as validated on Linux)
            # -mstackrealign: LLVM assumes a 16-byte aligned stack on 32-bit PowerPC (the Linux ABI) and turns
            # "base + 8" of a 16-byte aligned local into "base | 8". Cafe OS / EABI (and devkitPPC's GCC code in the
            # call chain) keeps only 8, so a Vec4 on the stack had z written over x (Vec4_Sub in the lightning effect:
            # the first difference from x86-64, the rnd divergence). Functions with such locals now realign their frame.
            # (-mstack-alignment=8 is not honoured by the PowerPC back end; checked with llc.)
            self.tgt = ["-target", "powerpc-unknown-eabi", "-mcpu=750", "-mhard-float" if os.environ.get("WPL_HARDFLOAT_TEST") else "-msoft-float", "-mstackrealign", "-fsigned-char", "-DXXH_CPU_LITTLE_ENDIAN=1",
                        "-D__WIIU__", "-D__WUT__", "-DESPRESSO", f"-DWPL_WIIU_GAME_LO={WIIU_GAME[0]:#x}u",
                        f"-DWPL_WIIU_GAME_HI={WIIU_GAME[1]:#x}u", "-nostdinc", "-isystem", f"{res}/include",
                        "-isystem", str(DKP / "wut/include"), "-isystem", str(DKP / "devkitPPC/powerpc-eabi/include"),
                        "-idirafter", str(R / "usr/include")]
        self.failed = []
        # -wpl-window: the program's real signatures (llvm/protos.py) for calls through declarations that disagree.
        # compile() first takes every unit to bitcode (self.bc_only), writes the table, then runs the pass.
        self.bc_only = False
        self.protos = self.out / "protos.txt" if self.window is not None else None

    def run(self, cmd, **kw):
        return subprocess.run(cmd, cwd=self.root, capture_output=True, text=True, **kw)

    def to_obj(self, src_or_i, o, flags, cpp_output=False, le=True):
        bc = o.with_suffix(".bc")
        raw = o.with_suffix(".raw.bc")  # clang's bitcode, before any pass
        r = self.run(["clang"] + self.tgt + flags + ["-O2", "-Xclang", "-disable-llvm-passes", "-emit-llvm", "-c"] +
                     (["-x", "cpp-output"] if cpp_output else []) + [str(src_or_i), "-o", str(raw)])
        if r.returncode or (self.bc_only and le):
            return r
        return self.opt_llc(o, le)

    def opt_llc(self, o, le=True):
        bc, raw = o.with_suffix(".bc"), o.with_suffix(".raw.bc")
        passes = "function(mem2reg),wpl-le,default<O2>" if le else "default<O2>"
        win = ["-wpl-window", "-wpl-abs=D_3BE71C=0x3BE71C"] if le and self.window is not None else []
        if win and self.protos is not None and self.protos.exists():
            win.append(f"-wpl-protos={self.protos}")
        r = self.run(["opt", f"-load-pass-plugin={self.plugin}"] + win + [f"-passes={passes}", str(raw), "-o", str(bc)])
        if r.returncode:
            return r
        # Wii U: WUT's start-up runs constructors with crtbegin's __do_global_ctors_aux, the .ctors scheme (walked
        # from the end; .ctors.<65535 - priority>), as devkitPPC's GCC emits them. llc's default .init_array.<priority>
        # would land in the same list and run in reverse priority order: wiiu_main.c's window set-up (100) last.
        # -mattr=-crbits: no condition-register logic (crand, crnand, crandc ... then mfcr). Cemu 2.6 stopped the
        # game's thread for good in the first function that used it on the GX2 path (gs_draw.c draw_state; found by
        # markers, docs/GX2_SHADERS.md); comparisons are kept in GPRs instead, valid on any PowerPC.
        ctors = ["-use-ctors", "-mattr=-crbits"] if self.wiiu else []
        return self.run(["llc", "-O2", "-mcpu=750", "-filetype=obj", "-relocation-model=static"] + ctors + [str(bc), "-o", str(o)])
        # (-DXXH_CPU_LITTLE_ENDIAN=1 in self.tgt: memory is little-endian for xxhash's purposes, wpl-le; without it
        #  it would swap words the pass already reads in LE order.
        #  -fsigned-char in self.tgt: char is signed on the PS2 and on x86, unsigned by default on PowerPC.
        #  -msoft-float is in self.tgt: one calling convention for the whole program and the C library (musleabi).
        #  Which float arithmetic an object gets is decided by the symbols it calls: see PS2_FLOAT.)

    def ee(self, src, o, flags):
        """compile_ee: preprocess, eeconst.transform (the PS2 compiler's float constants), compile."""
        sys.path.insert(0, str(self.root / "port/tools"))
        import eeconst
        r = self.run(["clang"] + self.tgt + flags + ["-E", str(src)])
        if r.returncode:
            return r
        i = o.with_suffix(".i")
        i.write_text(eeconst.transform(r.stdout))
        c2, skip = [], False  # the same flags without the forced includes (already in the .i)
        for a in flags:
            if skip:
                skip = False
            elif a == "-include":
                skip = True
            else:
                c2.append(a)
        return self.to_obj(i, o, c2, cpp_output=True)

    # --- units ------------------------------------------------------------------------------------------------
    def units(self):
        root = self.root
        sys.path.insert(0, str(root / "port/tools"))
        import portsrc
        game_flags = ["-std=gnu89", "-fno-strict-aliasing", "-ffp-contract=off", "-fcommon", "-w", "-fno-pic",
                      "-fno-builtin", "-Wno-error=return-mismatch", f"-I{self.bf}/include", "-Iinclude", "-Iport/include",
                      "-include", "port_libm.h", "-include", "port_compat.h"]
        # The game sources come from bitfields_le.py's mirror (include/ and src/, prepared and bitfield-rewritten)
        if not (self.bf / "src").is_dir():
            raise SystemExit(f"{self.bf}: run ports/bt4/llvm/bitfields_le.py rewrite {self.bf} first")
        for f in portsrc.sources():
            portsrc.prepare(f)  # (writes port/build/gen; the mirror holds the prepared copy)
            m = self.bf / f.relative_to(root)
            o = self.obj / (f.relative_to(root / "src").as_posix().replace("/", "_")[:-2] + ".o")
            yield ("ee", m, o, game_flags + [f"-I{m.parent}"], True)
        for f in sorted((root / "port/third_party/newlib_libm").glob("*.c")):
            yield ("ee", f, self.obj / ("nl_" + f.stem + ".o"),
                   ["-std=gnu89", "-fno-strict-aliasing", "-ffp-contract=off", "-fno-builtin", "-w", "-Iport/include",
                    f"-I{f.parent}", "-include", "newlib_shim.h"], True)
        for f in [root / "src/port/vu0_a.c", root / "src/port/vu0_b.c"] + sorted((root / "port/src").glob("*.c")):
            if f.name in ("tag_team.c", "tag_team_wire.c"):
                continue
            names = ["-include", "vu0_names.h", "-DREF_VU0_EXTERN_ARITH"] if f.parent.name == "port" and f.parent.parent.name == "src" else []
            soft = [] if f.name in ("plat_libm.c", "plat_fastvec.c") else ["-DSF_FAST_CALLS", "-include", "math.h", "-include", "stdlib.h", "-include", "port_libm.h"]
            flags = ["-std=gnu99", "-fno-pic", "-fno-strict-aliasing", "-ffp-contract=off", "-fno-builtin", "-w",
                     f"-I{self.bf}/include", "-Iinclude", "-Iport/include", "-Iport/src"] + soft + names
            if self.wiiu and f.name == "plat_fastvec.c":
                # The PS2 float unit's quick path (one double add or multiply, then truncation) is meant for the
                # hardware FPU, and its functions take and return only integers. Built soft-float, every double
                # operation was a call into wiiu_fpabi.c: Port_FastAdd + add_core + setFlags were 25 % of the game
                # thread (BT4_PROF). Hard-float here; fp_abi leaves this object's helper calls to the hard-float libgcc.
                # No -mstackrealign either (see self.tgt): nothing here is kept on the stack with more than 8-byte
                # alignment, and the realigning prologue was a good part of each Port_FastAdd call.
                flags = flags + ["-mhard-float", "-mno-stackrealign"]
            yield ("ee" if soft and not names else "cc", f, self.obj / ("pc_" + f.stem + ".o"), flags, bool(soft))
        gen = root / "port/build/gen/gs"
        for f in sorted((root / "port/src/gs").glob("*.c")):
            extra = ["-include", "sys/select.h"] if f.name == "net.c" else []  # (glibc brings fd_set in by itself, musl does not)
            if self.wiiu and f.name == "snd_ma.c":  # (miniaudio: a scheduling call newlib does not declare)
                extra += ["-include", str(HERE / "wiiu/wiiu_ma.h")]
            if self.wiiu and f.name in RENDER_HARD and not os.environ.get("WPL_RENDER_SOFT"):
                extra += ["-mhard-float", "-ffp-contract=off"]  # (no fused multiply-adds: the PC build's results)
            yield ("cc", f, self.obj / ("gs_" + f.stem + ".o"),
                   ["-std=gnu99", "-fno-pic", "-fno-strict-aliasing", "-w", "-Iport/include", f"-I{gen}"] + extra, False)
        if self.wiiu:  # the GX2 back end (WiiU-PORT-LAB): reads the recorded frame, so LE like the GS code above
            f = HERE / "wiiu/gs_gx2.c"
            yield ("cc", f, self.obj / "gs_gx2.o", ([] if os.environ.get("WPL_RENDER_SOFT") else ["-mhard-float", "-ffp-contract=off"]) +
                   ["-std=gnu99", "-fno-pic", "-fno-strict-aliasing", "-Wall", "-Wno-unused-function",
                   "-Iport/include", "-Iport/src/gs", f"-I{gen}", f"-I{HERE / 'wiiu'}"], False)

    def compile(self):
        units = list(self.units())
        if self.protos is not None:
            # 1. every unit to bitcode, 2. the table of real signatures, 3. the pass (below, from the bitcode)
            self.bc_only = True
            with concurrent.futures.ThreadPoolExecutor(self.jobs) as ex:
                list(ex.map(lambda u: self.ee(u[1], u[2], u[3] + TAG_TEAM_FLAGS) if u[0] == "ee"
                            else self.to_obj(u[1], u[2], u[3] + TAG_TEAM_FLAGS), units))
            self.bc_only = False
            raws = [str(u[2].with_suffix(".raw.bc")) for u in units if u[2].with_suffix(".raw.bc").exists()]
            self.protos.unlink(missing_ok=True)
            r = self.run([sys.executable, str(HERE / "llvm/protos.py"), "write", str(self.protos)] + raws)
            print((r.stdout + r.stderr).strip())
            if r.returncode:
                raise SystemExit("protos.py failed")

        def one(u):
            kind, src, o, flags, ps2 = u
            flags = flags + TAG_TEAM_FLAGS
            r = self.ee(src, o, flags) if kind == "ee" else self.to_obj(src, o, flags)
            if r.returncode == 0 and ps2:  # the PS2's float unit for this object (softfloat_ps2.c), as on x86
                # (and the game's own newlib maths by names of their own, LIBM_INNER: devkitPPC's libm calls functions of the
                # same names inside, and got the game's, which take their floats and pointers the PS2's way)
                r = self.run(["llvm-objcopy"] + [f"--redefine-sym={n}=ps2{n}" for n in PS2_FLOAT + LIBM_INNER] + [str(o)])
            elif r.returncode == 0:
                # An IEEE object that defines the compiler's float helpers in C (plat_libm.c: on x86 it is the
                # hardware-float bridge for the software-float code) would call itself once compiled with
                # -msoft-float. Its definitions are renamed out of the way; compiler-rt's are the same IEEE.
                defs = re.findall(r"^\S+ [TW] (__(?:add|sub|mul|div|neg|extend|trunc|fix|float|eq|ne|lt|le|gt|ge|unord)\w*[sd]f\w*)$", self.run(["llvm-nm", "--defined-only", str(o)]).stdout, re.M)
                if defs:
                    r = self.run(["llvm-objcopy"] + [f"--redefine-sym={n}=wpl_hostfp{n}" for n in defs] + [str(o)])
            return src, o, r
        objs = []
        with concurrent.futures.ThreadPoolExecutor(self.jobs) as ex:
            for src, o, r in ex.map(one, units):
                if r.returncode:
                    msg = next((l for l in r.stderr.splitlines() if "error" in l), r.stderr.strip()[:200])
                    p = pathlib.Path(src)  # (a port file, wiiu/gs_gx2.c, is outside the decomp's tree)
                    self.failed.append(f"{p.relative_to(self.root) if p.is_relative_to(self.root) else p}: {msg[:220]}")
                    o.unlink(missing_ok=True)
                else:
                    objs.append(o)
        (self.out / "failed.txt").write_text("\n".join(self.failed) + "\n")
        print(f"compile: {len(objs)} objects, {len(self.failed)} failed (see {self.out / 'failed.txt'})")
        for l in self.failed[:25]:
            print("  FAILED", l)
        # A program with a source left out links (its functions become stubs) and then freezes the console with nothing
        # in its log (2026-12-23, gs_draw.c): no package from it. (plat_crash.c is a PC's, replaced by wiiu_main.c.)
        if self.wiiu and [l for l in self.failed if not l.startswith("port/src/plat_crash.c:")]:
            for old in self.out.glob("bt4_wiiu.wuhb"):
                old.unlink()
            raise SystemExit("sources failed: nothing linked")
        return objs

    # --- data tables ------------------------------------------------------------------------------------------
    def data(self):
        d = self.out / "data"
        d.mkdir(exist_ok=True)
        objs, labels = [], []
        for f in sorted((self.root / "port/data").glob("*.s")):
            lines, n, tagged = [], 0, False
            for l in f.read_text().splitlines():
                if not tagged and re.match(r"^\s*(\.globl|\.space|\.zero|\.long|[A-Za-z_]\w*:)", l):
                    tab = "wpltab_" + re.sub(r"\W", "_", f.stem)  # the table's start, for the .dat list (make_dat.py reads a map)
                    lines += [f"\t.globl {tab}", f"{tab}:"]
                    tagged = True
                m = re.match(r"^(\s*)\.long\s+([A-Za-z_.$][\w.$]*(?:\s*[-+]\s*\w+)?)\s*$", l)
                if m:
                    lab = "wplfx_" + re.sub(r"\W", "_", f.stem) + f"_{n}"
                    n += 1
                    lines += [f"\t.globl {lab}", f"{lab}:", l]
                    labels.append(lab)
                elif re.match(r"^\s*\.(long|short|word|4byte|2byte|quad|int)\s+[-0-9]", l):
                    raise SystemExit(f"{f.name}: numeric data word needs LE conversion: {l.strip()}")
                else:
                    lines.append(l)
            s = d / f.name
            s.write_text("\n".join(lines) + "\n")
            o = d / (f.stem + ".o")
            r = self.run(["clang", "-target", self.tgt[1], "-c", "-x", "assembler", str(s), "-o", str(o)])
            if r.returncode:
                raise SystemExit(f"{f.name}: {r.stderr[:300]}")
            objs.append(o)
        # the table of their addresses and the native start-up code that swaps them (no wpl-le: it IS the fix)
        c = d / "wpl_data_fixups.c"
        c.write_text("/* generated by ports/bt4/ppc_headless.py */\n" +
                     "".join(f"extern char {l}[];\n" for l in labels) +
                     f"static void *const kFix[{max(1, len(labels))}] = {{" + ",".join(labels or ["0"]) + "};\n"
                     + ("extern unsigned wpl_window;\n" if self.window is not None else "") +
                     "__attribute__((constructor(101))) static void wpl_data_fixups(void) {\n"
                     f"    unsigned i; for (i = 0; i < {len(labels)}u; i++) {{ unsigned *p = (unsigned *)kFix[i];"
                     + (" *p = __builtin_bswap32(*p - wpl_window); }\n}\n" if self.window is not None else " *p = __builtin_bswap32(*p); }\n}\n"))
        if self.window is not None and not self.wiiu:  # the window base (wpl_le.cpp -wpl-window): a native variable
            c.write_text(c.read_text() + f"unsigned wpl_window = {self.window:#x}u;\n")
        o = d / "wpl_data_fixups.o"
        r = self.to_obj(c, o, ["-std=gnu99"], le=False)
        if r.returncode:
            raise SystemExit(r.stderr[:500])
        print(f"data: {len(objs)} tables, {len(labels)} symbol words fixed up at start-up")
        return objs + [o]

    # --- the list of the tables' values on the disc (port/tools/make_dat.py, from nm instead of a map) ---------
    def make_dat(self, exe):
        import struct
        nm = self.run(["llvm-nm", str(exe)]).stdout
        syms = {m.group(2): int(m.group(1), 16) for m in re.finditer(r"^([0-9a-f]+) \w (\S+)$", nm, re.M)}
        where, checksum = {}, None
        for l in (self.root / "port/data/index.txt").read_text().splitlines():
            p = l.split()
            if len(p) == 3 and not l.startswith("#"):
                where[p[0]] = (int(p[1]), int(p[2], 16))
            elif len(p) == 2 and p[0] == "checksum":
                checksum = int(p[1], 16)
        records, dropped = [], []
        for name in sorted(where):
            if "wpltab_" + re.sub(r"\W", "_", name) not in syms:  # (--gc-sections, Wii U: no code uses the table)
                dropped.append(name)
                continue
            start = syms["wpltab_" + re.sub(r"\W", "_", name)]
            which, so = where[name]
            off = 0
            for l in (self.root / "port/data" / (name + ".s")).read_text().splitlines():
                p = l.split()
                if not p or p[0].startswith("#"):
                    continue
                if p[0] == ".space":
                    if self.wiiu:  # an offset from __wpl_dat_base (wiiu_main.c wpl_wiiu_dat_target)
                        records.append(((start - syms["__wpl_dat_base"] + off) & 0xFFFFFFFF, which, so + off, int(p[1])))
                    else:
                        records.append(((start - (self.window or 0) + off) & 0xFFFFFFFF, which, so + off, int(p[1])))  # (a game address)
                    off += int(p[1])
                elif p[0] == ".zero":
                    off += int(p[1])
                elif p[0] == ".long":
                    off += 4
        # gPortDataStripped = 1 (LE: game-visible memory is little-endian) in the file image
        image = bytearray(exe.read_bytes())
        flag = syms["gPortDataStripped"]
        ph = self.run(["llvm-readelf", "-lW", str(exe)]).stdout
        foff = None
        for m in re.finditer(r"^\s*LOAD\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+0x[0-9a-f]+\s+0x([0-9a-f]+)", ph, re.M):
            o, va, fs = (int(x, 16) for x in m.groups())
            if va <= flag < va + fs:
                foff = o + flag - va
        if foff is None:
            raise SystemExit("gPortDataStripped: not in a loaded part of the file")
        image[foff:foff + 4] = struct.pack("<I", 1)
        exe.write_bytes(image)
        # The checksum: the installer (port/setup/native.cpp) writes the one of the installed disc's values; the
        # x86 build's list holds the same runs in the same order, so its checksum is taken when they agree.
        inst = self.root / "BT4decomp-runtime/BT4decomp.dat"
        if inst.exists():
            raw = inst.read_bytes()
            n = struct.unpack_from("<I", raw, 4)[0]
            theirs = [struct.unpack_from("<IIII", raw, 16 + 16 * i)[1:] for i in range(n)]
            if theirs == [r[1:] for r in records]:
                checksum = struct.unpack_from("<Q", raw, 8)[0]
            else:
                print("dat: the installed list has other runs; keeping the reference checksum of port/data/index.txt")
        dat = exe.with_suffix(".dat") if self.wiiu else pathlib.Path(str(exe) + ".dat")
        dat.write_bytes(struct.pack("<4sIQ", b"BT3D", len(records), checksum) + b"".join(struct.pack("<IIII", *r) for r in records))
        if dropped:
            print(f"dat: {len(dropped)} tables not in the program (unused, removed by the linker): {' '.join(dropped)}")
        print(f"dat: {len(where) - len(dropped)} tables, {sum(r[3] for r in records)} bytes in {len(records)} runs -> {dat}")

    # --- Wii U: the soft-float objects' calls into the hard-float libgcc / newlib ------------------------------
    def fp_abi(self, objs):
        """wiiu/wiiu_fpabi.c (see its top): every float helper and C library float function the soft-float objects
        call is renamed to its wpl_sf_ bridge, which passes the values the soft-float way. Hard-float objects
        (gx2_rt.o, the bridge itself) keep the library's own."""
        fp = self.out / "wiiu_fpabi.o"
        r = self.run([str(DKP / "devkitPPC/bin/powerpc-eabi-gcc"), "-O2", "-mcpu=750", "-meabi", "-mhard-float",
                      "-ffp-contract=off", "-std=gnu11", "-Wall", "-c", str(HERE / "wiiu/wiiu_fpabi.c"), "-o", str(fp)])
        if r.returncode:
            raise SystemExit(f"wiiu_fpabi.c:\n{r.stderr[:1500]}")
        helper = re.compile(r"__(?:add|sub|mul|div|neg|extend|trunc|fix|float|eq|ne|lt|le|gt|ge|unord)\w*[sd]f\w*$")
        calls = self.run(["llvm-nm", "-u", str(fp)]).stdout.split()
        if any(helper.match(n) for n in calls):  # (one of them would now take its arguments the wrong way)
            raise SystemExit("wiiu_fpabi.o calls a libgcc float helper: " + " ".join(n for n in calls if helper.match(n)))
        names = set(re.findall(r" T wpl_sf_(\w+)$", self.run(["llvm-nm", "--defined-only", str(fp)]).stdout, re.M))
        hard = {"gx2_rt.o", "io_rt.o", "upload_rt.o", "vec_rt.o", "wiiu_fpabi.o", "pc_plat_fastvec.o"}  # (built hard-float: units(), plat_fastvec.c)
        if not os.environ.get("WPL_RENDER_SOFT"):
            hard |= {"gs_" + pathlib.Path(n).stem + ".o" for n in RENDER_HARD} | {"gs_gx2.o"}  # (RENDER_HARD)

        def rename(o):
            if o.name in hard:
                return 0
            used = sorted(names & set(self.run(["llvm-nm", "-u", str(o)]).stdout.split()))
            if used:
                self.run(["llvm-objcopy"] + [f"--redefine-sym={n}=wpl_sf_{n}" for n in used] + [str(o)])
            return len(used)
        with concurrent.futures.ThreadPoolExecutor(self.jobs) as ex:
            counts = list(ex.map(rename, objs))
        print(f"fp abi: {sum(counts)} float calls in {sum(1 for c in counts if c)} objects bridged to the hard-float libraries ({len(names)} functions)")
        return list(objs) + [fp]

    def check_libm(self, objs):
        """No object of the program may define a function devkitPPC's libm calls inside itself: the linker takes the
        program's without a word (story: sinf of the Tag Team radar's cue closed the game on the console)."""
        gcc = str(DKP / "devkitPPC/bin/powerpc-eabi-gcc")
        lib = self.run([gcc, "-mcpu=750", "-meabi", "-mhard-float", "-print-file-name=libm.a"]).stdout.strip()
        syms = self.run([str(DKP / "devkitPPC/bin/powerpc-eabi-nm"), lib]).stdout
        inner = set(re.findall(r"^\s+U (\S+)$", syms, re.M)) & set(re.findall(r"^\S+ [TW] (\S+)$", syms, re.M))
        if not inner:
            raise SystemExit(f"check_libm: nothing read from {lib}")
        ours = self.run(["llvm-nm", "--defined-only"] + [str(o) for o in objs]).stdout
        both = sorted(inner & set(re.findall(r"^\S+ [TW] (\S+)$", ours, re.M)))
        if both:
            raise SystemExit("the program defines functions the console's libm calls inside: " + " ".join(both))

    # --- link -------------------------------------------------------------------------------------------------
    def link(self, objs):
        exe = self.out / ("bt4_wiiu" if self.wiiu else "bt4_ppc")
        stubs_c = self.out / "stubs.c"
        # the lab's platform pieces: the SDL subset (LE code, like its callers) and the C library wrappers (native)
        plat = HERE / "platform"
        gs = ["-Iport/include", "-Iport/src/gs", f"-I{self.root / 'port/build/gen/gs'}"]
        units = [(plat / "sdl_headless.c", True, ["-DWPL_SDL_WIIU"] if self.wiiu else []), (plat / "wpl_libc_le.c", False, []),
                 (plat / "offline.c", True, gs), (plat / "sdl_surface.c", True, [f"-I{self.root / 'port/third_party/stb'}"])]
        if self.wiiu:  # the Wii U's sound device and gamepads in the SDL subset (LE, like it), over io_rt.c
            units.append((HERE / "wiiu/sdl_wiiu.c", True, [f"-I{HERE / 'wiiu'}"]))
        for src, le, inc in units:
            o = self.out / (src.stem + ".o")
            r = self.to_obj(src, o, ["-std=gnu11", "-Wall", "-Wno-unused-function"] + inc, le=le)
            if r.returncode:
                raise SystemExit(f"{src.name}:\n{r.stderr[:1500]}")
            objs = list(objs) + [o]
        if self.wiiu:  # the Wii U start-up (native): memory block and window, SD paths, the game thread
            o = self.out / "wiiu_main.o"
            r = self.to_obj(HERE / "wiiu/wiiu_main.c", o, ["-std=gnu11", "-Wall"], le=False)
            if r.returncode:
                raise SystemExit(f"wiiu_main.c:\n{r.stderr[:1500]}")
            objs = list(objs) + [o]
            # the GX2 layer: native and hard-float like WUT (GX2 takes floats in FP registers), so devkitPPC's GCC
            o = self.out / "gx2_rt.o"
            r = self.run([str(DKP / "devkitPPC/bin/powerpc-eabi-gcc"), "-O2", "-mcpu=750", "-meabi", "-mhard-float",
                          "-std=gnu11", "-Wall", "-D__WIIU__", "-D__WUT__", "-isystem", str(DKP / "wut/include"),
                          "-c", str(HERE / "wiiu/gx2_rt.c"), "-o", str(o)])
            if r.returncode:
                raise SystemExit(f"gx2_rt.c:\n{r.stderr[:1500]}")
            objs = list(objs) + [o]
            # the texture upload copy (gs_core.c's PSMCT32 rows): native, 8-byte FP loads and stores; and the game's
            # vector kernels in paired singles (vec_rt.c)
            for n in ("upload_rt", "vec_rt"):
                o = self.out / f"{n}.o"
                r = self.run([str(DKP / "devkitPPC/bin/powerpc-eabi-gcc"), "-O2", "-mcpu=750", "-meabi", "-mhard-float",
                              "-Wa,-mgekko", "-std=gnu11", "-Wall", "-c", str(HERE / f"wiiu/{n}.c"), "-o", str(o)])
                if r.returncode:
                    raise SystemExit(f"{n}.c:\n{r.stderr[:1500]}")
                objs = list(objs) + [o]
            # sound (AX) and controllers (VPAD, KPAD): native and hard-float too, as WUT
            o = self.out / "io_rt.o"
            r = self.run([str(DKP / "devkitPPC/bin/powerpc-eabi-gcc"), "-O2", "-mcpu=750", "-meabi", "-mhard-float",
                          "-std=gnu11", "-Wall", "-D__WIIU__", "-D__WUT__", "-isystem", str(DKP / "wut/include"),
                          "-c", str(HERE / "wiiu/io_rt.c"), "-o", str(o)])
            if r.returncode:
                raise SystemExit(f"io_rt.c:\n{r.stderr[:1500]}")
            objs = list(objs) + [o]
            # the game's archives read from pack files (wiiu/make-pak.py) through the "fs" device: native, as WUT
            o = self.out / "pak_rt.o"
            r = self.run([str(DKP / "devkitPPC/bin/powerpc-eabi-gcc"), "-O2", "-mcpu=750", "-meabi", "-mhard-float",
                          "-std=gnu11", "-Wall", "-D__WIIU__", "-D__WUT__", "-isystem", str(DKP / "wut/include"),
                          "-c", str(HERE / "wiiu/pak_rt.c"), "-o", str(o)])
            if r.returncode:
                raise SystemExit(f"pak_rt.c:\n{r.stderr[:1500]}")
            objs = list(objs) + [o]
            if not os.environ.get("WPL_HARDFLOAT_TEST"):  # (test only: every object hard-float, IEEE, no bridges)
                objs = self.fp_abi(objs)
        sym = self.out / "defsym.s"  # zig cc has no --defsym: the same absolute symbol from assembly
        # (+ __data_start, which GNU ld defines and lld does not: the start of the writable data, for headless.c's
        #  dump of the game's globals. This object is linked first, so it heads .data.rel.ro, the first of them.)
        sym.write_text("\t.globl D_3BE71C\n\t.set D_3BE71C, 0x3BE71C\n"
                       "\t.section .data.rel.ro,\"aw\",@progbits\n\t.p2align 4\n\t.globl __data_start\n__data_start:\n"
                       + ("\t.section .data,\"aw\",@progbits\n\t.p2align 4\n\t.globl __wpl_dat_base\n__wpl_dat_base:\n" if self.wiiu else ""))
        r = self.run(["clang", "-target", self.tgt[1], "-c", "-x", "assembler", str(sym), "-o", str(sym.with_suffix(".o"))])
        if r.returncode:
            raise SystemExit(r.stderr[:300])
        objs = [sym.with_suffix(".o")] + list(objs)
        elf = exe.with_suffix(".elf") if self.wiiu else exe
        specs = self.out / "wut_wpl.specs"
        if self.wiiu:
            # WUT's start-up runs constructors with crtbegin's __do_global_ctors_aux: from the END of the list back
            # to crtbegin's -1. wut.ld orders the list with SORT_BY_INIT_PRIORITY and puts the plain .ctors after
            # it, so priorities run in reverse and priority-less constructors first: the window set-up (100) and the
            # start-up fixups (101) would run after the game's own constructors. A copy of wut.ld with GNU ld's own
            # .ctors order (plain .ctors, then SORT(.ctors.*) by name = 65535 - priority) fixes it; every object here
            # uses .ctors (llc -use-ctors), none .init_array (checked after the link).
            ld_text = (DKP / "wut/share/wut.ld").read_text()
            old_order = ("      KEEP (*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*)))\n"
                         "      KEEP (*(.init_array EXCLUDE_FILE (*crtbegin.o *crtbegin?.o *crtend.o *crtend?.o ) .ctors))\n")
            if old_order not in ld_text:
                raise SystemExit("wut.ld changed: check its constructor list (ppc_headless.py, Wii U link)")
            (self.out / "wut_wpl.ld").write_text(ld_text.replace(old_order,
                "      KEEP (*(EXCLUDE_FILE (*crtend.o *crtend?.o ) .ctors))\n"))
            specs.write_text((DKP / "wut/share/wut.specs").read_text().replace(
                "%:getenv(DEVKITPRO /wut/share/wut.ld)", str(self.out / "wut_wpl.ld")))
        def ld(extra):
            if self.wiiu:  # devkitPPC + WUT (wut.specs: the linker script, --emit-relocs for elf2rpl)
                cmd = [str(DKP / "devkitPPC/bin/powerpc-eabi-gcc"), f"-specs={specs}", "-mcpu=750",
                       "-meabi", "-mhard-float", "-o", str(elf), "-Wl,--wrap=Progress_Main,--wrap=main,--wrap=readlink,--wrap=pthread_cond_wait,--wrap=pthread_self,--wrap=_sbrk_r,--wrap=getenv,--wrap=setenv,--wrap=unsetenv,--wrap=exit,--wrap=free"
                       ] + [str(o) for o in objs] + extra + [f"-L{DKP / 'wut/lib'}", "-lwut", "-lm"]
                return self.run(cmd, env=dict(os.environ, DEVKITPRO=str(DKP), DEVKITPPC=str(DKP / "devkitPPC")))
            cmd = [sys.executable, "-m", "ziglang", "cc", "-target", "powerpc-linux-musleabi", "-static", "-o", str(exe),
                   "-Wl,--image-base=0x20000000", "-Wl,--wrap=Progress_Main", "-Wl,-z,norelro",  # (norelro: one writable segment, [__data_start, _end) without a hole)
                   ] + [str(o) for o in objs] + extra + ["-lm"]
            return self.run(cmd)
        if self.wiiu:
            self.check_libm(objs)
        r = ld([])
        if self.wiiu:
            # The game's own copies of C library symbols (its data holds the PS2 SDK's newlib `_ctype_` table)
            # collide with devkitPPC's newlib: renamed in the program's objects, which then use their own.
            dup = sorted(set(re.findall(r"lib\w+\.a\([^)]*\)[^\n]*multiple definition of `([^']+)'", r.stderr)))
            if dup:
                for o in objs:
                    self.run(["llvm-objcopy"] + [f"--redefine-sym={n}=wpl_ps2{n}" for n in dup] + [str(o)])
                print(f"link: renamed the program's {', '.join(dup)} (also in the C library)")
                r = ld([])
        need = sorted(set(re.findall(r"undefined symbol: (\S+)", r.stderr)) |
                      set(re.findall(r"undefined reference to `([^']+)'", r.stderr)))  # (lld; GNU ld, LC_ALL=C)
        lines = ['/* generated by ports/bt4/ppc_headless.py: one stub per missing symbol */',
                 'extern int printf(const char *, ...);', 'extern void exit(int);',
                 'static void missing(const char *n) { printf("bt3: not implemented yet: %s\\n", n); exit(3); }']
        # The C++ parts of the decomp's platform layer (settings window, voice, P2P rooms, replay video, HD menu,
        # online services) are not built here. A call into one of them returns 0 and is reported once: those
        # features are absent, not broken. Any other missing symbol stops the program with its name.
        text = "".join(f.read_text(errors="replace") for f in sorted((self.root / "port/src/gs").glob("*.cpp")) +
                       sorted((self.root / "port/src/gs").glob("*.inc")))
        cxx = {n for n in need if re.fullmatch(r"\w+", n) and re.search(r"\b" + n + r"\s*\([^;{]*\)\s*\{", text)}
        lines.append('static void absent(const char *n, int *once) { if (!*once) { *once = 1; printf("bt3: absent in this build (returns 0): %s\\n", n); } }')
        neutral = [n for n in need if n in cxx]
        for n in need:
            if not re.fullmatch(r"\w+", n):
                continue
            if re.fullmatch(r"[gs][A-Z]\w*", n):  # a variable (gPortSpecMenuAsk, ui.cpp): zero, like a feature that is off
                lines.append(f'__attribute__((aligned(16))) char {n}[256];')
            elif n in cxx:
                lines.append(f'long {n}(void) {{ static int once; absent("{n}", &once); return 0; }}')
            else:
                lines.append(f'void {n}(void) {{ missing("{n}"); }}')
        stubs_c.write_text("\n".join(lines) + "\n")
        (self.out / "stubs.txt").write_text("\n".join(need) + "\n")
        so = self.out / "stubs.o"
        rr = self.to_obj(stubs_c, so, ["-std=gnu99", "-w"], le=False)
        if rr.returncode:
            raise SystemExit(rr.stderr[:500])
        r = ld([str(so)])
        (self.out / "link.err").write_text(r.stderr)  # (the whole linker output)
        errs = [l for l in r.stderr.splitlines() if "error" in l or "undefined reference" in l or "multiple definition" in l]
        print(f"link: {len(need)} stubs ({len(neutral)} return 0: C++ features not built); {'OK -> ' + str(elf) if r.returncode == 0 else 'FAILED'}")
        if r.returncode == 0:
            self.make_dat(elf)
            if self.wiiu:  # the RPX (elf2rpl cannot place clang's empty .note.GNU-stack sections)
                rr = self.run(["llvm-objcopy", "--remove-section=.note.GNU-stack", str(elf)])
                rr = rr if rr.returncode else self.run([str(DKP / "tools/bin/elf2rpl"), str(elf), str(exe.with_suffix(".rpx"))])
                print(f"rpx: {'OK -> ' + str(exe.with_suffix('.rpx')) if rr.returncode == 0 else 'FAILED ' + (rr.stdout + rr.stderr)[-500:]}")
                if rr.returncode == 0:  # the window must be set before the fixups, and those before the game's
                    rr = self.run([sys.executable, str(HERE / "wiiu/ctor_order.py"), str(elf), "--check"])
                    print("constructors: " + rr.stdout.strip().splitlines()[-1])
                if rr.returncode == 0:  # the renderer's shaders, compiled by CafeGLSL, go in the package (fs:/vol/content)
                    rr = self.run([sys.executable, str(HERE / "wiiu/shaders_gx2.py"), "--decomp", str(self.root),
                                   "--out", str(self.out / "content/shaders")])
                    print("shaders: " + (rr.stdout + rr.stderr).strip().splitlines()[-1])
                    for g in (self.out / "content/shaders").glob("*.glsl"):
                        g.unlink()
                if rr.returncode == 0:  # the table list goes in the package too (fs:/vol/content/bt4_wiiu.dat): it is this
                    # build's own (offsets into its data), and one left on the SD card by an earlier build filled the
                    # game's tables at the wrong places (the console's gHeapStart[1] = 5: wiiu/pak_rt.c opens this one)
                    shutil.copy2(exe.with_suffix(".dat"), self.out / "content/bt4_wiiu.dat")
                    # the menus' TrueType fonts (task 10.4: free licences, their licence files with them), read from
                    # fs:/vol/content/fonts (wiiu_main.c sets BT3_FONTS)
                    shutil.rmtree(self.out / "content/fonts", ignore_errors=True)
                    shutil.copytree(self.root / "port/third_party/fonts", self.out / "content/fonts")
                    # the modern menus' lettering baked from those fonts (wiiu/menu_modern.inc reads it)
                    rf = self.run([sys.executable, str(HERE / "wiiu/ui/menu_font.py"), str(self.root / "port/third_party/fonts"),
                                   str(self.out / "content/menu_font.bin")])
                    print((rf.stdout + rf.stderr).strip().splitlines()[-1] if (rf.stdout + rf.stderr).strip() else "menu font: ?")
                    # the Wii U's buttons in the place of the PS2's (task 10.3; gs_draw.c reads them)
                    shutil.rmtree(self.out / "content/pad", ignore_errors=True)
                    rf = self.run([sys.executable, str(HERE / "wiiu/ui/pad_icons.py"), str(self.root / "port/third_party/fonts"),
                                   str(self.out / "content/pad")])
                    if rf.returncode:
                        raise SystemExit("pad_icons.py: " + rf.stderr[-500:])
                    print(rf.stdout.strip())
                    # BT4_PACKAGE_ENV="NAME=value;NAME=value": switches carried in the package (wiiu_main.c reads
                    # fs:/vol/content/env.txt after the card's env.txt), for a console reached only over the network
                    pkg_env = [kv for kv in os.environ.get("BT4_PACKAGE_ENV", "").split(";") if "=" in kv]
                    git = lambda *a: self.run(["git", "-C", str(HERE), "-c", "safe.directory=*"] + list(a)).stdout.strip()
                    h = hashlib.sha256()  # (the build's name in its log: the commit, + with changes, the program's own hash)
                    h.update(exe.with_suffix(".rpx").read_bytes())
                    pkg_env.append(f"BT4_BUILD_ID={git('rev-parse', '--short', 'HEAD') or 'nogit'}{'+' if git('status', '--porcelain') else ''}-{h.hexdigest()[:10]}")
                    (self.out / "content/env.txt").write_text("".join(kv.strip() + "\n" for kv in pkg_env))
                if rr.returncode == 0:  # the WUHB: Cemu gives a bare .rpx no SD card permissions, a .wuhb has them
                    art = self.out / "art"  # its icon and splash pictures (wiiu/channel_art.py: drawn, no game art)
                    pics = []
                    if self.run([sys.executable, str(HERE / "wiiu/channel_art.py"), str(art)]).returncode == 0:
                        pics = [f"--icon={art / 'icon.png'}", f"--tv-image={art / 'tv.png'}", f"--drc-image={art / 'drc.png'}"]
                    rr = self.run([str(DKP / "tools/bin/wuhbtool"), str(exe.with_suffix(".rpx")), str(exe.with_suffix(".wuhb")),
                                   f"--content={self.out / 'content'}",
                                   "--name", "BT4 Overdrive", "--short-name", "BT4 Overdrive", "--author", "dotnginx"] + pics)
                    print(f"wuhb: {'OK -> ' + str(exe.with_suffix('.wuhb')) if rr.returncode == 0 else 'FAILED ' + rr.stderr[-300:]}")
                r = rr
        for l in errs[:15]:
            print("  " + l[:200])
        return r.returncode


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--decomp", default=os.environ.get("WPL_BT4_BUILD", str(pathlib.Path.home() / ".cache/wpl/bt4")))
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--window", type=lambda v: int(v, 0), default=None,
                    help="build with the address window (wpl-le -wpl-window), W = this value; output port/build/ppc_w")
    ap.add_argument("--wiiu", action="store_true", help="the Wii U build (RPX), see the top of this file")
    ap.add_argument("step", nargs="?", default="all", choices=("compile", "link", "all"))
    a = ap.parse_args()
    root = pathlib.Path(a.decomp).resolve()
    os.chdir(root)
    b = Build(root, a.jobs, a.window, a.wiiu)
    if a.step in ("compile", "all"):
        objs = b.compile()
    else:
        objs = sorted(b.obj.glob("*.o"))
    if a.step in ("link", "all"):
        return b.link(objs + b.data())
    return 0


if __name__ == "__main__":
    sys.exit(main())
