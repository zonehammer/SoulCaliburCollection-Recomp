#!/usr/bin/env python3
"""Makes the pictures behind the launcher and the F1 menu (launcher/art).

Nothing here comes from the games: the shades and the blade are worked out here, after what the games'
own menus look like. The page is the project's own artwork (docs/banner.png). The letters are drawn
when the program runs (launcher/gameart.h).

Only needed to change them: python tools/make_menu_art.py [the artwork, 16:9]
Needs numpy and Pillow.
"""
import os, sys
import numpy as np
from PIL import Image, ImageFilter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'launcher', 'art')
ART = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'docs', 'banner.png')


def noise(w, h, cell, seed, octaves=4):
    """0..1, soft."""
    r = np.random.default_rng(seed); out = np.zeros((h, w)); total = 0
    for o in range(octaves):
        c = max(1, cell / 2 ** o)
        g = (r.random((int(h / c) + 3, int(w / c) + 3)) * 255).astype(np.uint8)
        out += np.asarray(Image.fromarray(g).resize((w, h), Image.BICUBIC), float) / 255 * 0.55 ** o; total += 0.55 ** o
    return out / total


def smooth(a, lo, hi):
    t = np.clip((a - lo) / (hi - lo), 0, 1); return t * t * (3 - 2 * t)


def grid(w, h):
    y, x = np.mgrid[0:h, 0:w].astype(float); return (x + 0.5) / w, (y + 0.5) / h


def white(alpha, name):
    a = np.full(alpha.shape + (4,), 255, np.uint8); a[..., 3] = np.clip(alpha, 0, 1) * 255
    Image.fromarray(a).save(os.path.join(OUT, name), optimize=True)


def smoke(alpha, name, ink=(17, 16, 16)):
    a = np.zeros(alpha.shape + (4,), np.uint8); a[..., :3] = ink; a[..., 3] = np.clip(alpha, 0, 1) * 255
    Image.fromarray(a).save(os.path.join(OUT, name), optimize=True)


def main():
    os.makedirs(OUT, exist_ok=True)
    w, h = 1920, 1080
    art = Image.open(ART).convert('RGB').resize((w, h), Image.LANCZOS)
    x, y = grid(w, h); n = noise(w, h, 260, 3) - 0.5
    def save(picture, name): Image.fromarray(np.clip(picture, 0, 255).astype(np.uint8)).save(os.path.join(OUT, name), quality=91)
    # The first page: the artwork, darker where the sections (top) and the two games (foot) are.
    a = 1 - (1 - (1 - smooth(y, 0.03, 0.13)) * 0.88) * (1 - smooth(y + n * 0.04, 0.60, 0.80) * 0.86)
    ink = np.array([9, 10, 16.0])
    save(np.asarray(art, float) * (1 - a[..., None]) + ink * a[..., None], 'home.jpg')
    # The options' pages: out of focus and dark, still ember at the left and ice at the right.
    soft = np.asarray(art.filter(ImageFilter.GaussianBlur(26)), float)
    middle = smooth(x, 0.10, 0.24) * (1 - smooth(x, 0.76, 0.90))
    a = np.clip(0.50 + middle * 0.30 + (1 - smooth(y, 0.03, 0.13)) * 0.30 + smooth(y, 0.80, 0.95) * 0.22, 0, 0.95)
    save(soft * (1 - a[..., None]) + ink * a[..., None], 'page.jpg')

    # Over the running game for the F1 menu: dark behind the options in the middle, bands at the top and foot.
    w, h = 960, 540; x, y = grid(w, h)
    middle = smooth(x, 0.06, 0.22) * (1 - smooth(x, 0.78, 0.94)) * 0.80
    top = (1 - smooth(y, 0.08, 0.16)) * 0.92; foot = smooth(y, 0.76, 0.86) * 0.92
    smoke(np.maximum(1 - (1 - middle) * (1 - top) * (1 - foot), 0.34), 'menu.png', (8, 9, 14))

    # A pop-up's box: cut corners and a thin bright edge inside.
    w, h = 512, 384; px, py = np.mgrid[0:h, 0:w][1] + 0.5, np.mgrid[0:h, 0:w][0] + 0.5
    fx, fy = np.minimum(px, w - px), np.minimum(py, h - py)
    d = np.minimum(np.minimum(fx, fy), (fx + fy - 34) / 1.414) - 6
    box = np.zeros((h, w, 4)); line = smooth(d, 5, 6.5) * (1 - smooth(d, 7.5, 9)) * 0.75
    box[..., :3] = np.array([13, 14, 21]) * (1 - line[..., None]) + np.array([196, 170, 118]) * line[..., None]
    box[..., 3] = smooth(d, 0, 1.6) * 0.96 * 255
    Image.fromarray(box.astype(np.uint8)).save(os.path.join(OUT, 'box.png'), optimize=True)

    # The chosen line: a blade. Its point is at the right, its edge is bright, and it fades out at the left.
    # White: coloured when drawn. soul.png is the same in ember and ice, for the launcher.
    w, h = 768, 64; x, y = grid(w, h); v = np.abs(y - 0.5) * 2
    tip = np.clip((1 - x) * w / (h * 0.9), 0, 1)
    shape = smooth(tip - v, -0.01, 0.05) * smooth(1 - v, 0.0, 0.05)
    ridge = 0.80 + 0.20 * (y < 0.5) - 0.22 * smooth(y, 0.5, 1.0)
    fade = np.clip(x / 0.35, 0, 1) ** 0.8
    white(shape * ridge * fade * 0.96, 'stroke.png')
    soul = np.zeros((h, w, 4)); t = smooth(x, 0.10, 0.92)[..., None]
    body = np.array([176, 62, 14]) * (1 - t) + np.array([28, 92, 178]) * t
    shine = np.array([255, 190, 96]) * (1 - t) + np.array([170, 220, 255]) * t
    edge = (np.exp(-((y - 0.5) * h / 1.4) ** 2) * 0.30 + (1 - smooth(tip - v, 0.02, 0.12)) * 0.75)[..., None]
    soul[..., :3] = np.clip((body * (1 - edge) + shine * edge) * (0.82 + 0.18 * ridge[..., None]), 0, 255)
    soul[..., 3] = shape * fade * 245
    Image.fromarray(soul.astype(np.uint8)).save(os.path.join(OUT, 'soul.png'), optimize=True)

    # A button's plate: cut corners, lit from above. White as well.
    w, h = 384, 72; px, py = np.mgrid[0:h, 0:w][1] + 0.5, np.mgrid[0:h, 0:w][0] + 0.5
    fx, fy = np.minimum(px, w - px), np.minimum(py, h - py)
    d = np.minimum(np.minimum(fx, fy), (fx + fy - 18) / 1.414)
    white(smooth(d, 0.2, 1.8) * np.where(d < 4, 1.0, 0.80 - 0.18 * py / h), 'bar.png')


main()
