#!/usr/bin/env python3
"""WiiU-PORT-LAB: the BT4 Wii U build's own pictures (icon, TV and GamePad splash), drawn here. GPL-3.0.

  ports/bt4/wiiu/channel_art.py OUTDIR      writes icon.png (128 x 128), tv.png (1280 x 720), drc.png (854 x 480)

No art, logo or lettering of the game: everything is drawn by this script. The look follows the Wii U Menu's
channel icons (full-bleed art, a soft gloss over the top half, a light inner edge, a label strip at the bottom) in
the port's interface colours (docs/UI_DESIGN_SYSTEM.md: navy, gold): a deep blue field, an orb of golden energy with
speed streaks, the letters "BT4" in bevelled gold, the build's name ("Overdrive") on the icon's label strip and,
on the splash screens, with the porter's credit. Fonts: Anton and Fira
Sans Condensed (SIL Open Font License, the port's third_party/fonts), else DejaVu. Used by the .wuhb
(ppc_headless.py) and the installable package (make-wup.py).
"""
import hashlib
import math
import random
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

FONT_ROOTS = [Path.home() / ".cache/wpl/bt4/port/third_party/fonts", Path(__file__).resolve().parent / "fonts"]
SYSTEM_FONTS = [Path("/usr/share/fonts/truetype/dejavu")]

TITLE = "BT4 Overdrive"  # the build's name (the Menu's too: ppc_headless.py, make-wup.py)
SUBTITLE = "Overdrive"
CREDIT = "ported by dotnginx"

NAVY = (6, 12, 38)
GOLD_HI = (255, 236, 160)
GOLD = (255, 184, 48)
GOLD_LO = (196, 104, 18)


def font(kind, size):
    """kind: "display" (the big letters) or "label" (the strip)."""
    names = {"display": ["anton/Anton-Regular.ttf", "fira/FiraSansCondensed-Bold.ttf"],
             "label": ["fira/FiraSansCondensed-Bold.ttf"]}[kind]
    for root in FONT_ROOTS:
        for n in names:
            if (root / n).exists():
                return ImageFont.truetype(str(root / n), size)
    for d in SYSTEM_FONTS:
        for n in ("DejaVuSansCondensed-Bold.ttf", "DejaVuSans-Bold.ttf"):
            if (d / n).exists():
                return ImageFont.truetype(str(d / n), size)
    return ImageFont.load_default()


def radial(w, h, cx, cy, r, inner, outer, power=1.0):
    """A radial gradient from inner (at cx, cy) to outer (at distance r and beyond)."""
    # (PIL's radial gradient is the distance from the centre: 128 at the square's edge, so doubled)
    g = Image.radial_gradient("L").resize((int(r * 2), int(r * 2)), Image.BICUBIC)
    g = g.point(lambda v: int(255 * min(1.0, v / 128) ** power))
    mask = Image.new("L", (w, h), 255)
    mask.paste(g, (int(cx - r), int(cy - r)))
    return Image.composite(Image.new("RGB", (w, h), outer), Image.new("RGB", (w, h), inner), mask)


def vertical(w, h, top, bottom):
    g = Image.linear_gradient("L").resize((w, h))
    return Image.composite(Image.new("RGB", (w, h), bottom), Image.new("RGB", (w, h), top), g)


def background(W, H, cx, cy, m):
    im = radial(W, H, cx, cy, max(W, H) * 0.85, (34, 66, 168), NAVY, power=0.8)
    # a violet warmth low on the right, as light from the orb bouncing
    warm = radial(W, H, W * 0.85, H * 1.05, max(W, H) * 0.7, (88, 36, 120), (0, 0, 0), power=1.2)
    im = ImageChops.add(im, warm)
    # speed streaks out of the orb, long and faint, a few bright ones
    rays = Image.new("RGB", (W, H))
    d = ImageDraw.Draw(rays)
    rnd = random.Random(4)
    for k in range(46):
        a = rnd.uniform(0, 2 * math.pi)
        r0 = m * rnd.uniform(0.30, 0.42)
        r1 = m * rnd.uniform(0.9, 1.6)
        bright = rnd.random() < 0.25
        col = (255, 196, 90) if bright else (90, 130, 255)
        lum = rnd.uniform(0.35, 0.9) if bright else rnd.uniform(0.25, 0.55)
        col = tuple(int(c * lum) for c in col)
        width = max(1, int(m * (0.012 if bright else 0.008)))
        d.line([cx + r0 * math.cos(a), cy + r0 * math.sin(a), cx + r1 * math.cos(a), cy + r1 * math.sin(a)],
               fill=col, width=width)
    rays = rays.filter(ImageFilter.GaussianBlur(m * 0.006))
    return ImageChops.screen(im, rays)


def orb(W, H, cx, cy, r):
    """The orb of energy: a hot white core, gold, a wide soft halo and a thin bright rim."""
    layer = Image.new("RGB", (W, H))
    halo = radial(W, H, cx, cy, r * 2.4, (255, 160, 30), (0, 0, 0), power=0.7)
    layer = ImageChops.screen(layer, halo)
    body = radial(W, H, cx, cy, r, (255, 250, 225), GOLD_LO, power=1.6)
    mask = Image.new("L", (W, H))
    ImageDraw.Draw(mask).ellipse([cx - r, cy - r, cx + r, cy + r], fill=255)
    mask = mask.filter(ImageFilter.GaussianBlur(r * 0.04))
    layer = Image.composite(body, layer, mask)
    rim = Image.new("RGB", (W, H))
    ImageDraw.Draw(rim).ellipse([cx - r, cy - r, cx + r, cy + r], outline=GOLD_HI, width=max(2, int(r * 0.05)))
    layer = ImageChops.screen(layer, rim.filter(ImageFilter.GaussianBlur(r * 0.05)))
    return layer, mask


def bevel_text(im, xy, text, fnt, anchor="mm"):
    """Gold letters with a dark outline, a drop shadow and a light top edge."""
    W, H = im.size
    m = min(W, H)
    mask = Image.new("L", (W, H))
    ImageDraw.Draw(mask).text(xy, text, font=fnt, fill=255, anchor=anchor)
    bbox = mask.getbbox()
    if bbox is None:
        return im
    edge = max(2, int(fnt.size * 0.07))
    outline = mask.filter(ImageFilter.MaxFilter(edge * 2 + 1))
    shadow = outline.filter(ImageFilter.GaussianBlur(edge * 1.2))
    off = max(2, int(fnt.size * 0.05))
    shadow = ImageChops.offset(shadow, off // 2, off)
    im = Image.composite(Image.new("RGB", (W, H), (0, 0, 0)), im, shadow.point(lambda v: v * 3 // 4))
    im = Image.composite(Image.new("RGB", (W, H), NAVY), im, outline)
    # the face: gold from light at the top to deep at the bottom of the letters
    face = Image.new("RGB", (W, H), GOLD_LO)
    top, bottom = bbox[1], bbox[3]
    grad = vertical(W, max(1, bottom - top), GOLD_HI, GOLD_LO)
    mid = vertical(W, max(1, (bottom - top) // 2), GOLD_HI, GOLD)
    face.paste(grad, (0, top))
    face.paste(mid, (0, top))
    im = Image.composite(face, im, mask)
    # the bevel: a light line just inside the top edges
    inner = ImageChops.subtract(mask, ImageChops.offset(mask, 0, max(1, edge // 2)))
    im = Image.composite(Image.new("RGB", (W, H), (255, 252, 230)), im, inner.filter(ImageFilter.GaussianBlur(0.6)))
    return im


def gloss(im, strength=0.22):
    """The Wii U Menu's gloss: a soft light band over the top half, fading downwards."""
    W, H = im.size
    g = Image.linear_gradient("L").resize((W, H // 2)).point(lambda v: int((255 - v) * strength))
    band = Image.new("L", (W, H))
    band.paste(g, (0, 0))
    return Image.composite(Image.new("RGB", (W, H), (255, 255, 255)), im, band)


def card(w, h, subtitle=True):
    s = 3  # drawn at three times the size, then shrunk (smooth edges)
    W, H = w * s, h * s
    m = min(W, H)
    icon = not subtitle
    cx, cy = W * 0.5, H * (0.47 if icon else 0.44)
    im = background(W, H, cx, cy, m)
    r = m * (0.30 if icon else 0.25)
    glow, body = orb(W, H, cx, cy, r)
    im = ImageChops.screen(im, glow)
    im = Image.composite(glow, im, body)  # (the orb itself opaque: gold, not tinted by the blue behind it)
    im = bevel_text(im, (cx, cy + m * 0.01), "BT4", font("display", int(m * (0.42 if icon else 0.30))))
    if icon:  # the label strip at the bottom, as on the Menu's channel icons
        strip_h = int(H * 0.2)
        strip = vertical(W, strip_h, (16, 28, 78), NAVY)
        band = Image.new("L", (W, strip_h), 215)
        im.paste(Image.composite(strip, im.crop((0, H - strip_h, W, H)), band), (0, H - strip_h))
        d = ImageDraw.Draw(im)
        d.line([0, H - strip_h, W, H - strip_h], fill=GOLD, width=max(2, s * 2))
        d.text((W / 2, H - strip_h / 2), SUBTITLE.upper(), font=font("label", int(strip_h * 0.56)), fill=GOLD_HI,
               anchor="mm")
    else:
        d = ImageDraw.Draw(im)
        y = H * 0.80
        sub = font("label", int(m * 0.085))
        d.text((W / 2, y), SUBTITLE.upper(), font=sub, fill=GOLD_HI, anchor="mm")
        half = d.textlength(SUBTITLE.upper(), font=sub) / 2 + W * 0.02
        lw = int(W * 0.12)
        for sign in (-1, 1):  # thin gold rules either side of the words
            x0 = W / 2 + sign * half
            d.line([x0, y, x0 + sign * lw, y], fill=GOLD, width=max(2, s))
        d.text((W / 2, H * 0.90), CREDIT, font=font("label", int(m * 0.045)), fill=(200, 212, 255), anchor="mm")
    im = gloss(im, 0.20 if icon else 0.12)
    # a light inner edge (the tile's frame) and a vignette at the corners
    edge = Image.new("L", (W, H))
    ImageDraw.Draw(edge).rectangle([0, 0, W - 1, H - 1], outline=110, width=max(2, int(m * 0.012)))
    im = Image.composite(Image.new("RGB", (W, H), (190, 210, 255)), im, edge.filter(ImageFilter.GaussianBlur(m * 0.004)))
    vign = radial(W, H, W / 2, H / 2, math.hypot(W, H) * 0.62, (255, 255, 255), (150, 150, 170), power=2.2)
    im = ImageChops.multiply(im, vign)
    return im.resize((w, h), Image.LANCZOS)


def art_key():
    """What the pictures are made from: this script, the fonts it finds and the drawing library."""
    h = hashlib.sha256(Path(__file__).read_bytes() + Image.__version__.encode())
    for root in FONT_ROOTS + SYSTEM_FONTS:
        for f in sorted(root.rglob("*.ttf")) if root.exists() else []:
            h.update(f.name.encode() + f.read_bytes())
    return h.hexdigest()


def main(argv):
    if len(argv) != 1:
        print(__doc__)
        return 2
    out = Path(argv[0])
    out.mkdir(parents=True, exist_ok=True)
    # drawn again only when this script or a font changed (minutes of drawing, for the same pictures, in every build)
    key, names = art_key(), ("icon.png", "tv.png", "drc.png")
    stamp = out / "art.key"
    if stamp.exists() and stamp.read_text() == key and all((out / n).exists() for n in names):
        return 0
    stamp.unlink(missing_ok=True)
    card(128, 128, subtitle=False).save(out / "icon.png")
    card(1280, 720).save(out / "tv.png")
    card(854, 480).save(out / "drc.png")
    stamp.write_text(key)
    print(f"channel art: {out}/icon.png, tv.png, drc.png")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
