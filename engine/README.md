# BT4 Overdrive engine (Wii U) — source

AGPL-3.0 (see [LICENSE](LICENSE)). This is the complete source of the Wii U program shipped as
`bt4_wiiu.wuhb` in the releases: the changes to the Budokai Tenkaichi 4 decompilation and the
Wii U platform layer. It contains no game data.

## Layout

| Path | What |
|---|---|
| `scripts/fetch-bt4-decomp.sh` | Clones [DBZ-BT4-Tag-Team-Decomp](https://github.com/NauTaro/DBZ-BT4-Tag-Team-Decomp) at the pinned commit `61bd7b3` |
| `scripts/bt4-host-build.sh` | Toolchain (clang-22, SDL3 in a user sysroot), decomp checkout with the patches applied, x86-64 build and data install from your own ISO |
| `ports/bt4/patches/NNNN-*.patch` | The changes to the decompilation, applied in order (`sync-decomp.sh`) |
| `ports/bt4/llvm/` | The `wpl-le` LLVM pass: the game's memory stays little-endian on the big-endian PowerPC; bitfield mirror; call ABI |
| `ports/bt4/wiiu/` | Wii U platform layer: GX2 renderer (`gs_gx2.c`, `gx2_rt.c`), start-up, cores and watchdog (`wiiu_main.c`), AX sound and pads (`sdl_wiiu.c`), DMA copies (`upload_rt.c`), SD packs (`pak_rt.c`, `make-pak.py`), channel art, shaders |
| `ports/bt4/ppc_headless.py` | The build: `--wiiu all` makes `bt4_wiiu.rpx`, `.wuhb` and `.dat` |

## Building (Linux x86-64)

Requirements: git, Python 3 (with Pillow), zig (`pip install ziglang`), devkitPro with devkitPPC
and WUT (`DEVKITPRO`, default `~/.local/share/wiiu-port-lab/devkitpro`), CafeGLSL
(`~/.local/share/wiiu-port-lab/cafeglsl`), and your own disc image.

```bash
scripts/bt4-host-build.sh /path/to/your/SLUS_219.78.iso   # toolchain, decomp + patches, x86-64 build
cd ports/bt4
source ~/.local/share/wiiu-port-lab/bt4deps/env.sh
BT4_PACKAGE_ENV="BT4_PROF=0;BT4_FPS=0" python3 ppc_headless.py --wiiu all
# -> ~/.cache/wpl/bt4/port/build/wiiu/bt4_wiiu.wuhb
```

After changing a file under the decomp's `src/`, regenerate the bitfield mirror before the Wii U
build:
`cd ~/.cache/wpl/bt4 && python3 <engine>/ports/bt4/llvm/bitfields_le.py rewrite port/build/bf_le`.

More notes on the port's pieces: [ports/bt4/README.md](ports/bt4/README.md).

The release's `.wuhb` was built from this source with the package environment
`BT4_PROF=0;BT4_FPS=0`.
