#!/usr/bin/env python3
"""Merge new geometry into a game level's world model, in place: the first prototype of the Map
Editor's "Build into the level" (src/mapcore/compile.cpp MergeIntoLevel). It rebuilds the collision
octree, which works for the gym but not for big levels (the rebuilt tree overflows its 16-bit numbers
or comes out unlike the game's, and a04 quit after loading); the C++ version adds the new polygons to
the level's own tree instead.

The level file is left as it is except for float fields: the new prims go at the end of one
existing model group (the one whose EIStaticSubModel box is nearest), that sub-model's box and
sphere and its bound-tree ancestors' boxes grow to hold them. The model gets the prims, a vertex
range entry after all the others (so the existing collision keeps its numbering) and a second
collision mesh (an EColOctree over the new polygons only).

usage: merge.py box <level.lvl> <model.bin> <out.lvl> <out model.bin> x y z sx sy sz [shader hex]
"""
import struct, sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from model import Model, Reader, read_mesh, build_octree, strip_from_polys, pack_normal
from storable import read_graph_inline
import levelhead


def model_layout(d):
    """byte offsets: groups [(start, nprims offset, end)], after groups, vranges, colmesh count, end"""
    r = Reader(d)
    r.raw(6); r.cstr(); r.u8(); r.f32()
    ng = r.u32()
    groups = []
    for _ in range(ng):
        s = r.p
        r.u32()
        np_off = r.p
        for _ in range(r.u32()):
            r.u32()
            flags = r.u32()
            read_mesh(r, flags)
        groups.append((s, np_off, r.p))
    after = r.p
    r.f32(4); r.f32(6); r.f32(6); r.raw(4); r.u32()
    extra_at = r.p
    if read_graph_inline(r) is not None:
        raise ValueError('world model with an extra object: not handled')
    vr_at = r.p
    n = r.u32()
    vranges = [struct.unpack_from('<5I', d, r.p + 20 * i) for i in range(n)]
    r.p += 20 * n
    cm_at = r.p
    return groups, after, vr_at, vranges, cm_at


def prim_bytes(shader, verts, polys, flags=0x2000002E):
    out = struct.pack('<III', shader, flags, 1) + b'\0' + struct.pack('<I', len(verts))
    for v in verts:
        out += struct.pack('<4f', v[0][0], v[0][1], v[0][2], 0.0)
    for v in verts:
        out += struct.pack('<2f', *v[1])
    for v in verts:
        out += bytes(v[2])
    for v in verts:
        out += struct.pack('<I', pack_normal(v[3]))
    strip = strip_from_polys(polys)
    out += struct.pack('<I', len(strip)) + struct.pack('<%dH' % len(strip), *strip) + b'\x06'
    return out


def box_prim(c, s):
    """a box (centre, size): 24 vertices, 6 quads facing out"""
    x0, y0, z0 = c[0] - s[0] / 2, c[1] - s[1] / 2, c[2] - s[2] / 2
    x1, y1, z1 = c[0] + s[0] / 2, c[1] + s[1] / 2, c[2] + s[2] / 2
    faces = [  # corners counter-clockwise seen from outside, normal
        ([(x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)], (0, 0, 1)),
        ([(x0, y1, z0), (x1, y1, z0), (x1, y0, z0), (x0, y0, z0)], (0, 0, -1)),
        ([(x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1)], (0, -1, 0)),
        ([(x1, y1, z0), (x0, y1, z0), (x0, y1, z1), (x1, y1, z1)], (0, 1, 0)),
        ([(x1, y0, z0), (x1, y1, z0), (x1, y1, z1), (x1, y0, z1)], (1, 0, 0)),
        ([(x0, y1, z0), (x0, y0, z0), (x0, y0, z1), (x0, y1, z1)], (-1, 0, 0)),
    ]
    verts, polys = [], []
    for corners, n in faces:
        base = len(verts)
        for k, p in enumerate(corners):
            uv = [(0, 0), (1, 0), (1, 1), (0, 1)][k]
            verts.append((p, (uv[0] * 2, uv[1] * 2), (128, 128, 128, 255), n))
        polys.append([base, base + 1, base + 2, base + 3])
    return verts, polys


def merge(level, model, verts, polys, shader):
    groups, after, vr_at, vranges, cm_at = model_layout(model)
    world_hash = None
    h = levelhead.Head(level)
    lo = [min(v[0][k] for v in verts) for k in range(3)]
    hi = [max(v[0][k] for v in verts) for k in range(3)]
    c = [(lo[k] + hi[k]) / 2 for k in range(3)]
    # the nearest plain sub-model of this model
    best, bd = None, 1e30
    for i, o in enumerate(h.objs):
        if o.cls != 'EIStaticSubModel' or o.f['e'] != 0xFFFFFFFF:
            continue
        b = o.f['box']
        oc = [(b[k] + b[k + 3]) / 2 for k in range(3)]
        dd = sum((oc[k] - c[k]) ** 2 for k in range(3))
        if dd < bd:
            best, bd = i, dd
    sub = h.objs[best]
    g = sub.f['group']
    print('into group %d (sub-model %d, %.1f away)' % (g, best + 1, bd ** 0.5))
    # grow the sub-model and its ancestors
    def grow(box):
        return tuple(min(box[k], lo[k]) for k in range(3)) + tuple(max(box[k + 3], hi[k]) for k in range(3))
    sub.f['box'] = grow(sub.f['box'])
    b = sub.f['box']
    sc = [(b[k] + b[k + 3]) / 2 for k in range(3)]
    sub.f['sphere'] = tuple(sc) + (max(sub.f['sphere'][3], sum((b[k + 3] - sc[k]) ** 2 for k in range(3)) ** 0.5),)
    ref = best + 1
    node = next((i for i, o in enumerate(h.objs) if o.cls == 'EBoundTreeNode' and ref in (o.f['a'], o.f['b'])), None)
    steps = 0
    while node is not None:
        h.objs[node].f['box'] = grow(h.objs[node].f['box'])
        p = h.objs[node].f['parent']
        node = p - 1 if p else None
        steps += 1
    print('%d bound-tree nodes grown' % steps)
    level2 = h.build()
    # the model
    gs, np_off, ge = groups[g]
    nprims = struct.unpack_from('<I', model, np_off)[0]
    pb = prim_bytes(shader, verts, polys)
    m = bytearray(model[:ge]) + pb + model[ge:]
    struct.pack_into('<I', m, np_off, nprims + 1)
    shift = len(pb)
    after += shift; vr_at += shift; cm_at += shift
    # bounds (sphere + 2 boxes) at `after`
    sph = struct.unpack_from('<4f', m, after)
    bb = struct.unpack_from('<6f', m, after + 16)
    nb = grow(bb)
    nc = [(nb[k] + nb[k + 3]) / 2 for k in range(3)]
    rad = max(sph[3] + sum((nc[k] - sph[k]) ** 2 for k in range(3)) ** 0.5, 0)
    struct.pack_into('<4f', m, after, *nc, rad)
    struct.pack_into('<6f', m, after + 16, *nb)
    struct.pack_into('<6f', m, after + 40, *nb)
    total = max(v[0] for v in vranges) + 1 if vranges else 0
    newvr = struct.pack('<5I', total + len(verts) - 1, total, 0, g, nprims)
    n = struct.unpack_from('<I', m, vr_at)[0]
    struct.pack_into('<I', m, vr_at, n + 1)
    m[cm_at:cm_at] = newvr
    cm_at += 20
    # collision: one octree over the model's polygons and the new ones (a second collision mesh is
    # never tested by the game: Harry fell through it)
    m = m[:cm_at]
    old = Model(model)
    allpos = [tuple(v[:3]) for v in old.global_vertices()]
    if len(allpos) != total:
        raise ValueError('vertex numbering: %d != %d' % (len(allpos), total))
    allpos += [v[0] for v in verts]
    cpolys, shaders = [], []
    tail = 0x6F697369
    for oct, surf, t in old.colmeshes:
        tail = t
        for off, idx in oct.polygons():
            sh = next((x[2] for x in surf if x[1] <= off <= x[0]), shader)
            cpolys.append(idx), shaders.append(sh)
    for p in polys:
        cpolys.append([i + total for i in p]), shaders.append(shader)
    # surfaces need the polygons of a shader together: sorted by shader (stable)
    order = sorted(range(len(cpolys)), key=lambda i: shaders[i])
    cpolys = [cpolys[i] for i in order]
    shaders = [shaders[i] for i in order]
    body, offs = build_octree(allpos, cpolys)
    surfaces, i = [], 0
    while i < len(cpolys):
        j = i
        while j + 1 < len(cpolys) and shaders[j + 1] == shaders[i]:
            j += 1
        surfaces.append((offs[j], offs[i], shaders[i]))
        i = j + 1
    col = struct.pack('<I', 1) + struct.pack('<I', 1) + struct.pack('<IHI', 0xF76B628F, 0, 0) + struct.pack('<IHI', 0x8F3D3B32, 0, 1)
    col += body + b'\xb7' + struct.pack('<I', 0)
    col += struct.pack('<I', len(surfaces)) + b''.join(struct.pack('<3I', *x) for x in surfaces) + struct.pack('<I', tail)
    m += col
    mcount = 0
    print('collision: %d polygons (%d new), %d surfaces' % (len(cpolys), len(polys), len(surfaces)))
    print('model: %d -> %d bytes, %d collision meshes' % (len(model), len(m), mcount + 1))
    return level2, bytes(m)


def main(a):
    if len(a) < 12 or a[1] != 'box':
        print(__doc__)
        return 1
    level = open(a[2], 'rb').read()
    model = open(a[3], 'rb').read()
    c = [float(x) for x in a[6:9]]
    s = [float(x) for x in a[9:12]]
    shader = int(a[12], 16) if len(a) > 12 else 0x57EC9648
    verts, polys = box_prim(c, s)
    l2, m2 = merge(level, model, verts, polys, shader)
    open(a[4], 'wb').write(l2)
    open(a[5], 'wb').write(m2)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
