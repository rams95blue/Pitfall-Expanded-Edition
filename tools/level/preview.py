#!/usr/bin/env python3
"""Quick look at a model without the game: render it (render meshes, or the collision polygons) to a
PNG with flat shading, painter's algorithm, from a chosen direction.

usage: preview.py <model.bin> <out.png> [--collision] [--yaw 35] [--pitch 30] [--size 1024]
"""
import argparse, math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from PIL import Image, ImageDraw
import model as M


def polys_of(m, collision):
    out = []  # (points, colour key)
    if collision:
        V = m.global_vertices()
        for oct, surf, _ in m.colmeshes:
            if not oct:
                continue
            for off, vs in oct.polygons():
                sh = next((h for last, first, h in surf if first <= off <= last), 0)
                out.append(([V[i] for i in vs], sh))
    else:
        for node, prims in m.groups:
            for p in prims:
                for b in p.batches:
                    for t in b.triangles():
                        out.append(([b.pos[i] for i in t], p.shader))
    return out


def render(m, path, collision=False, yaw=35, pitch=30, size=1024):
    polys = polys_of(m, collision)
    y, p = math.radians(yaw), math.radians(pitch)
    # camera looking at the model from (yaw, pitch); z up
    fwd = (-math.cos(p) * math.cos(y), -math.cos(p) * math.sin(y), -math.sin(p))
    right = (-math.sin(y), math.cos(y), 0)
    up = (fwd[1] * right[2] - fwd[2] * right[1], fwd[2] * right[0] - fwd[0] * right[2], fwd[0] * right[1] - fwd[1] * right[0])
    up = tuple(-c for c in up)
    dot = lambda a, b: a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
    pts = [q for ps, _ in polys for q in ps]
    xs = [dot(q, right) for q in pts]
    ys = [dot(q, up) for q in pts]
    x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
    s = (size - 20) / max(x1 - x0, y1 - y0, 1e-6)
    img = Image.new('RGB', (size, size), (24, 26, 30))
    d = ImageDraw.Draw(img)
    light = (0.3, 0.5, 0.8)
    ll = math.sqrt(dot(light, light))
    light = tuple(c / ll for c in light)
    items = []
    for ps, key in polys:
        a, b, c = ps[0], ps[1], ps[2]
        u = [b[k] - a[k] for k in range(3)]
        w = [c[k] - a[k] for k in range(3)]
        n = (u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0])
        nl = math.sqrt(dot(n, n))
        if nl == 0:
            continue
        n = tuple(x / nl for x in n)
        facing = dot(n, fwd) < 0
        depth = sum(dot(q, fwd) for q in ps) / len(ps)
        h = (key * 2654435761) & 0xFFFFFF
        base = ((h >> 16 & 255) * 0.5 + 100, (h >> 8 & 255) * 0.5 + 100, (h & 255) * 0.5 + 100)
        k = 0.35 + 0.65 * max(0.0, dot(n, light)) if facing else 0.15  # back faces dark
        col = tuple(int(min(255, ch * k)) for ch in base)
        scr = [(10 + (dot(q, right) - x0) * s, size - 10 - (dot(q, up) - y0) * s) for q in ps]
        items.append((depth, scr, col, [dot(q, fwd) for q in ps]))
    # z-buffer: fill each polygon (fan) per pixel
    import numpy as np
    zb = np.full((size, size), np.inf)
    cb = np.zeros((size, size, 3), np.uint8)
    cb[:] = (24, 26, 30)
    for depth_unused, scr, col, dep in items:
        for i in range(1, len(scr) - 1):
            tri = [scr[0], scr[i], scr[i + 1]]
            dz = [dep[0], dep[i], dep[i + 1]]
            xs_ = [p[0] for p in tri]; ys_ = [p[1] for p in tri]
            bx0, bx1 = max(0, int(min(xs_))), min(size - 1, int(max(xs_)) + 1)
            by0, by1 = max(0, int(min(ys_))), min(size - 1, int(max(ys_)) + 1)
            if bx0 > bx1 or by0 > by1:
                continue
            X, Y = np.meshgrid(np.arange(bx0, bx1 + 1) + 0.5, np.arange(by0, by1 + 1) + 0.5)
            (x0_, y0_), (x1_, y1_), (x2_, y2_) = tri
            den = (y1_ - y2_) * (x0_ - x2_) + (x2_ - x1_) * (y0_ - y2_)
            if abs(den) < 1e-9:
                continue
            l0 = ((y1_ - y2_) * (X - x2_) + (x2_ - x1_) * (Y - y2_)) / den
            l1 = ((y2_ - y0_) * (X - x2_) + (x0_ - x2_) * (Y - y2_)) / den
            l2 = 1 - l0 - l1
            inside = (l0 >= -1e-6) & (l1 >= -1e-6) & (l2 >= -1e-6)
            z = l0 * dz[0] + l1 * dz[1] + l2 * dz[2]
            sub = zb[by0:by1 + 1, bx0:bx1 + 1]
            m = inside & (z < sub)
            sub[m] = z[m]
            cb[by0:by1 + 1, bx0:bx1 + 1][m] = col
    img = Image.fromarray(cb)
    img.save(path)
    return len(items)


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('model')
    ap.add_argument('out')
    ap.add_argument('--collision', action='store_true')
    ap.add_argument('--yaw', type=float, default=35)
    ap.add_argument('--pitch', type=float, default=30)
    ap.add_argument('--size', type=int, default=1024)
    a = ap.parse_args()
    m = M.Model(open(a.model, 'rb').read())
    print(render(m, a.out, a.collision, a.yaw, a.pitch, a.size), 'polygons')
