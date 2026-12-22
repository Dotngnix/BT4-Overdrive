#!/usr/bin/env python3
"""WiiU-PORT-LAB: the game's four archives as a few pack files, for a quick copy to the SD card. GPL-3.0.

  ports/bt4/wiiu/make-pak.py GAMEDATA OUTDIR [--check]

GAMEDATA is the data installed from YOUR disc (scripts/bt4-host-build.sh: ~/.cache/wpl/bt4/BT4decomp-runtime/gamedata),
whose pzs4us0..3 folders hold ~116,000 numbered files. Each folder becomes OUTDIR/pzs4usN.pak (and .pak.1, .pak.2 ...
when it passes VOLUME bytes), which the Wii U build reads in their place (wiiu/pak_rt.c). The rest of GAMEDATA (disc,
game-text, ...) is not touched: copy it as it is. --check reads every file back from the packs and compares it.

The packs hold your game data: for your own console only. Never share them or put them in the repository.
Format: see wiiu/pak_rt.c.
"""
import os
import re
import struct
import sys
from pathlib import Path

VOLUME = 1_900_000_000  # under 2 GB: the Wii U's off_t is 32-bit
ALIGN = 64


def files_of(folder):
    found = {}
    for name in os.listdir(folder):
        m = re.fullmatch(r"(\d+)\.bin", name)
        if m and (folder / name).is_file():
            found[int(m.group(1))] = folder / name
    return found


def pack(folder, out):
    found = files_of(folder)
    count = max(found) + 1 if found else 0
    head = 16 + 12 * count
    # lay the files out: volume, offset (each at an ALIGN boundary), size
    table, vol, pos, sizes = [], 0, (head + ALIGN - 1) // ALIGN * ALIGN, {}
    for i in range(count):
        if i not in found:
            table.append((0, 0, 0xFFFFFFFF))
            continue
        size = found[i].stat().st_size
        if pos + size > VOLUME and pos > ALIGN:
            vol, pos = vol + 1, 0
        table.append((vol, pos, size))
        sizes[i] = size
        pos = (pos + size + ALIGN - 1) // ALIGN * ALIGN
    vols = vol + 1
    names = [out] + [out.with_name(out.name + f".{k}") for k in range(1, vols)]
    streams = [open(n, "wb") for n in names]
    try:
        streams[0].write(b"WPLPAK1\0" + struct.pack(">II", count, vols))
        streams[0].write(b"".join(struct.pack(">III", *t) for t in table))
        for i in range(count):
            v, off, size = table[i]
            if size == 0xFFFFFFFF:
                continue
            s = streams[v]
            if s.tell() < off:
                s.write(b"\0" * (off - s.tell()))
            with open(found[i], "rb") as f:
                data = f.read()
            if len(data) != size:
                raise SystemExit(f"{found[i]} changed while being packed")
            s.write(data)
    finally:
        for s in streams:
            s.close()
    return count, len(found), vols, names


def check(folder, out):
    found = files_of(folder)
    with open(out, "rb") as f:
        magic, count, vols = f.read(8), *struct.unpack(">II", f.read(8))
        table = [struct.unpack(">III", f.read(12)) for _ in range(count)]
    streams = [open(out, "rb")] + [open(out.with_name(out.name + f".{k}"), "rb") for k in range(1, vols)]
    bad = 0
    for i, (v, off, size) in enumerate(table):
        if size == 0xFFFFFFFF:
            bad += i in found
            continue
        streams[v].seek(off)
        bad += streams[v].read(size) != found[i].read_bytes()
    for s in streams:
        s.close()
    return bad + (magic != b"WPLPAK1\0") + sum(1 for i in found if i >= count)


def main(argv):
    args = [a for a in argv if not a.startswith("--")]
    if len(args) != 2:
        print(__doc__)
        return 2
    data, outdir = Path(args[0]).expanduser(), Path(args[1]).expanduser()
    outdir.mkdir(parents=True, exist_ok=True)
    for part in range(4):
        folder = data / f"pzs4us{part}"
        if not folder.is_dir():
            print(f"pzs4us{part}: no folder in {data}")
            continue
        out = outdir / f"pzs4us{part}.pak"
        count, n, vols, names = pack(folder, out)
        total = sum(x.stat().st_size for x in names)
        print(f"pzs4us{part}: {n} files -> {', '.join(x.name for x in names)} ({total / 2**30:.2f} GB)")
        if "--check" in argv:
            bad = check(folder, out)
            print(f"pzs4us{part}: check {'OK' if bad == 0 else f'{bad} files DIFFER'}")
            if bad:
                return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
