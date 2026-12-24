#!/usr/bin/env python3
"""WiiU-PORT-LAB: the Wii U's buttons in the place of the PS2's (task 10.3). GPL-3.0.

  pad_icons.py FONTS_DIR OUT_DIR

Draws own pictures (letters of Fira Sans Condensed, SIL OFL, on plain shapes; nothing of the game's, Nintendo's or
Microsoft's) for the package's fs:/vol/content/pad. The decomp shows them where it would show an Xbox pad's (gs_draw.c
tbo_texture), so a file carries the name of the picture it replaces, and shows the button in that PLACE of the Wii U's pad:
cross (south) B, circle (east) A, square (west) Y, triangle (north) X, L1/R1 L/R, L2/R2 ZL/ZR, L3/R3 the sticks, START +, SELECT -.
"""
import pathlib
import sys

from PIL import Image, ImageDraw, ImageFont

S = 4  # drawn this much larger, then reduced
DARK, RIM, INK = (38, 42, 50, 255), (226, 230, 236, 255), (255, 255, 255, 255)


def text(d, font_file, box, s, px):
    f = ImageFont.truetype(str(font_file), px * S)
    x0, y0, x1, y1 = (v * S for v in box)
    l, t, r, b = d.textbbox((0, 0), s, font=f)
    d.text(((x0 + x1 - l - r) / 2, (y0 + y1 - t - b) / 2), s, font=f, fill=INK)


def button(d, font, cx, cy, name, k=1.0):
    """One button about (cx, cy); k = 1: for a 64 x 64 picture."""
    def box(w, h):
        return [(cx - w * k) * S, (cy - h * k) * S, (cx + w * k) * S, (cy + h * k) * S]
    t = max(1, round(3 * k * S))
    if name in ("A", "B", "X", "Y"):
        d.ellipse(box(31, 31), DARK, RIM, t)
        text(d, font, (cx - 29 * k, cy - 29 * k, cx + 29 * k, cy + 29 * k), name, round(46 * k))
    elif name in ("+", "-"):
        d.ellipse(box(31, 31), DARK, RIM, t)
        d.rectangle(box(15, 3.5), INK)
        if name == "+":
            d.rectangle(box(3.5, 15), INK)
    elif name in ("LS", "RS"):  # a stick seen from above, pressed: its side's letter
        d.ellipse(box(31, 31), DARK, RIM, t)
        d.ellipse(box(21, 21), (74, 80, 92, 255), RIM, max(1, t // 2))
        text(d, font, (cx - 21 * k, cy - 21 * k, cx + 21 * k, cy + 21 * k), name[0], round(32 * k))
    else:
        d.rounded_rectangle(box(31, 22), 9 * k * S, DARK, RIM, t)
        text(d, font, (cx - 30 * k, cy - 20 * k, cx + 30 * k, cy + 20 * k), name, round((37 if len(name) == 2 else 40) * k))


def canvas(w, h):
    im = Image.new("RGBA", (w * S, h * S), (0, 0, 0, 0))
    return im, ImageDraw.Draw(im)


def save(im, path):
    # (reduced with the colour weighted by the alpha: no dark fringe)
    im.convert("RGBa").resize((im.width // S, im.height // S), Image.LANCZOS).convert("RGBA").save(path)


def main():
    font = pathlib.Path(sys.argv[1]) / "fira/FiraSansCondensed-Bold.ttf"
    out = pathlib.Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    places = {"a": "B", "b": "A", "x": "Y", "y": "X", "menu": "+", "lb": "L", "rb": "R", "lt": "ZL", "rt": "ZR", "ls": "LS", "rs": "RS"}
    for f, name in places.items():
        im, d = canvas(64, 64)
        button(d, font, 32, 32, name)
        save(im, out / f"btn_xbox_{f}.png")
    im, d = canvas(64, 64)
    button(d, font, 32, 32, "-")
    save(im, out / "btn_wiiu_minus.png")
    # held down, and a stick pushed in: the arrow of the game's own icons above the button (col_c_b.c draws the first two
    # taller than wide)
    for f, name, h, cy, k in (("y_hold", "Y", 88, 56, 1), ("x_hold", "X", 88, 56, 1), ("ls_press", "LS", 64, 39, 0.79), ("rs_press", "RS", 64, 39, 0.79)):
        im, d = canvas(64, h)
        button(d, font, 32, cy, name, k)
        a = 22 if h == 88 else 17
        d.polygon([(v * S) for v in (32 - a, 1, 32 + a, 1, 32, a + 1)], (255, 224, 32, 255), (20, 20, 20, 255), 2 * S)
        save(im, out / f"btn_wiiu_{f}.png")
    # the Options screen's strip of eight buttons (128 x 256: L2 R2, L1 R1, triangle circle, square cross) and its pad
    im, d = canvas(128, 256)
    for i, name in enumerate(("ZL", "ZR", "L", "R", "X", "A", "Y", "B")):
        button(d, font, 24 + 48 * (i % 2), 20 + 40.4 * (i // 2), name, 0.56 if i < 4 else 0.42)
    save(im, out / "xbox_native_buttons.png")
    im, d = canvas(128, 128)
    q = lambda *v: [n * S for n in v]
    d.rounded_rectangle(q(3, 32, 125, 98), 18 * S, (52, 57, 66, 255), RIM, 2 * S)
    d.rectangle(q(33, 42, 95, 84), (16, 20, 28, 255), (120, 128, 140, 255), S)
    for x in (18, 110):
        d.ellipse(q(x - 8, 40, x + 8, 56), (24, 27, 33, 255), RIM, S)
    d.rectangle(q(10, 69, 26, 74), INK)
    d.rectangle(q(15.5, 63.5, 20.5, 79.5), INK)
    for x, y in ((110, 63), (110, 80), (102, 71.5), (118, 71.5)):
        d.ellipse(q(x - 4, y - 4, x + 4, y + 4), INK)
    save(im, out / "xbox_native_controller.png")
    print(f"pad icons: {len(places) + 7} pictures")


main()
