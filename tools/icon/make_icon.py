#!/usr/bin/env python3
"""Draws ptlefix's icon (an explorer's compass rose on a parchment tile, Journal theme colours)
and writes src/res/ptlefix.ico (16..256 px). Drawn at 1024 px and downsampled per size."""
import math, os, sys
from PIL import Image, ImageDraw, ImageFilter

INK = (74, 34, 14)        # dark brown, as the Journal theme's text
RED = (143, 46, 28)       # the theme's accent red
PAPER = (236, 220, 182)
PAPER_DARK = (205, 178, 128)
GOLD = (196, 146, 58)

def tile(n):
    im = Image.new('RGBA', (n, n), (0, 0, 0, 0))
    r = n * 0.18
    # parchment with a soft radial darkening toward the edges
    paper = Image.new('RGBA', (n, n))
    px = paper.load()
    c = (n - 1) / 2
    for y in range(n):
        for x in range(n):
            d = min(1.0, math.hypot(x - c, y - c) / (n * 0.68))
            t = d ** 2.2
            px[x, y] = tuple(int(PAPER[i] * (1 - t) + PAPER_DARK[i] * t) for i in range(3)) + (255,)
    mask = Image.new('L', (n, n), 0)
    ImageDraw.Draw(mask).rounded_rectangle([n * 0.03, n * 0.03, n * 0.97, n * 0.97], r, fill=255)
    im.paste(paper, (0, 0), mask)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([n * 0.03, n * 0.03, n * 0.97, n * 0.97], r, outline=INK, width=int(n * 0.035))
    return im

def star(d, cx, cy, R, r, rot, fill_a, fill_b, points=4):
    # each point is split in two halves (light/dark) like a printed compass rose
    for k in range(points):
        a = rot + k * 2 * math.pi / points
        tip = (cx + R * math.cos(a), cy + R * math.sin(a))
        l = (cx + r * math.cos(a - math.pi / points), cy + r * math.sin(a - math.pi / points))
        rr = (cx + r * math.cos(a + math.pi / points), cy + r * math.sin(a + math.pi / points))
        d.polygon([(cx, cy), l, tip], fill=fill_a)
        d.polygon([(cx, cy), tip, rr], fill=fill_b)

def icon(n=1024):
    im = tile(n)
    d = ImageDraw.Draw(im)
    cx = cy = n / 2
    w = int(n * 0.022)
    d.ellipse([cx - n * 0.36, cy - n * 0.36, cx + n * 0.36, cy + n * 0.36], outline=INK, width=w)
    d.ellipse([cx - n * 0.30, cy - n * 0.30, cx + n * 0.30, cy + n * 0.30], outline=GOLD, width=int(w * 0.7))
    for k in range(32):  # tick marks
        a = k * 2 * math.pi / 32
        r0 = n * (0.315 if k % 4 else 0.29)
        d.line([(cx + r0 * math.cos(a), cy + r0 * math.sin(a)),
                (cx + n * 0.355 * math.cos(a), cy + n * 0.355 * math.sin(a))], fill=INK, width=max(1, int(w * 0.5)))
    star(d, cx, cy, n * 0.30, n * 0.07, math.pi / 4 - math.pi / 2, PAPER_DARK, INK)  # diagonal points
    star(d, cx, cy, n * 0.43, n * 0.10, -math.pi / 2, RED, INK)                      # N/E/S/W
    d.ellipse([cx - n * 0.045, cy - n * 0.045, cx + n * 0.045, cy + n * 0.045], fill=GOLD, outline=INK, width=int(w * 0.6))
    return im

def main(out):
    big = icon()
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    imgs = []
    for s in sizes:
        im = big.resize((s, s), Image.LANCZOS)
        if s <= 32:
            im = im.filter(ImageFilter.UnsharpMask(radius=0.6, percent=60, threshold=0))
        imgs.append(im)
    imgs[-1].save(out, format='ICO', sizes=[(s, s) for s in sizes], append_images=imgs[:-1])
    big.resize((256, 256), Image.LANCZOS).save(os.path.splitext(out)[0] + '_preview.png')
    print('wrote', out)

if __name__ == '__main__':
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    main(sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, 'src', 'res', 'ptlefix.ico'))
