#!/usr/bin/env python3
"""WiiU-PORT-LAB: the "modern menus" texture pack for BT4, made from the player's own game. GPL-3.0.

  modern_menus.py DUMP_DIR OUT_DIR

DUMP_DIR: the textures the game decoded (in it or in its folders, one per screen), as BT3_TEX_DUMP writes them (patch 0016: each file named
tex_NNNNN_fFFFFFF_WxH_<pack name>.rgba, GS RGBA, alpha 0x80 = opaque). OUT_DIR: a texture-pack folder
(port/src/gs/gs_texpack.c), e.g. port/build/release/textures/modern_menus. For each texture this file has a recipe
for (RECIPES, by what the art is, matched by its pack name), a PNG twice its size with the new look is written.

Nothing of the game is in this file: the pack is made on the player's machine from their own disc, and it is not
to be shared. The look (docs/UI_DESIGN_SYSTEM.md): the orange PS2 panels become dark glass (deep navy, a soft
vertical gradient), their red rules and corner knots gold; the warm arrows white with a cyan edge; the game's gold
clouds, lettering and art are kept as they are.
"""
import colorsys
import math
import os
import re
import sys

from PIL import Image

NAVY_TOP = (34, 52, 92)     # the panel's top edge
NAVY_BOTTOM = (10, 16, 36)  # its bottom
GOLD = (242, 196, 92)
CYAN = (110, 220, 255)


def hsv(c):
    return colorsys.rgb_to_hsv(c[0] / 255.0, c[1] / 255.0, c[2] / 255.0)


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t + 0.5) for i in range(3))


def panel(im):
    """orange halftone panel -> dark navy glass; red rules / knots -> gold"""
    w, h = im.size
    px = im.load()
    for y in range(h):
        base = lerp(NAVY_TOP, NAVY_BOTTOM, y / max(1, h - 1))
        for x in range(w):
            r, g, b, a = px[x, y]
            if a == 0:
                continue
            hh, s, v = hsv((r, g, b))
            deg = hh * 360
            if s > 0.45 and (deg < 14 or deg > 340):          # the red rules and knots
                px[x, y] = lerp((0, 0, 0), GOLD, min(1.0, v * 1.15)) + (a,)
            elif s > 0.25 and 14 <= deg <= 55:                # the orange field and its lighter dots
                lift = max(0.0, min(1.0, (v - 0.75) * 2.5))   # the dots: a little lighter, toward cyan
                c = lerp(base, lerp(base, CYAN, 0.35), lift)
                px[x, y] = c + (a,)
            else:                                             # white / grey detail: cooler
                px[x, y] = lerp((r, g, b), (r * 0.85, g * 0.92, b), 0.5) + (a,)
    return im


def band(im, mix=0.30, own=False):
    """a screen's coloured band (the description under the menu) -> dark glass keeping a tint of its colour;
    what stands out of the field (lighter lines, the corner knots, another hue) -> gold.
    own: a player's piece (player.. below): more of its colour, and its lines in a light shade of it, not gold"""
    w, h = im.size
    px = im.load()
    hues, vals, grey = [], [], []
    for y in range(0, h, 2):
        for x in range(0, w, 2):
            r, g, b, a = px[x, y]
            if a > 32:
                hh, s, v = hsv((r, g, b))
                grey.append(v)
                if s > (0.12 if own else 0.2):
                    hues.append(hh)
                    vals.append(v)
    if not grey:
        return im
    if not own and len(hues) * 4 < len(grey):  # a grey band (Options): plain navy, its lighter lines gold
        fh, vals, tint = 0.0, grey, NAVY_TOP
    else:
        if own:  # (a circular mean: red lies on both ends of the hue circle, its median came out purple)
            sx = sum(math.cos(hh * 2 * math.pi) for hh in hues)
            sy = sum(math.sin(hh * 2 * math.pi) for hh in hues)
            fh = (math.atan2(sy, sx) / (2 * math.pi)) % 1.0
        else:
            hues.sort()
            fh = hues[len(hues) // 2]
        tint = tuple(int(c * 255) for c in colorsys.hsv_to_rgb(fh, 0.8, 0.75 if own else 0.55))
    vals.sort()
    fv = vals[len(vals) // 2]
    for y in range(h):
        base = lerp(lerp(NAVY_TOP, tint, mix), lerp(NAVY_BOTTOM, tint, mix * 0.6), y / max(1, h - 1))
        for x in range(w):
            r, g, b, a = px[x, y]
            if a == 0:
                continue
            hh, s, v = hsv((r, g, b))
            dh = min(abs(hh - fh), 1 - abs(hh - fh)) * 360
            if v > fv + 0.22 or (s > 0.3 and dh > 25 and tint is not NAVY_TOP):        # lines, knots, ornaments
                line = tuple(int(c * 255) for c in colorsys.hsv_to_rgb(fh, 0.45, 1.0)) if own else GOLD
                px[x, y] = lerp((0, 0, 0), line, min(1.0, 0.35 + v * 0.8)) + (a,)
            else:                                             # the field and its halftone
                lift = max(0.0, min(1.0, (v - fv) * 4.0 + 0.5))
                px[x, y] = lerp(base, lerp(base, CYAN, 0.25), lift * 0.6) + (a,)
    return im


def player(im):
    """a piece in a player's colour (character select: player 2's row, the name bars) -> dark glass that keeps
    the player's colour, its lines a light shade of it"""
    return band(im, mix=0.7, own=True)


def pill(im):
    """an option's bar when not chosen (silver or white) -> dark glass with a light edge; its coloured orb -> cyan.
    The chosen one (gold) keeps its look: gold is the selection's colour."""
    w, h = im.size
    px = im.load()
    # the bar's inside: the colour at its middle (the bars are drawn from the left edge, the middle of their art)
    xs = [x for x in range(w) if px[x, h // 2][3] > 64]
    if not xs:
        return im
    cr, cg, cb, _ = px[(xs[0] + xs[-1]) // 2, h // 2]
    vi = hsv((cr, cg, cb))[2]
    rows = [y for y in range(h) if px[(xs[0] + xs[-1]) // 2, y][3] > 64] or [0, h - 1]
    y0, y1 = rows[0], rows[-1]
    for y in range(h):
        t = min(1.0, max(0.0, (y - y0) / max(1, y1 - y0)))
        inside = lerp((40, 62, 108), NAVY_BOTTOM, t)
        for x in range(w):
            r, g, b, a = px[x, y]
            if a == 0:
                continue
            hh, s, v = hsv((r, g, b))
            if s > 0.35:                                       # the orb
                px[x, y] = lerp((0, 0, 0), CYAN, min(1.0, v * 1.2)) + (a,)
            elif abs(v - vi) < 0.16:                          # the inside
                px[x, y] = inside + (a,)
            else:                                             # the rim and its shading
                px[x, y] = lerp((20, 30, 50), (225, 240, 255), v) + (a,)
    return im


def metal(im):
    """the fight HUD's grey metal (the gauge frame, the timer's plates) -> navy glass; its light bevels -> gold.
    The dark wells the bars and faces sit in stay dark (deep navy), so the game's bar colours read as before."""
    px = im.load()
    w, h = im.size
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            if a == 0:
                continue
            hh, s, v = hsv((r, g, b))
            if s > 0.35:                                      # anything coloured: kept
                continue
            if v < 0.16:                                      # the wells
                px[x, y] = lerp((4, 8, 20), (12, 20, 44), v / 0.16) + (a,)
            elif v < 0.5:                                     # the body
                px[x, y] = lerp((16, 28, 60), (48, 76, 132), (v - 0.16) / 0.34) + (a,)
            else:                                             # the bevels
                px[x, y] = lerp((170, 124, 46), GOLD, min(1.0, (v - 0.5) / 0.3)) + (a,)
    return im


def arrows(im):
    """warm arrows -> white faces with a cyan edge"""
    px = im.load()
    w, h = im.size
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            if a == 0:
                continue
            hh, s, v = hsv((r, g, b))
            if s > 0.3:
                t = max(0.0, min(1.0, (v - 0.45) / 0.55))
                px[x, y] = lerp(lerp((0, 0, 0), CYAN, v), (255, 255, 255), t * t) + (a,)
    return im


# what each texture is (by its pack name: texture hash, palette hash, bits; patch 0016 prints it in the dump's name)
RECIPES = {
    "65cd318a6e652894-b06acb6b92efb5ab-00005e53": "panel",   # the main menu's band under the list (512x128)
    "7fbed5b84f97df73-82f52a83eb0fe2bb-00005993": "arrows",  # the menus' scroll arrows (64x64)
    # the description band of each mode's screen (512x128), each in the mode's colour
    "8a26e39b86522ba7-2f26e983da5f0210-00005e53": "band",    # Dragon History (red)
    "3060f1fa645fd074-cb725cc115ce4864-00005e53": "band",    # Duel (blue)
    "9d6c02059435f818-2bef363d131b361d-00005e53": "band",    # World Tournament (purple)
    "b49776478ab21914-9768cd9d6543b9b8-00005e53": "band",    # Training (red)
    "28654aa6e7e066c3-f5cfe5daac10865c-00005e53": "band",    # Options (grey)
    # an option not chosen (the chosen one's gold stays)
    "5897de69b4e2d1e9-d94cd8119a5d3ac6-00005653": "pill",    # Duel's list (silver, blue orb; 512x32)
    "a7e554d50e974db9-70e785adb9ce58cd-00005653": "pill",    # Options' list (white; 512x32)
    "017e4363e36472a6-c1f13058873a442e-00005a13": "pill",    # Options' small buttons (white; 256x64)
    # character select
    "58249b1dc6863ce0-c8cc77ca8d908b37-00005e53": "band",    # player 1's team row (cyan hexagons; 512x128)
    "4c5568ff9e96587a-32fcafcd3f346d9b-00005a53": "player",    # player 2's team row (pink hexagons)
    "f1df34150a7644a4-9c645eaa5aeaab12-00005a53": "band",    # the roster row (cyan, dark hexagons)
    "15431c207d3c0987-ce99a10d85dc37a0-00005a53": "band",    # the roster's hexagon dots
    "74f7e3bb9e6379d6-739c4a268964d5f6-00005613": "player",    # player 1's name bar (blue)
    "1c98731495ad7d6a-86fd49ac139d6411-00005613": "player",    # ... its second bar
    "40d729b0d8c65ea2-bb5629ede60c4efa-00005613": "player",    # player 2's name bar (red)
    "ae6d776c70e34ac2-0881d3ebee64c5fd-00005613": "player",    # ... its second bar
    "5a54fbf42363af7b-0f8421130a6bb567-00006213": "band",    # the customisation panel (light cyan; 256x256)
    "281598540aea9035-9eab816cfbe5079e-00005613": "band",    # its title bar
    "aa61f4a831341a8b-0af27d7b7e477c0e-00005e13": "band",    # the costume panel
    # the fight HUD
    "61f71e06ae164516-595631395f330238-00005a13": "metal",   # the gauge frame: face hexagon and the bars' rail (256x64)
    "1d6733e6c3a5df8e-35faff4fc8e00e09-00005993": "metal",   # the timer's and counters' plates (64x64)
}
KIND = {"panel": panel, "band": band, "pill": pill, "arrows": arrows, "metal": metal, "player": player}


def dumps(src):
    """the dump files in src and in its folders (one folder per screen dumped)"""
    for root, _, files in os.walk(src):
        for f in sorted(files):
            yield root, f


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    src, out = argv
    os.makedirs(out, exist_ok=True)
    made, done = 0, set()
    for root, f in dumps(src):
        m = re.match(r"tex_\d+_f\d+_(\d+)x(\d+)_([0-9a-f-]+)\.rgba$", f)
        if not m or m.group(3) not in RECIPES or m.group(3) in done:
            continue
        w, h, name = int(m.group(1)), int(m.group(2)), m.group(3)
        done.add(name)
        raw = open(os.path.join(root, f), "rb").read()[: w * h * 4]
        im = Image.frombytes("RGBA", (w, h), raw)
        im = KIND[RECIPES[name]](im).resize((w * 2, h * 2), Image.LANCZOS)
        im.save(os.path.join(out, name + ".png"))
        made += 1
    print("modern_menus: %d of %d textures made in %s" % (made, len(RECIPES), out))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
