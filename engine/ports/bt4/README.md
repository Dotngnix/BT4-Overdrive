# BT4 route B: the decomp on big-endian PowerPC

Lab tooling to build the decomp of DBZ BT4 (SLUS-21978, B14 Rev2) for 32-bit big-endian PowerPC. Decision and plan:
`docs/bt4-decomp-strategy.md`. The decomp is an independent checkout (AGPL-3.0, partly MIT), and nothing from it is
copied here. No disc data is committed either.

## Pieces

| Path | What |
|---|---|
| `patches/000*.patch` | Lab patches applied to the decomp checkout (`scripts/bt4-host-build.sh` applies them) |
| `llvm/wpl_le.cpp` | LLVM 22 pass `wpl-le`: byte-reversed loads/stores, so memory stays little-endian; LE initializers, atomics, libc renames |
| `llvm/protos.py` | the program's functions for `-wpl-protos` (game-address call ABI with `-wpl-window`); `check` lists declarations that disagree with their definition |
| `llvm/bitfields_le.py` | libclang: `scan`, `rewrite OUT` (a mirror of include/ and src/ with bitfield units reversed), `verify OUT` |
| `llvm/test-le.sh` | x86 and PPC (qemu) must print the same: `tests/le_probe.c`, `le_bitfield.c`, `le_libc.c` |
| `platform/wpl_libc_le.c` | native wrappers for C library calls that move non-byte data through memory |
| `platform/sdl_headless.c` | the SDL3 subset the platform layer needs, on libc (built with wpl-le) |
| `platform/offline.c` | the online-service API answered as "no service" |
| `ppc_headless.py` | the headless build for `powerpc-linux-musleabi` -> `<decomp>/port/build/ppc/bt4_ppc` (+ `.dat`) |
| `ppc-debug.sh` | runs it under qemu-ppc's gdb stub and prints where it stops |
| `compare_heaps.py` | compares two `BT3_AT` heap dumps |
| `ppc_headless.py --wiiu` | the Wii U build: clang `powerpc-unknown-eabi` + wpl-le, linked with devkitPPC/WUT -> `port/build/wiiu/bt4_wiiu.{rpx,wuhb,dat}` (headless: no video yet, docs/BLACK_SCREEN_DIAGNOSIS.md) |
| `wiiu/wiiu_main.c` | the Wii U start-up (native): MEM2 block for the PS2 addresses and the window, `__eabi`, game thread, SD paths, watchdog, 64-bit atomics |
| `wiiu/stage-sd.sh` | lays out an SD card (Cemu's or a real one) for `bt4_wiiu.wuhb` |
| `wiiu/ctor_order.py` | prints/checks the order WUT runs the constructors in (run after every Wii U link) |
| `wiiu/wiiu_ma.h` | miniaudio without devices, threads or runtime linking on the Wii U |
| `wiiu/shaders_gx2.py` | the renderer's GLSL -> Wii U `.gsh` with CafeGLSL (`scripts/get-cafeglsl.sh`), offline |
| `wiiu/gx2bench/` | runs the compiled shaders on the GPU and checks the pixels (`build.sh`, `run-cemu.sh`; docs/GX2_SHADERS.md) |
| `wiiu/wiiu-cc.sh`, `wiiu/poc.sh` | the toolchain proof (clang objects in a WUT RPX) |

## Commands

```sh
scripts/bt4-host-build.sh /path/to/your/BT4.iso          # step 1: sysroot, decomp checkout + patches, x86-64 build, install
ports/bt4/llvm/test-le.sh                                 # pass tests (builds the plugin into ~/.cache/wpl/le-test)
. ~/.local/share/wiiu-port-lab/bt4deps/env.sh; cd ~/.cache/wpl/bt4
python3 <lab>/ports/bt4/llvm/bitfields_le.py rewrite port/build/bf_le
python3 <lab>/ports/bt4/llvm/bitfields_le.py verify port/build/bf_le
python3 <lab>/ports/bt4/ppc_headless.py all
python3 <lab>/ports/bt4/ppc_headless.py --window 0x60000000 all     # address window build -> port/build/ppc_w/bt4_ppc
# the demo fight, logged per vblank, on both builds
RT=BT4decomp-runtime
BT3_HASH=ppc.txt BT3_DEMO=1 BT3_SETTINGS= BT3_GS=none BT3_NOSOUND=1 BT3_DATA=$RT/gamedata qemu-ppc port/build/ppc/bt4_ppc
BT3_HASH=x86.txt BT3_DEMO=1 BT3_SETTINGS= BT3_GS=none BT3_NOSOUND=1 BT3_DATA=$RT/gamedata port/build/bt3_64
diff <(cut -d' ' -f1,3- x86.txt) <(cut -d' ' -f1,3- ppc.txt)    # column 2 (whole-state hash) depends on the program layout
```

Wii U (devkitPro in `~/.local/share/wiiu-port-lab/devkitpro`):

```sh
python3 <lab>/ports/bt4/ppc_headless.py --wiiu all          # -> port/build/wiiu/bt4_wiiu.wuhb
<lab>/ports/bt4/wiiu/stage-sd.sh ~/.local/share/Cemu/sdcard  # game data linked, the .wuhb in wiiu/apps/bt4
Cemu -g ~/.local/share/Cemu/sdcard/wiiu/apps/bt4/bt4_wiiu.wuhb   # output: sdcard/bt4/hash.txt, log.txt, err.txt
```

`BT3_SAVES` should point to a scratch folder for test runs.
