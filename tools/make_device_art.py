#!/usr/bin/env python3
"""Draws the pictures for SoulCalibur IV's side select screen (runtime/src/sc_side.cpp):
the PlayStation pad and the keyboard with mouse shown in place of its own pad, and the
light beside each player's number, with a plain sign and the player's quarter lit.
Our own drawings, four times the size of the game's pictures, lit the same way.
    python tools/make_device_art.py [folder]     needs numpy and Pillow
"""
import sys, os
import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

S = 2                     # drawn twice as large, then made smaller
W, H = 1120, 680


class Canvas:
    def __init__(self):
        self.rgb = np.zeros((H * S, W * S, 3), np.float32)
        self.a = np.zeros((H * S, W * S), np.float32)

    def mask(self, draw):
        m = Image.new('L', (W * S, H * S), 0)
        draw(ImageDraw.Draw(m))
        return m

    def put(self, m, colour, bevel=0, light=1.0, gloss=0.0, shade=None, alpha=1.0, inset=False):
        """One part: its shape, its colour, and how far its rounded edge reaches in."""
        a = np.asarray(m, np.float32) / 255
        c = np.ones((H * S, W * S, 3), np.float32) * np.array(colour, np.float32) / 255
        if shade is not None:
            c *= shade[..., None]
        if bevel:
            h = blur(a, bevel * S)
            h = np.clip((h - 0.5) * 2, 0, 1) ** 0.5
            h = blur(h, max(1.0, bevel * S / 6))
            gy, gx = np.gradient(h * bevel * S)
            if inset:
                gx, gy = -gx, -gy
            n = 1 / np.sqrt(gx * gx + gy * gy + 1)
            lit = (gx * 0.30 + gy * 0.80 + 0.75) * n
            k = 1 + (lit / 0.75 - 1) * 0.55 * light
            c = c * np.clip(k, 0.25, 1.5)[..., None]
            if gloss:
                s = np.clip((gx * 0.35 + gy * 0.62 + 0.70) * n, 0, 1) ** 24
                c = c + (s * gloss)[..., None]
        a = a * alpha
        self.rgb = self.rgb * (1 - a[..., None]) + np.clip(c, 0, 1) * a[..., None]
        self.a = self.a + a * (1 - self.a)

    def shadow(self, m, dx, dy, r, strength):
        a = np.roll(np.asarray(m, np.float32) / 255, (int(dy * S), int(dx * S)), (0, 1))
        a = blur(a, r * S) * strength * (self.a > 0.5)
        self.rgb *= (1 - a[..., None])

    def save(self, path):
        o = np.dstack([self.rgb * self.a[..., None], self.a])
        o = o.reshape(H, S, W, S, 4).mean((1, 3))
        a = np.maximum(o[..., 3:], 1e-4)
        o[..., :3] /= a
        Image.fromarray((np.clip(o, 0, 1) * 255 + 0.5).astype(np.uint8), 'RGBA').save(path, optimize=True)


def blur(a, r):
    """Three box blurs: close to a Gaussian, in floating point."""
    n = max(1, int(r * 0.95)) | 1
    p = n // 2
    for _ in range(3):
        for ax in (0, 1):
            q = np.pad(a, [(p + 1, p) if i == ax else (0, 0) for i in (0, 1)], 'edge')
            q = np.cumsum(q, ax, dtype=np.float64)
            a = ((q[n:] - q[:-n]) if ax == 0 else (q[:, n:] - q[:, :-n])).astype(np.float32) / n
    return a


def smooth(pts, n=24):
    out = []
    k = len(pts)
    for i in range(k):
        p0, p1, p2, p3 = (np.array(pts[(i + j) % k], float) for j in (-1, 0, 1, 2))
        for t in np.linspace(0, 1, n, endpoint=False):
            out.append(tuple(S * 0.5 * (2 * p1 + (p2 - p0) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t
                                        + (3 * p1 - p0 - 3 * p2 + p3) * t ** 3)))
    return out


def both(half):
    """A closed outline from its right half (x from the middle)."""
    return smooth([(560 + x, y) for x, y in half] + [(560 - x, y) for x, y in reversed(half)])


def dot(cx, cy, r, ry=None):
    ry = ry or r
    return lambda d: d.ellipse([(cx - r) * S, (cy - ry) * S, (cx + r) * S, (cy + ry) * S], 255)


def box(x0, y0, x1, y1, r):
    return lambda d: d.rounded_rectangle([x0 * S, y0 * S, x1 * S, y1 * S], r * S, 255)


def ramp(top, bottom):
    return np.linspace(top, bottom, H * S, dtype=np.float32)[:, None] * np.ones((1, W * S), np.float32)


WHITE, DARK = (222, 226, 228), (44, 47, 52)


def pad(path):
    c = Canvas()
    for x in (-1, 1):     # triggers behind the body
        c.put(c.mask(box(560 + x * 372 - 72, 18, 560 + x * 372 + 72, 150, 34)), (70, 74, 80), 16, gloss=0.25)
        c.put(c.mask(box(560 + x * 372 - 84, 62, 560 + x * 372 + 84, 170, 26)), (205, 209, 212), 10, gloss=0.15)
    body = c.mask(lambda d: d.polygon(both([(60, 92), (230, 92), (330, 84), (425, 100), (478, 170), (515, 300), (545, 450),
                                           (540, 580), (490, 650), (425, 632), (372, 555), (318, 492), (240, 468), (80, 466)]), 255))
    c.put(body, WHITE, 46, gloss=0.10, shade=ramp(1.0, 0.90))
    # The dark middle, round the sticks.
    mid = c.mask(lambda d: d.polygon(both([(60, 300), (190, 292), (262, 318), (292, 385), (268, 452), (215, 482), (110, 474), (40, 470)]), 255))
    c.put(mid, DARK, 14, gloss=0.10)
    touch = c.mask(lambda d: d.polygon(smooth([(560 + x, y) for x, y in ((-205, 88), (-70, 84), (70, 84), (205, 88), (196, 190), (176, 288), (60, 298), (-60, 298), (-176, 288), (-196, 190))]), 255))
    c.shadow(touch, 0, 3, 5, 0.35)
    c.put(touch, (238, 240, 242), 9, gloss=0.12)
    for x in (-1, 1):
        s = c.mask(box(560 + x * 236 - 9, 122, 560 + x * 236 + 9, 162, 9))
        c.put(s, (196, 201, 205), 4)
        for (r, col, b) in ((86, (30, 32, 36), 6), (72, (20, 21, 24), 0)):
            c.put(c.mask(dot(560 + x * 168, 392, r)), col, b, inset=b == 0)
        cap = c.mask(dot(560 + x * 168, 400, 64))
        c.put(cap, (74, 79, 86), 15, gloss=0.22)
        c.put(c.mask(dot(560 + x * 168, 400, 43)), (56, 60, 66), 12, inset=True)
    c.put(c.mask(box(532, 384, 588, 412, 14)), (86, 92, 99), 6, gloss=0.2)
    for i in range(-3, 4):
        c.put(c.mask(dot(560 + i * 13, 332, 3)), (16, 17, 19))
    # Direction buttons.
    cx, cy = 560 - 348, 232
    c.put(c.mask(dot(cx, cy, 92)), (214, 218, 221), 10, light=0.7, inset=True)
    for dx, dy in ((0, -1), (1, 0), (0, 1), (-1, 0)):
        def key(d, dx=dx, dy=dy):
            p = [(-23, -76), (23, -76), (23, -36), (0, -12), (-23, -36)]
            pts = []
            for x, y in p:
                if dy == -1: a, b = x, y
                elif dy == 1: a, b = -x, -y
                elif dx == 1: a, b = -y, x
                else: a, b = y, -x
                pts.append(((cx + a) * S, (cy + b) * S))
            d.polygon(pts, 255)
        m = c.mask(key).filter(ImageFilter.GaussianBlur(5 * S)).point(lambda v: 255 if v > 118 else 0).filter(ImageFilter.GaussianBlur(0.7 * S))
        c.shadow(m, 0, 4, 4, 0.45)
        c.put(m, (150, 156, 162), 8, gloss=0.25)
    # The four signs.
    cx = 560 + 348
    for dx, dy, col, sign in ((0, -1, (38, 178, 148), 't'), (1, 0, (226, 74, 76), 'o'), (0, 1, (92, 132, 214), 'x'), (-1, 0, (208, 104, 168), 's')):
        x, y = cx + dx * 60, cy + dy * 60
        b = c.mask(dot(x, y, 35))
        c.shadow(b, 0, 4, 5, 0.45)
        c.put(b, (222, 226, 229), 10, gloss=0.25)

        def mark(d):
            w = 6 * S
            if sign == 'o':
                d.ellipse([(x - 17) * S, (y - 17) * S, (x + 17) * S, (y + 17) * S], outline=255, width=w)
            elif sign == 's':
                d.rectangle([(x - 15) * S, (y - 15) * S, (x + 15) * S, (y + 15) * S], outline=255, width=w)
            elif sign == 'x':
                for q in (1, -1):
                    d.line([(x - 14) * S, (y - 14 * q) * S, (x + 14) * S, (y + 14 * q) * S], 255, w + 2)
            else:
                p = [((x + a) * S, (y + e) * S) for a, e in ((0, -18), (17, 12), (-17, 12))]
                d.line(p + p[:2], 255, w, joint='curve')
        c.put(c.mask(mark), col)
    c.save(path)


def keyboard(path):
    c = Canvas()
    deck = c.mask(box(14, 150, 820, 530, 26))
    c.put(deck, (214, 218, 221), 14, gloss=0.12, shade=ramp(1.05, 0.88))
    c.put(c.mask(box(34, 170, 800, 510, 14)), (120, 126, 132), 8, light=0.8, inset=True)
    x0, y0, u, g = 42, 178, 50.0, 6
    rows = [[1] * 13 + [2.04],
            [1.5] + [1] * 12 + [1.54],
            [1.8] + [1] * 11 + [2.24],
            [2.3] + [1] * 10 + [2.74],
            [1.3, 1.3, 1.3, 6.6, 1.3, 1.6, 1.64]]
    gold = {(1, 2), (2, 1), (2, 2), (2, 3)}         # W, A, S, D
    face = {(2, 7), (2, 8), (1, 7), (1, 8)}         # J, K, U, I
    letters = {(1, 2): 'W', (2, 1): 'A', (2, 2): 'S', (2, 3): 'D', (2, 7): 'J', (2, 8): 'K', (1, 7): 'U', (1, 8): 'I'}
    kh = 64
    total = 750.0
    font = None
    for name in ('arialbd.ttf', 'DejaVuSans-Bold.ttf'):
        try:
            font = ImageFont.truetype(name, 30 * S)
            break
        except OSError:
            pass
    for r, row in enumerate(rows):
        scale = total / sum(row)
        x = x0
        for k, w in enumerate(row):
            px = w * scale
            q = (r, k)
            col = (222, 164, 60) if q in gold else (112, 146, 196) if q in face else (236, 239, 241)
            m = c.mask(box(x, y0 + r * 65.5, x + px - g, y0 + r * 65.5 + kh - g, 9))
            c.shadow(m, 0, 4, 3, 0.5)
            c.put(m, tuple(int(v * 0.86) for v in col), 5)
            top = c.mask(box(x + 5, y0 + r * 65.5 + 2, x + px - g - 5, y0 + r * 65.5 + kh - g - 10, 7))
            c.put(top, col, 4, gloss=0.10)
            if q in letters and font:
                tx, ty = (x + (px - g) / 2) * S, (y0 + r * 65.5 + (kh - g - 8) / 2) * S
                c.put(c.mask(lambda d: d.text((tx, ty), letters[q], 255, font, 'mm')), (40, 34, 26) if q in gold else (24, 32, 46))
            x += px
    # The mouse, its cable going up.
    cable = c.mask(lambda d: d.line(smooth([(968, 230), (966, 170), (990, 110), (960, 60), (900, 40), (780, 70), (700, 150)], 24)[:24 * 5], 255, 9 * S, joint='curve'))
    c.put(cable, (92, 97, 103), 4)
    body = c.mask(lambda d: d.polygon(smooth([(968, 212), (1038, 232), (1072, 310), (1074, 420), (1040, 520), (968, 552), (896, 520), (862, 420), (864, 310), (898, 232)]), 255))
    c.put(body, WHITE, 36, gloss=0.14, shade=ramp(1.0, 0.92))
    c.put(c.mask(lambda d: (d.line([968 * S, 214 * S, 968 * S, 356 * S], 255, 5 * S),
                            d.line(smooth([(866, 346), (920, 360), (968, 363), (1016, 360), (1070, 346)], 16)[:16 * 4], 255, 5 * S))), (120, 126, 132))
    c.put(c.mask(box(948, 250, 988, 330, 20)), (30, 32, 36), 4)
    c.put(c.mask(box(955, 258, 981, 322, 12)), (104, 110, 117), 7, gloss=0.3)
    c.save(path)


def light(path, player, keys):
    """The player's light: 64x64 in the game, the first or second quarter lit."""
    global W, H, S
    was = W, H, S
    W, H, S = 256, 256, 4
    c = Canvas()
    c.put(c.mask(dot(128, 128, 93)), (18, 19, 21), 6, gloss=0.15)
    for q in range(4):               # upper left, upper right, lower right, lower left
        def arc(d, q=q):
            a = 180 + 90 * q
            d.pieslice([(128 - 85) * S, (128 - 85) * S, (128 + 85) * S, (128 + 85) * S], a + 7, a + 83, 255)
            d.ellipse([(128 - 60) * S, (128 - 60) * S, (128 + 60) * S, (128 + 60) * S], 0)
        m = c.mask(arc)
        if q == player:
            a = np.asarray(m, np.float32) / 255
            halo = blur(a, 11 * S) * (c.a > 0.5)
            c.rgb = np.clip(c.rgb + halo[..., None] * np.array((60, 170, 20), np.float32) / 255, 0, 1)
            c.put(m, (120, 226, 44), 7, light=0.8, gloss=0.35)
            core = blur(a, 5 * S) * a
            c.rgb = np.clip(c.rgb + (np.clip(core - 0.55, 0, 1) * 1.1)[..., None] * np.array((0.7, 0.8, 0.4), np.float32), 0, 1)
        else:
            c.put(m, (72, 75, 79), 7, gloss=0.12)
    ball = c.mask(dot(128, 128, 53))
    c.put(ball, (206, 210, 214), 24, gloss=0.30, shade=ramp(1.08, 0.80))
    if keys:
        def sign(d):
            d.rounded_rectangle([89 * S, 105 * S, 167 * S, 153 * S], 9 * S, 255)
            for y, xs in ((112, (96, 110, 124, 138, 152)), (125, (96, 110, 124, 138, 152))):
                for x in xs:
                    d.rounded_rectangle([x * S, y * S, (x + 9) * S, (y + 8) * S], 2 * S, 0)
            d.rounded_rectangle([108 * S, 138 * S, 148 * S, 146 * S], 2 * S, 0)
    else:
        def sign(d):
            half = [(0, 105), (18, 105), (24, 102), (32, 103), (38, 112), (42, 130), (41, 147), (35, 152), (28, 147), (20, 137), (0, 137)]
            pts = [(128 + x, y) for x, y in half] + [(128 - x, y) for x, y in reversed(half[1:-1])]
            d.polygon(smooth(pts), 255)
            d.rectangle([(106 - 9) * S, (119 - 3) * S, (106 + 9) * S, (119 + 3) * S], 0)
            d.rectangle([(106 - 3) * S, (119 - 9) * S, (106 + 3) * S, (119 + 9) * S], 0)
            for x, y in ((150, 112), (157, 119), (150, 126), (143, 119)):
                d.ellipse([(x - 3.4) * S, (y - 3.4) * S, (x + 3.4) * S, (y + 3.4) * S], 0)
    m = c.mask(sign)
    lit = Image.fromarray(np.roll(np.asarray(m), 2 * S, 0))
    c.put(lit, (250, 251, 252), alpha=0.65)     # cut into the metal: a bright lower edge
    c.put(m, (42, 46, 52), 5, light=0.5, inset=True)
    c.save(path)
    W, H, S = was


if __name__ == '__main__':
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..', 'launcher', 'art_side')
    pad(os.path.join(out, 'side_playstation.png'))
    keyboard(os.path.join(out, 'side_keyboard.png'))
    for n in (1, 2):
        light(os.path.join(out, f'side_light{n}.png'), n - 1, False)
        light(os.path.join(out, f'side_light{n}_keyboard.png'), n - 1, True)
