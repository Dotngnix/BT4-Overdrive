#!/usr/bin/env bash
# BT4 route B, step 1: build the BT4 decomp natively on Linux x86-64 without sudo and install the user's ISO.
#   scripts/bt4-host-build.sh /path/to/SLUS_219.78.iso
#   scripts/bt4-host-build.sh --deps-only        (sysroot, env.sh and the decomp checkout; no ISO needed)
# Toolchain: Ubuntu clang-22 + SDL3 + libcurl + opus unpacked from .debs into a user sysroot
# ($WPL_BT4_DEPS, default ~/.local/share/wiiu-port-lab/bt4deps). The decomp (independent checkout, see
# scripts/fetch-bt4-decomp.sh) is cloned to $WPL_BT4_BUILD (default ~/.cache/wpl/bt4, ext4) and patched with
# ports/bt4/patches/*.patch. The ISO is only read; its sha256 is checked before and after.
set -euo pipefail
ISO="${1:?usage: $0 /path/to/BT4.iso | --deps-only}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REFS="${WPL_REFS:-$ROOT/../refs}"
DEPS="${WPL_BT4_DEPS:-$HOME/.local/share/wiiu-port-lab/bt4deps}"
BUILD="${WPL_BT4_BUILD:-$HOME/.cache/wpl/bt4}"
R="$DEPS/root"

# 1. user sysroot (runtime libs the dev packages point to are included; see AGENTS.md §4.2)
PKGS="clang-22 libclang-common-22-dev libclang-cpp22 libclang1-22 libllvm22 llvm-22 llvm-22-dev llvm-22-linker-tools
python3-clang-22 libsdl3-dev libsdl3-0 libcurl4-openssl-dev libcurl4t64 libopus-dev libopus0 glslang-tools libz3-4
libgc1 libobjc4 libobjc-15-dev libstdc++-15-dev libxss1 libpulse0 libdecor-0-0 libasound2t64 libasyncns0 libsndfile1
libmp3lame0 libogg0 libvorbisenc2 libflac14 libvorbis0a libmpg123-0t64 pkgconf pkgconf-bin libpkgconf7 zlib1g-dev
qemu-user gdb-multiarch lld-22 libipt2 libsource-highlight4t64 libbabeltrace1 libdebuginfod1t64 libboost-regex1.88.0"
mkdir -p "$DEPS/debs" "$R"
if [ ! -x "$R/usr/lib/llvm-22/bin/clang" ]; then
    (cd "$DEPS/debs" && for p in $PKGS; do
        apt-get download "$p" >/dev/null 2>&1 ||
            apt-get download "$p=$(apt-cache madison "$p" | awk '{print $3}' | tail -1)" >/dev/null 2>&1 ||
            echo "warning: could not download $p" >&2
    done)
    for f in "$DEPS"/debs/*.deb; do dpkg-deb -x "$f" "$R"; done
    ln -sf pkgconf "$R/usr/bin/pkg-config"
    ln -sf libclang-22.so.1 "$R/usr/lib/x86_64-linux-gnu/libclang-22.so" # (the name python3-clang-22 looks for)
    sed -i 's/^Requires.private:.*/Requires.private:/' "$R/usr/lib/x86_64-linux-gnu/pkgconfig/sdl3.pc"
fi
# the decomp's link.py parses linker messages in English (a localized ld gives "0 stubs; link FAILED")
export LC_ALL=C
export PATH="$R/usr/lib/llvm-22/bin:$R/usr/bin:$PATH"
export LD_LIBRARY_PATH="$R/usr/lib/x86_64-linux-gnu:$R/usr/lib/x86_64-linux-gnu/pulseaudio:$R/usr/lib/llvm-22/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export CPATH="$R/usr/include:$R/usr/include/x86_64-linux-gnu"
export LIBRARY_PATH="$R/usr/lib/x86_64-linux-gnu"
export PYTHONPATH="$R/usr/lib/python3/dist-packages"
export BT3_LIBCLANG="$R/usr/lib/x86_64-linux-gnu/libclang-22.so.1"
export PKG_CONFIG_SYSROOT_DIR="$R"
export PKG_CONFIG_PATH="$R/usr/lib/x86_64-linux-gnu/pkgconfig:$R/usr/share/pkgconfig"
export PKG_CONFIG_LIBDIR="$PKG_CONFIG_PATH"
# the same environment for later shells (ppc-debug.sh, test-le.sh, ppc_headless.py)
export -p | grep -E ' (LC_ALL|PATH|LD_LIBRARY_PATH|CPATH|LIBRARY_PATH|PYTHONPATH|BT3_LIBCLANG|PKG_CONFIG_[A-Z_]+)=' > "$DEPS/env.sh"
python3 -m ziglang version >/dev/null 2>&1 || { python3 -m pip install --user --break-system-packages ziglang ||
    uv pip install --python python3 --target "$(python3 -m site --user-site)" ziglang; }

# 2. decomp checkout on ext4 + lab patches
"$ROOT/scripts/fetch-bt4-decomp.sh"
if [ ! -d "$BUILD/.git" ]; then
    git clone -q "$REFS/DBZ-BT4-Tag-Team-Decomp" "$BUILD"
fi
for p in "$ROOT"/ports/bt4/patches/*.patch; do
    git -C "$BUILD" apply --check "$p" 2>/dev/null && git -C "$BUILD" apply "$p" && echo "applied $(basename "$p")"
done
[ "$ISO" = "--deps-only" ] && { echo "deps ready: . $DEPS/env.sh"; exit 0; }

# 3. build + install (WPL_DEV_PACKAGE: no release library bundle / RTC notices)
before=$(sha256sum "$ISO" | cut -d' ' -f1)
(cd "$BUILD" && WPL_DEV_PACKAGE=1 python3 install.py --iso "$ISO")
after=$(sha256sum "$ISO" | cut -d' ' -f1)
[ "$before" = "$after" ] && echo "ISO unchanged ($after)" || { echo "ISO CHANGED" >&2; exit 9; }
echo "Run: cd $BUILD/BT4decomp-runtime && LD_LIBRARY_PATH=$LD_LIBRARY_PATH ./BT4decomp"
