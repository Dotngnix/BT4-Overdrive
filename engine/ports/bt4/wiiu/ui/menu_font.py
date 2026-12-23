#!/usr/bin/env python3
"""WiiU-PORT-LAB: the modern menus' lettering, baked for the Wii U's renderer (menu_modern.inc). GPL-3.0.

  menu_font.py FONTS_DIR OUT_FILE

Renders the glyphs the menus use (ASCII and Latin-1: the game's Spanish and English) of three free fonts shipped with
the port (FONTS_DIR = the decomp's port/third_party/fonts: Anton, Fira Sans Condensed Bold, DejaVu Sans Condensed;
SIL OFL / Bitstream Vera licences, their licence files go in the package with them) into one alpha atlas, so the
console draws text as textured quads without a TrueType rasteriser. Nothing of the game is in it.

OUT_FILE layout, every number little-endian:
  "WPLF" u16 version(1) u16 faces u16 atlasW u16 atlasH
  per face: u16 pixelSize u16 ascent u16 lineHeight u16 glyphs, then per glyph:
            u16 code u16 x u16 y u16 w u16 h s16 xoff s16 yoff u16 advance*4
  atlasW * atlasH bytes of coverage (0..255), rows top to bottom
"""
import struct
import sys

from PIL import Image, ImageDraw, ImageFont

FACES = [  # (file, pixel size): 0 titles, 1 list entries, 2 body text
    ("anton/Anton-Regular.ttf", 64),
    ("fira/FiraSansCondensed-Bold.ttf", 48),
    ("dejavu/DejaVuSansCondensed.ttf", 32),
]
CODES = list(range(32, 127)) + list(range(0xA0, 0x100))
ATLAS_W = 1024
PAD = 2


def main():
    fonts_dir, out = sys.argv[1], sys.argv[2]
    faces = []
    for path, size in FACES:
        font = ImageFont.truetype(f"{fonts_dir}/{path}", size)
        ascent, descent = font.getmetrics()
        glyphs = []
        for c in CODES:
            ch = chr(c)
            l, t, r, b = font.getbbox(ch)
            w, h = max(0, r - l), max(0, b - t)
            im = None
            if w and h:
                im = Image.new("L", (w, h), 0)
                ImageDraw.Draw(im).text((-l, -t), ch, font=font, fill=255)
            glyphs.append([c, im, l, t, font.getlength(ch)])
        faces.append((size, ascent, ascent + descent, glyphs))
    # shelf packing, tallest first
    allg = sorted((g for f in faces for g in f[3] if g[1] is not None), key=lambda g: -g[1].size[1])
    x = y = shelf = 0
    for g in allg:
        w, h = g[1].size
        if x + w + PAD > ATLAS_W:
            x, y, shelf = 0, y + shelf + PAD, 0
        g.append((x, y))
        x += w + PAD
        shelf = max(shelf, h)
    atlas_h = (y + shelf + PAD + 7) // 8 * 8
    atlas = Image.new("L", (ATLAS_W, atlas_h), 0)
    for g in allg:
        atlas.paste(g[1], g[5])
    data = bytearray(b"WPLF" + struct.pack("<HHHH", 1, len(faces), ATLAS_W, atlas_h))
    for size, ascent, line, glyphs in faces:
        data += struct.pack("<HHHH", size, ascent, line, len(glyphs))
        for g in glyphs:
            c, im, l, t, adv = g[:5]
            px, py = g[5] if im is not None else (0, 0)
            w, h = im.size if im is not None else (0, 0)
            data += struct.pack("<HHHHHhhH", c, px, py, w, h, l, t, int(round(adv * 4)))
    data += atlas.tobytes()
    with open(out, "wb") as f:
        f.write(data)
    print(f"menu font: {len(faces)} faces, atlas {ATLAS_W} x {atlas_h}, {len(data)} bytes -> {out}")


if __name__ == "__main__":
    main()
