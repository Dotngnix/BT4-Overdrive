#!/bin/sh
# Builds the installer.  Apache-2.0.
#   installer/build.sh          -> build/bt4ov-installer       (Linux, needs g++ or clang++)
#   installer/build.sh windows  -> build/bt4ov-installer.exe   (from Linux: needs zig, "pip install ziglang";
#                                                                on Windows with MSYS2: g++)
set -eu
cd "$(dirname "$0")"
mkdir -p build
if [ "${1:-linux}" = windows ]; then
    if command -v x86_64-w64-mingw32-g++ >/dev/null; then CXX="x86_64-w64-mingw32-g++"
    elif command -v zig >/dev/null; then CXX="zig c++ -target x86_64-windows-gnu"
    else CXX="python3 -m ziglang c++ -target x86_64-windows-gnu"; fi
    $CXX -std=c++17 -O2 -static -s -o build/bt4ov-installer.exe bt4ov_install.cpp -lcomdlg32 -lshell32 -lole32 -luser32
    test -f build/bt4ov-installer.exe && echo "built build/bt4ov-installer.exe"
else
    # fully static (musl) when zig is there: runs on any 64-bit Linux, whatever its C library
    if command -v zig >/dev/null; then CXX="zig c++ -target x86_64-linux-musl"
    elif python3 -m ziglang version >/dev/null 2>&1; then CXX="python3 -m ziglang c++ -target x86_64-linux-musl"
    else CXX="${CXX:-g++} -static-libstdc++ -static-libgcc"; fi
    $CXX -std=c++17 -O2 -Wall -Wextra -static -s -o build/bt4ov-installer bt4ov_install.cpp
    echo "built build/bt4ov-installer"
fi
