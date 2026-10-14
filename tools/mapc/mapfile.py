#!/usr/bin/env python3
"""Read brush maps from level editors: Quake/Valve 220 .map (TrenchBroom, J.A.C.K., Hammer's
"Export to .map") and Hammer .vmf. Brushes become convex polyhedra (lists of faces with their
polygon, texture name and texture axes).

Entities come back as dicts of key/values plus a list of brushes; the classname tells the compiler
what to do with them (worldspawn and func_detail/func_group: world geometry; anything else: an
entity record, see fgd.py).
"""
import math, re

EPS = 1e-4


def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def add(a, b): return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def mul(a, s): return (a[0] * s, a[1] * s, a[2] * s)
def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def length(a): return math.sqrt(dot(a, a))
def norm(a):
    l = length(a)
    return (a[0] / l, a[1] / l, a[2] / l) if l > 0 else a


class Face:
    """One brush side: plane (n, d) with n pointing out of the brush, texture and its axes."""
    def __init__(self, p0, p1, p2, texture, uaxis, vaxis, rot=0.0, sx=1.0, sy=1.0):
        # Quake winding: the three points are clockwise seen from outside -> n = (p2-p0) x (p1-p0)
        self.normal = norm(cross(sub(p2, p0), sub(p1, p0)))
        self.dist = dot(self.normal, p0)
        self.texture = texture
        self.uaxis, self.vaxis = uaxis, vaxis  # (x, y, z, offset), already divided by the scale
        self.rot, self.sx, self.sy = rot, sx, sy
        self.points = []  # polygon, counter-clockwise seen from outside

    def uv(self, p, tw, th):
        u = (dot(p, self.uaxis[:3]) + self.uaxis[3]) / tw
        v = (dot(p, self.vaxis[:3]) + self.vaxis[3]) / th
        return u, v


def quake_axes(normal):
    """Standard (non-Valve) .map texture axes: the closest of the six base planes."""
    base = [((0, 0, 1), (1, 0, 0), (0, -1, 0)), ((0, 0, -1), (1, 0, 0), (0, -1, 0)),
            ((1, 0, 0), (0, 1, 0), (0, 0, -1)), ((-1, 0, 0), (0, 1, 0), (0, 0, -1)),
            ((0, 1, 0), (1, 0, 0), (0, 0, -1)), ((0, -1, 0), (1, 0, 0), (0, 0, -1))]
    best = max(base, key=lambda b: dot(b[0], normal))
    return best[1], best[2]


class Brush:
    def __init__(self, faces):
        self.faces = faces

    def build(self):
        """Clip a huge box by every plane; each face keeps the polygon on its plane."""
        for f in self.faces:
            n = f.normal
            # a big quad on the plane
            up = (0, 0, 1) if abs(n[2]) < 0.9 else (1, 0, 0)
            r = norm(cross(up, n))
            u = cross(n, r)
            c = mul(n, f.dist)
            s = 1e6
            poly = [add(c, add(mul(r, -s), mul(u, -s))), add(c, add(mul(r, s), mul(u, -s))),
                    add(c, add(mul(r, s), mul(u, s))), add(c, add(mul(r, -s), mul(u, s)))]
            if dot(cross(sub(poly[1], poly[0]), sub(poly[2], poly[0])), n) < 0:
                poly.reverse()
            for g in self.faces:
                if g is f:
                    continue
                poly = clip(poly, g.normal, g.dist)
                if not poly:
                    break
            f.points = dedupe(poly)
        self.faces = [f for f in self.faces if len(f.points) >= 3]
        return self

    def bounds(self):
        pts = [p for f in self.faces for p in f.points]
        return (tuple(min(p[i] for p in pts) for i in range(3)), tuple(max(p[i] for p in pts) for i in range(3)))


def clip(poly, n, d):
    """Keep the part of the polygon behind the plane (dot(n, p) <= d)."""
    out = []
    for i in range(len(poly)):
        a, b = poly[i], poly[(i + 1) % len(poly)]
        da, db = dot(n, a) - d, dot(n, b) - d
        if da <= EPS:
            out.append(a)
        if (da < -EPS and db > EPS) or (da > EPS and db < -EPS):
            t = da / (da - db)
            out.append(add(a, mul(sub(b, a), t)))
    return out


def dedupe(poly):
    out = []
    for p in poly:
        p = tuple(round(x * 1024) / 1024 for x in p)  # snap to 1/1024: shared corners match exactly
        if not out or length(sub(p, out[-1])) > 1e-3:
            out.append(p)
    while len(out) > 1 and length(sub(out[0], out[-1])) <= 1e-3:
        out.pop()
    return out


class Entity:
    def __init__(self):
        self.props, self.brushes = {}, []

    @property
    def classname(self):
        return self.props.get('classname', '')

    def origin(self):
        return tuple(float(x) for x in self.props.get('origin', '0 0 0').split()[:3])


# ---------------------------------------------------------------- .map

_tok = re.compile(r'"[^"]*"|//[^\n]*|[{}()\[\]]|[^\s{}()\[\]"]+')


def tokens(text):
    for m in _tok.finditer(text):
        t = m.group()
        if t.startswith('//'):
            continue
        yield t


def read_map(text):
    toks = list(tokens(text))
    i = 0
    ents = []

    def num():
        nonlocal i
        v = float(toks[i]); i += 1
        return v

    while i < len(toks):
        if toks[i] != '{':
            raise ValueError('expected { at token %d (%r)' % (i, toks[i]))
        i += 1
        e = Entity()
        while toks[i] != '}':
            if toks[i] == '{':  # brush
                i += 1
                if toks[i] in ('brushDef', 'brushDef3', 'patchDef2'):
                    raise ValueError('%s brushes are not supported (save as Valve 220 or Standard)' % toks[i])
                faces = []
                while toks[i] != '}':
                    pts = []
                    for _ in range(3):
                        assert toks[i] == '('; i += 1
                        pts.append((num(), num(), num()))
                        assert toks[i] == ')'; i += 1
                    tex = toks[i].strip('"'); i += 1
                    if toks[i] == '[':  # Valve 220: [ ux uy uz uoff ] [ vx vy vz voff ] rot sx sy
                        i += 1
                        ua = (num(), num(), num(), num()); assert toks[i] == ']'; i += 1
                        assert toks[i] == '['; i += 1
                        va = (num(), num(), num(), num()); assert toks[i] == ']'; i += 1
                        rot, sx, sy = num(), num(), num()
                        sx, sy = sx or 1, sy or 1
                        f = Face(pts[0], pts[1], pts[2], tex, (ua[0] / sx, ua[1] / sx, ua[2] / sx, ua[3]),
                                 (va[0] / sy, va[1] / sy, va[2] / sy, va[3]), rot, sx, sy)
                    else:  # standard: xoff yoff rot sx sy
                        xo, yo, rot, sx, sy = num(), num(), num(), num(), num()
                        sx, sy = sx or 1, sy or 1
                        f = Face(pts[0], pts[1], pts[2], tex, (0, 0, 0, 0), (0, 0, 0, 0), rot, sx, sy)
                        u, v = quake_axes(f.normal)
                        a = math.radians(rot)
                        c, s = math.cos(a), math.sin(a)
                        u2 = tuple(u[k] * c - v[k] * s for k in range(3))
                        v2 = tuple(u[k] * s + v[k] * c for k in range(3))
                        f.uaxis = (u2[0] / sx, u2[1] / sx, u2[2] / sx, xo)
                        f.vaxis = (v2[0] / sy, v2[1] / sy, v2[2] / sy, yo)
                    # Quake 3 style extra flags (content, surface, value) on the same line
                    while i < len(toks) and toks[i] not in ('(', '}') and re.match(r'^-?\d+(\.\d+)?$', toks[i]):
                        i += 1
                    faces.append(f)
                i += 1
                e.brushes.append(Brush(faces).build())
            else:
                k = toks[i].strip('"'); v = toks[i + 1].strip('"'); i += 2
                e.props[k] = v
        i += 1
        ents.append(e)
    return ents


# ---------------------------------------------------------------- .vmf (Hammer)

def read_kv(text):
    """Valve KeyValues -> nested [(key, value or list)]."""
    toks = re.findall(r'"[^"]*"|[{}]|[^\s{}"]+', re.sub(r'//[^\n]*', '', text))
    pos = 0

    def block():
        nonlocal pos
        out = []
        while pos < len(toks) and toks[pos] != '}':
            k = toks[pos].strip('"'); pos += 1
            if toks[pos] == '{':
                pos += 1
                out.append((k, block()))
                pos += 1
            else:
                out.append((k, toks[pos].strip('"'))); pos += 1
        return out
    return block()


def read_vmf(text):
    kv = read_kv(text)
    ents = []

    def solids(node):
        out = []
        for k, v in node:
            if k == 'solid' and isinstance(v, list):
                faces = []
                for k2, side in v:
                    if k2 != 'side':
                        continue
                    d = dict((a, b) for a, b in side if not isinstance(b, list))
                    pts = [tuple(float(x) for x in m.split()) for m in re.findall(r'\(([^)]*)\)', d['plane'])]
                    ua = [float(x) for x in re.findall(r'-?[\d.e+-]+', d['uaxis'])]
                    va = [float(x) for x in re.findall(r'-?[\d.e+-]+', d['vaxis'])]
                    su, sv = ua[4] or 1, va[4] or 1
                    faces.append(Face(pts[0], pts[1], pts[2], d.get('material', ''),
                                      (ua[0] / su, ua[1] / su, ua[2] / su, ua[3]),
                                      (va[0] / sv, va[1] / sv, va[2] / sv, va[3]), float(d.get('rotation', 0)), su, sv))
                out.append(Brush(faces).build())
        return out

    for k, v in kv:
        if k in ('world', 'entity') and isinstance(v, list):
            e = Entity()
            for a, b in v:
                if not isinstance(b, list):
                    e.props[a] = b
            e.brushes = solids(v)
            ents.append(e)
    return ents


def load(path):
    text = open(path, encoding='latin1').read()
    return read_vmf(text) if path.lower().endswith('.vmf') else read_map(text)
