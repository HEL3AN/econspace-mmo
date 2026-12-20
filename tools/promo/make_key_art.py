#!/usr/bin/env python3
"""Compose EconSpace's key art (itch.io cover and banner, GitHub social preview, devlog header)
from scenes the game itself rendered.

    python tools/promo/make_key_art.py --scenes <dir with the scene PNGs> --out media/itch/0.2

The scenes come from `tools/promo/capture_scenes.py` (the Release client, HUD off, through the
screen treatment). Each scene is a subject on black space, so it is laid onto a fresh canvas with
a *screen* blend -- black adds nothing -- over a dark gradient and a starfield. Text is set in the
game's own fonts (data/fonts), with a soft shade behind it instead of a box.

Everything is drawn at SS x the final size and reduced once, for clean edges.
Requires Pillow. Deterministic: stars come from a seeded generator.
"""
import argparse
import math
import os
import random
import sys

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
FONTS = os.path.join(ROOT, "data", "fonts")
SS = 2  # supersampling

TITLE_FONT = "Oxanium-SemiBold.ttf"
SUB_FONT = "BarlowSemiCondensed-SemiBold.ttf"
ACCENT = (255, 190, 104)   # warm amber, the star's light
ICE = (190, 222, 255)      # cool white-blue of the title


def font(name, px):
    return ImageFont.truetype(os.path.join(FONTS, name), int(round(px * SS)))


class Art:
    def __init__(self, scenes, w, h, tint=(6, 10, 22), seed=1):
        self.scenes = scenes
        self.w, self.h = w, h
        self.rng = random.Random(seed)
        W, H = w * SS, h * SS
        # a dark vertical gradient with a faint tint, so black space is not flat
        top = tuple(int(c * 0.55) for c in tint)
        grad = Image.linear_gradient("L").resize((W, H))
        self.img = Image.composite(Image.new("RGB", (W, H), tint), Image.new("RGB", (W, H), top), grad)
        self.stars()

    # ---- background -------------------------------------------------------------------
    def stars(self, density=1.0):
        W, H = self.img.size
        layer = Image.new("RGB", (W, H), (0, 0, 0))
        d = ImageDraw.Draw(layer)
        n = int(W * H / (SS * SS) / 2600 * density)
        for _ in range(n):
            x, y = self.rng.random() * W, self.rng.random() * H
            b = self.rng.random() ** 3
            v = int(70 + 185 * b)
            tint = self.rng.choice([(1, 1, 1), (0.85, 0.92, 1), (1, 0.93, 0.82)])
            col = tuple(int(v * t) for t in tint)
            r = SS * (0.5 + 0.9 * b)
            d.ellipse([x - r, y - r, x + r, y + r], fill=col)
        layer = layer.filter(ImageFilter.GaussianBlur(SS * 0.35))
        self.img = ImageChops.add(self.img, layer)

    def glow(self, cx, cy, radius, color, strength=0.5):
        """A soft radial light, added: the haze of a star or an atmosphere behind a subject."""
        W, H = self.img.size
        r = int(radius * SS)
        size = r * 2
        yy, xx = Image.linear_gradient("L"), None
        mask = Image.radial_gradient("L").resize((size, size))  # 0 centre -> 255 edge
        mask = ImageChops.invert(mask).point(lambda v: int((v / 255.0) ** 2 * 255 * strength))
        tile = Image.new("RGB", (size, size), color)
        tile = ImageChops.multiply(tile, Image.merge("RGB", (mask, mask, mask)))
        self.add(tile, int(cx * SS) - r, int(cy * SS) - r)

    # ---- subjects ---------------------------------------------------------------------
    def add(self, tile, x, y):
        """Screen-add a tile (black = nothing) at pixel (x, y) of the canvas, clipped."""
        W, H = self.img.size
        x0, y0 = max(0, x), max(0, y)
        x1, y1 = min(W, x + tile.width), min(H, y + tile.height)
        if x1 <= x0 or y1 <= y0:
            return
        crop = tile.crop((x0 - x, y0 - y, x1 - x, y1 - y))
        base = self.img.crop((x0, y0, x1, y1))
        self.img.paste(ImageChops.screen(base, crop), (x0, y0))

    def scene(self, name, cx, cy, scale=1.0, box=None, gamma=1.0, gain=1.0, sat=1.0, rotate=0.0,
              fade=0.0, opaque=0.0, disc=None, black=10):
        """Lay a scene so that the centre of `box` (default the whole picture, in the scene's
        own pixels) lands at (cx, cy) of the final image, scaled by `scale`. `fade` softens the
        edge of the picture to nothing, for a scene that does not end on pure black."""
        im = Image.open(os.path.join(self.scenes, name + ".png")).convert("RGB")
        if box:
            im = im.crop(box)
        if black:  # the frames' own near-black grain would otherwise lift the canvas under them
            im = im.point([max(0, int((i - black) * 255.0 / (255 - black))) for i in range(256)] * 3)
        if sat != 1.0 or gamma != 1.0 or gain != 1.0:
            from PIL import ImageEnhance
            if sat != 1.0:
                im = ImageEnhance.Color(im).enhance(sat)
            lut = [min(255, int(255 * gain * ((i / 255.0) ** (1.0 / gamma)))) for i in range(256)]
            im = im.point(lut * 3)
        if fade > 0:
            m = Image.new("L", im.size, 0)
            ImageDraw.Draw(m).rectangle([fade, fade, im.width - fade, im.height - fade], fill=255)
            m = m.filter(ImageFilter.GaussianBlur(fade / 2.5))
            im = ImageChops.multiply(im, Image.merge("RGB", (m, m, m)))
        k = scale * SS
        im = im.resize((max(1, int(im.width * k)), max(1, int(im.height * k))), Image.LANCZOS)
        if rotate:
            im = im.rotate(rotate, resample=Image.BICUBIC, expand=True)
        x, y = int(cx * SS - im.width / 2), int(cy * SS - im.height / 2)
        if opaque > 0:
            # a solid object (a planet, a station in front of one): where it is brighter than the
            # picture's grain it hides what is behind -- the starfield, another planet -- instead
            # of being added to it. The mask is closed so dark parts of a hull are not see-through.
            if disc:  # a planet is round: its mask is its disc, however dark its night side
                dx, dy, r = disc
                if box:
                    dx, dy = dx - box[0], dy - box[1]
                m = Image.new("L", (int(im.width / k), int(im.height / k)), 0)
                ImageDraw.Draw(m).ellipse([dx - r, dy - r, dx + r, dy + r], fill=255)
                m = m.resize(im.size, Image.LANCZOS)
            else:
                m = im.convert("L").point(lambda v: 255 if v > opaque else 0)
                m = m.filter(ImageFilter.MaxFilter(9)).filter(ImageFilter.MinFilter(9))
                m = m.filter(ImageFilter.GaussianBlur(SS * 1.2))
            region = self.img.crop((x, y, x + im.width, y + im.height))
            if region.size == im.size:
                hole = ImageChops.multiply(region, Image.merge("RGB", (ImageChops.invert(m),) * 3))
                self.img.paste(hole, (x, y))
        self.add(im, x, y)

    def shade(self, x0, y0, x1, y1, side, strength=0.7):
        """A soft darkening behind text, darkest at `side` ('l', 'r', 't' or 'b') of the
        rectangle and fading to nothing across it."""
        w, h = int((x1 - x0) * SS), int((y1 - y0) * SS)
        n = w if side in ("l", "r") else h
        mask = Image.new("L", (w, h), 0)
        d = ImageDraw.Draw(mask)
        for i in range(n):
            t = i / max(1, n - 1)
            if side in ("r", "b"):
                t = 1 - t
            a = int(255 * strength * (1 - t) ** 1.7)
            if side in ("l", "r"):
                d.line([i, 0, i, h], fill=a)
            else:
                d.line([0, i, w, i], fill=a)
        ox, oy = int(x0 * SS), int(y0 * SS)
        self.img.paste(Image.new("RGB", (w, h), (2, 4, 10)), (ox, oy), mask)

    # ---- text -------------------------------------------------------------------------
    def text(self, s, x, y, fname, px, fill=(255, 255, 255), track=0.0, anchor="l", glow=0.0,
             shadow=True, gradient=None):
        """Letter-spaced text; (x, y) is the top-left (anchor 'l'), top-centre ('m') or
        top-right ('r') of its box in final pixels. Returns (width, height) in final pixels."""
        f = font(fname, px)
        tr = track * px * SS
        widths = [f.getlength(c) for c in s]
        total = sum(widths) + tr * (len(s) - 1)
        asc, desc = f.getmetrics()
        pad = int(px * SS * 0.5)
        lay = Image.new("L", (int(total) + pad * 2, asc + desc + pad * 2), 0)
        d = ImageDraw.Draw(lay)
        cx = pad
        for c, wd in zip(s, widths):
            d.text((cx, pad), c, font=f, fill=255)
            cx += wd + tr
        bw = total / SS
        ox = x - (bw / 2 if anchor == "m" else bw if anchor == "r" else 0)
        px0, py0 = int(ox * SS) - pad, int(y * SS) - pad
        if shadow:
            sh = lay.filter(ImageFilter.GaussianBlur(px * SS * 0.18)).point(lambda v: int(v * 0.85))
            dark = Image.new("RGB", lay.size, (0, 0, 4))
            self._paste(dark, sh, px0 + int(px * SS * 0.03), py0 + int(px * SS * 0.06))
        if glow:
            gl = lay.filter(ImageFilter.GaussianBlur(px * SS * 0.35)).point(lambda v: int(v * glow))
            self._paste(Image.new("RGB", lay.size, ICE), gl, px0, py0)
        col = Image.new("RGB", lay.size, fill)
        if gradient:  # (top colour, bottom colour) across the glyph box
            gcol = Image.linear_gradient("L").resize(lay.size)
            col = Image.composite(Image.new("RGB", lay.size, gradient[1]),
                                  Image.new("RGB", lay.size, gradient[0]), gcol)
        self._paste(col, lay, px0, py0)
        return bw, (asc + desc) / SS

    def _paste(self, rgb, mask, x, y):
        W, H = self.img.size
        x0, y0 = max(0, x), max(0, y)
        x1, y1 = min(W, x + rgb.width), min(H, y + rgb.height)
        if x1 <= x0 or y1 <= y0:
            return
        box = (x0 - x, y0 - y, x1 - x, y1 - y)
        self.img.paste(rgb.crop(box), (x0, y0), mask.crop(box))

    def rule(self, x0, x1, y, color=ACCENT, alpha=0.9, weight=1.2):
        d = ImageDraw.Draw(self.img, "RGBA")
        d.line([x0 * SS, y * SS, x1 * SS, y * SS], fill=color + (int(255 * alpha),),
               width=max(1, int(weight * SS)))

    def title(self, x, y, px, anchor="l", sub=None, tag=None, tag_px=None, sub_px=None):
        """The wordmark, with the release name under it and, if given, a tagline."""
        bw, bh = self.text("ECONSPACE", x, y, TITLE_FONT, px, track=0.16, anchor=anchor, glow=0.55,
                           gradient=((255, 255, 255), (170, 205, 245)))
        yy = y + bh * 0.95
        if sub:
            sp = sub_px or px * 0.30
            self.text(sub, x + (0 if anchor == "l" else -bw / 2 if anchor == "m" else -bw), yy,
                      SUB_FONT, sp, fill=ACCENT, track=0.32, anchor="l")
            yy += sp * 1.55
        if tag:
            tp = tag_px or px * 0.22
            self.text(tag, x + (0 if anchor == "l" else -bw / 2 if anchor == "m" else -bw), yy,
                      SUB_FONT, tp, fill=(206, 218, 236), track=0.12, anchor="l")
        return bw

    def vignette(self, strength=0.55):
        W, H = self.img.size
        m = Image.radial_gradient("L").resize((W, H))  # 0 centre -> 255 corners
        m = m.point(lambda v: int(255 * strength * (v / 255.0) ** 2.2))
        self.img.paste(Image.new("RGB", (W, H), (0, 0, 3)), (0, 0), m)

    def save(self, path):
        out = self.img.resize((self.w, self.h), Image.LANCZOS)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        out.save(path, optimize=True)
        return out


# ---- the set ------------------------------------------------------------------------------
TAG = "A SPACE MMO WHERE THE WORLD IS GENERATED, AND AGENTS PLAY TOO"
TAG_SHORT = "A GENERATED SPACE MMO  ·  AGENTS PLAY TOO"


def have(scenes, name):
    return os.path.exists(os.path.join(scenes, name + ".png"))


def build(scenes, out):
    made = {}
    OCEAN = dict(gamma=1.15, gain=1.3, sat=1.1)    # grading: the treated frames are dark
    GAS = dict(gamma=1.2, gain=1.35, sat=1.15)

    def done(a, name):
        made[name] = a.save(os.path.join(out, name + ".png"))

    DISC = {"O": (960, 530, 507), "G1": (964, 534, 524), "G2": (1027, 540, 346)}  # in scene pixels
    OBOX = (330, 0, 1920, 1080)  # the ocean frame without its moon, which sits left of the planet

    def planet(a, name, cx, cy, sc, kw, moon=True):
        """Lay a planet scene with the planet's centre at (cx, cy). Planets are opaque, so
        the starfield does not show through them."""
        if name == "O" and not moon:
            a.scene("O", cx + 165 * sc, cy + 10 * sc, sc, box=OBOX, opaque=1, disc=DISC["O"], **kw)
        else:
            off = {"O": (0, -10), "G1": (-4, -9), "G2": (67, 0)}[name]
            a.scene(name, cx - off[0] * sc, cy - off[1] * sc, sc, opaque=1, disc=DISC[name], **kw)

    def comet(a, nx, ny, sc, rot=48.0):
        """Lay the comet frame so that its nucleus is at (nx, ny), turned `rot` degrees
        counter-clockwise (48 lays the tails along the page). The frame has the nucleus at
        (516, 90) and the tails running down and to the right; we use a box of it."""
        box = (330, 0, 1000, 560)
        vx, vy = 516 - 665, 90 - 280                 # nucleus from the box's centre
        c, s_ = math.cos(math.radians(rot)), math.sin(math.radians(rot))
        rx, ry = vx * c + vy * s_, -vx * s_ + vy * c  # the same, after the turn
        a.scene("COMET", nx - rx * sc, ny - ry * sc, sc, box=box, rotate=rot, gamma=1.1, gain=1.15,
                sat=1.05)

    def wordmark(a, x, y, px, anchor="l"):
        return a.text("ECONSPACE", x, y, TITLE_FONT, px, track=0.16, anchor=anchor, glow=0.5,
                      gradient=((255, 255, 255), (170, 205, 245)))

    # Scene geometry (1920x1080 frames): the ocean planet is ~1030 px across about the middle,
    # the gas giant ~1075, G2 (the gas giant seen smaller, with its moons) ~700.
    # ---------------------------------------------------------------- itch cover 630x500
    a = Art(scenes, 630, 500, seed=11)
    a.glow(315, 190, 230, (20, 60, 130), 0.5)
    planet(a, "O", 315, 188, 0.37, OCEAN, moon=False)
    a.shade(0, 340, 630, 500, "b", 0.9)
    wordmark(a, 315, 372, 52, "m")
    a.text("0.2  BEACON", 315, 440, SUB_FONT, 20, fill=ACCENT, track=0.35, anchor="m")
    a.text("A SPACE MMO  ·  GENERATED WORLD  ·  AGENTS PLAY TOO", 315, 468, SUB_FONT, 11.5,
           fill=(190, 204, 226), track=0.14, anchor="m")
    done(a, "cover-a")

    a = Art(scenes, 630, 500, tint=(14, 9, 8), seed=12)
    a.glow(450, 300, 330, (150, 90, 40), 0.3)
    planet(a, "G1", 455, 300, 0.6, GAS)
    a.shade(0, 0, 360, 500, "l", 0.85)
    wordmark(a, 36, 50, 44)
    a.text("0.2  BEACON", 38, 104, SUB_FONT, 20, fill=ACCENT, track=0.35)
    for i, line in enumerate(("A SPACE MMO WHERE THE", "WORLD IS GENERATED,", "AND AGENTS PLAY TOO")):
        a.text(line, 38, 396 + i * 22, SUB_FONT, 15, fill=(214, 222, 236), track=0.12)
    done(a, "cover-b")

    if have(scenes, "ST"):
        a = Art(scenes, 630, 500, tint=(5, 9, 20), seed=13)
        a.glow(430, 150, 260, (30, 80, 160), 0.45)
        planet(a, "O", 430, 150, 0.42, OCEAN, moon=False)
        a.scene("ST", 190, 165, scale=0.36, gamma=1.35, gain=1.7, sat=1.25,
                box=(250, 60, 1350, 1070), fade=60, opaque=14)
        a.shade(0, 340, 630, 500, "b", 0.92)
        wordmark(a, 315, 372, 52, "m")
        a.text("0.2  BEACON", 315, 440, SUB_FONT, 20, fill=ACCENT, track=0.35, anchor="m")
        a.text("A SPACE MMO  ·  GENERATED WORLD  ·  AGENTS PLAY TOO", 315, 468, SUB_FONT, 11.5,
               fill=(190, 204, 226), track=0.14, anchor="m")
        done(a, "cover-c")

    # ---------------------------------------------------------------- itch banner 960x200
    BTAG = "A SPACE MMO · THE WORLD IS GENERATED · AGENTS PLAY TOO"
    for name, scene, cx, sc, kw, tint, glowc in (
            ("banner-a", "O", 800, 0.30, OCEAN, (6, 10, 22), (20, 60, 130)),
            ("banner-b", "G1", 790, 0.30, GAS, (14, 9, 8), (150, 90, 40))):
        a = Art(scenes, 960, 200, tint=tint, seed=21)
        a.glow(cx, 100, 200, glowc, 0.4)
        planet(a, scene, cx, 100, sc, kw)
        a.shade(0, 0, 560, 200, "l", 0.8)
        wordmark(a, 48, 34, 52)
        a.text("0.2  BEACON", 50, 100, SUB_FONT, 18, fill=ACCENT, track=0.35)
        a.text(BTAG, 50, 134, SUB_FONT, 13, fill=(206, 218, 236), track=0.12)
        done(a, name)

    # ---------------------------------------------------------------- social 1280x640
    for name, scene, cx, sc, kw, tint, glowc in (
            ("social-a", "O", 1040, 0.52, OCEAN, (6, 10, 22), (20, 60, 130)),
            ("social-b", "G2", 1050, 0.80, GAS, (14, 9, 8), (150, 90, 40))):
        a = Art(scenes, 1280, 640, tint=tint, seed=31)
        a.glow(cx, 320, 380, glowc, 0.4)
        planet(a, scene, cx, 320, sc, kw, moon=False)
        a.shade(0, 0, 780, 640, "l", 0.85)
        wordmark(a, 84, 180, 88)
        a.text("0.2  BEACON", 88, 290, SUB_FONT, 34, fill=ACCENT, track=0.35)
        a.text("A SPACE MMO WHERE THE WORLD IS GENERATED,", 90, 356, SUB_FONT, 21,
               fill=(214, 222, 236), track=0.1)
        a.text("AND AGENTS PLAY TOO", 90, 384, SUB_FONT, 21, fill=(214, 222, 236), track=0.1)
        done(a, name)

    # ---------------------------------------------------------------- header 1920x1080
    for name, scene, cx, sc, kw, tint, glowc in (
            ("header-a", "O", 1530, 0.80, OCEAN, (6, 10, 22), (20, 60, 130)),
            ("header-b", "G1", 1570, 0.80, GAS, (14, 9, 8), (150, 90, 40))):
        a = Art(scenes, 1920, 1080, tint=tint, seed=41)
        a.glow(cx, 540, 640, glowc, 0.4)
        planet(a, scene, cx, 540, sc, kw, moon=False)
        a.shade(0, 0, 1200, 1080, "l", 0.85)
        a.text("DEVLOG", 154, 330, SUB_FONT, 30, fill=ACCENT, track=0.4)
        wordmark(a, 146, 380, 132)
        a.text("0.2  BEACON", 154, 590, SUB_FONT, 66, fill=ACCENT, track=0.3)
        a.text("A SPACE MMO WHERE THE WORLD IS GENERATED,", 156, 700, SUB_FONT, 34,
               fill=(214, 222, 236), track=0.1)
        a.text("AND AGENTS PLAY TOO", 156, 746, SUB_FONT, 34, fill=(214, 222, 236), track=0.1)
        done(a, name)
    # ---------------------------------------------------------------- the comet set
    if have(scenes, "COMET"):
        STAR = (255, 200, 130)

        a = Art(scenes, 630, 500, tint=(5, 8, 18), seed=14)
        a.glow(40, 60, 300, (150, 100, 60), 0.28)       # the star the tails point away from
        comet(a, 105, 150, 0.95)
        a.shade(0, 340, 630, 500, "b", 0.9)
        wordmark(a, 315, 372, 52, "m")
        a.text("0.2  BEACON", 315, 440, SUB_FONT, 20, fill=ACCENT, track=0.35, anchor="m")
        a.text("A SPACE MMO  ·  GENERATED WORLD  ·  AGENTS PLAY TOO", 315, 468, SUB_FONT, 11.5,
               fill=(190, 204, 226), track=0.14, anchor="m")
        done(a, "cover-comet")

        a = Art(scenes, 960, 200, tint=(5, 8, 18), seed=23)
        a.glow(520, 100, 160, (150, 100, 60), 0.22)
        comet(a, 560, 92, 0.52)
        a.shade(0, 0, 560, 200, "l", 0.8)
        wordmark(a, 48, 34, 52)
        a.text("0.2  BEACON", 50, 100, SUB_FONT, 18, fill=ACCENT, track=0.35)
        a.text(BTAG, 50, 134, SUB_FONT, 13, fill=(206, 218, 236), track=0.12)
        done(a, "banner-comet")

        a = Art(scenes, 1280, 640, tint=(5, 8, 18), seed=33)
        a.glow(700, 300, 330, (150, 100, 60), 0.2)
        comet(a, 760, 280, 0.95)
        a.shade(0, 0, 780, 640, "l", 0.85)
        wordmark(a, 84, 180, 88)
        a.text("0.2  BEACON", 88, 290, SUB_FONT, 34, fill=ACCENT, track=0.35)
        a.text("A SPACE MMO WHERE THE WORLD IS GENERATED,", 90, 356, SUB_FONT, 21,
               fill=(214, 222, 236), track=0.1)
        a.text("AND AGENTS PLAY TOO", 90, 384, SUB_FONT, 21, fill=(214, 222, 236), track=0.1)
        done(a, "social-comet")

        a = Art(scenes, 1920, 1080, tint=(5, 8, 18), seed=43)
        a.glow(1160, 520, 520, (150, 100, 60), 0.2)
        comet(a, 1180, 500, 1.55)
        a.shade(0, 0, 1200, 1080, "l", 0.85)
        a.text("DEVLOG", 154, 330, SUB_FONT, 30, fill=ACCENT, track=0.4)
        wordmark(a, 146, 380, 132)
        a.text("0.2  BEACON", 154, 590, SUB_FONT, 66, fill=ACCENT, track=0.3)
        a.text("A SPACE MMO WHERE THE WORLD IS GENERATED,", 156, 700, SUB_FONT, 34,
               fill=(214, 222, 236), track=0.1)
        a.text("AND AGENTS PLAY TOO", 156, 746, SUB_FONT, 34, fill=(214, 222, 236), track=0.1)
        done(a, "header-comet")
    return made


def sheet(made, path):
    """Every variant on one page, grouped by format, for a quick look."""
    groups = {}
    for n, im in made.items():
        groups.setdefault(n.split("-")[0], []).append((n, im))
    colw, pad = 640, 20
    rows = []
    for g in ("cover", "banner", "social", "header"):
        items = groups.get(g, [])
        if not items:
            continue
        tiles = []
        for n, im in items:
            k = colw / im.width if g != "banner" else 640 / im.width
            t = im.resize((int(im.width * k), int(im.height * k)), Image.LANCZOS)
            tiles.append((n, t))
        rows.append(tiles)
    W = max(sum(t.width for _, t in r) + pad * (len(r) + 1) for r in rows)
    H = sum(max(t.height for _, t in r) + pad + 22 for r in rows) + pad
    s = Image.new("RGB", (W, H), (22, 24, 30))
    d = ImageDraw.Draw(s)
    f = ImageFont.truetype(os.path.join(FONTS, SUB_FONT), 16)
    y = pad
    for r in rows:
        x = pad
        for n, t in r:
            d.text((x, y), n, font=f, fill=(200, 210, 225))
            s.paste(t, (x, y + 22))
            x += t.width + pad
        y += max(t.height for _, t in r) + pad + 22
    s.save(path, optimize=True)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--scenes", required=True, help="folder with the scene PNGs")
    ap.add_argument("--out", default=os.path.join(ROOT, "media", "itch", "0.2"))
    args = ap.parse_args()
    made = build(args.scenes, args.out)
    sheet(made, os.path.join(args.out, "sheet.png"))
    print("wrote", ", ".join(sorted(made)), "and sheet.png to", args.out)
