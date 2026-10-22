#!/usr/bin/env python3
"""PTLE model resources (Models section of a dataset; one file per model, named by name hash).

A model file is ERModel::Read (0x622080) applied straight to the stream (no object table), so object
references inside it (0x6EB1E0) are written inline: u32 N, then a whole storable graph of N objects
(see storable.py), or u32 0 for none.

    u8[6]   resource header (zero in every file seen)
    char    name[]                       EResource::Read (0x618070), e.g. "gym", "PlaneEffector"
    u8      flag                         -> +0x6B
    f32     scale (1.0)                  -> +0x64
    u32     nGroups                      0x624120, 16-byte entries at +0x14
      groups: u32 node (0xFFFFFFFF = none; for skinned models a bone)   0x6AE8E0
              u32 nPrims
              prims (0x24 bytes in memory, 0x62D3A0):
                u32 shaderHash                     (Shaders section of the same dataset)
                mesh (0x6B8AC0):
                  u32 flags   2 = UVs, 4 = colours, 8 = normals, 0x10 = compressed (s16) positions/UVs,
                              0x20 = indexed, 0x10000000 = indices not stored, 0x20000000 = ?
                  u32 nBatches
                  a display list of opcodes (u8), ending with 6:
                    0  batch: u32 nVerts, positions (f32x4, or s16x4 if 0x10), UVs (f32x2 / s16x2),
                       colours (RGBA8), normals (u32 packed 11:11:10, x,y * 1/511, z * 1/1023),
                       weights (u8x4 / 255, only after opcode 4), indices (u32 n, u16[n]) if 0x20.
                       Drawn as an indexed TRIANGLE STRIP (0x670300 with type 1; nVerts-2 triangles).
                    1  u16 matrix palette index, u8 slot      (skinned models)
                    2  / 3  push / pop matrix (no payload), 2 also sets "skinned", 3 clears it
                    4  skinned on   5 skinned off   6 end
    f32[4]  bounding sphere                                   +0x20
    f32[6]  bounding box (min, max)                           +0x30
    f32[6]  bounding box again                                +0x48
    u8[4]   flags                                             +0x68..+0x6B
    u32     collision kind mask                               +0x6C (world maps 0x2048113F (gym, c01), 0x3008113F;
                                                              effectors 0x800; no collision 0x20000000)
    ref     skeleton/extra object (u32 0 so far)             +0x60
    collision (0x6AC4E0):
      u32 n; n x {u32 lastVertex, u32 firstVertex, u32 0, u32 group, u32 prim}
               a global vertex numbering: collision polygons index all the model's batch vertices
               one after the other, this table says which prim each range came from.
      u32 m; m x collision mesh (0x20 bytes in memory):
               ref  EColOctree (CRC 8F3D3B32, Read 0x6AEC90; queries 0x6AFC70, 0x6B01B0, 0x6B0C50):
                    u32 nb; u8 polys[nb]          polygon records (below)
                    u32 n;  u32 polyOffset[n]     leaf lists: offsets into polys
                    u32 n;  nodes: u16 child[8]   child i covers the octant x = i&4, y = i&2, z = i&1
                                                  (set = upper half); 0 = empty, < nNodes = a node,
                                                  else leaf (child - nNodes). Node 0 is the root.
                    u32 n;  leaves {u32 first, u32 count}: polyOffset[first..first+count), except
                                                  count == 1, where `first` is the polygon offset
                    f32[6]  cube (min, max) of the root node
               u32 k; k x {u32 last, u32 first, u32 shaderHash}   surface (shader) of the polygons whose
                    record offsets are in first..last (byte offsets into polys, sorted)
               u32 ?  (junk in shipped files: never used)
    polygon record (decoder 0x6B34C0): u8 stamp[2] (written at run time so a query tests a
    polygon once), u8 h = count<<3 | mode, then `count` vertex indices:
        0: u8 each   1: u16 BE, then s8 deltas   2: u24 BE, then s8 deltas
        3: u16 BE each   4: u24 BE, then s16 BE deltas   5: u24 BE each
    Polygons are planar and convex, 3 or 4 vertices (the queries decode into 4-entry buffers).

usage: model.py info <model.bin>
       model.py obj <model.bin> <out.obj> [--collision]
"""
import struct, sys

from storable import read_graph_inline


class Reader:
    def __init__(self, data, pos=0):
        self.d, self.p = data, pos

    def u8(self):
        v = self.d[self.p]
        self.p += 1
        return v

    def u16(self):
        v = struct.unpack_from('<H', self.d, self.p)[0]
        self.p += 2
        return v

    def u32(self):
        v = struct.unpack_from('<I', self.d, self.p)[0]
        self.p += 4
        return v

    def f32(self, n=1):
        v = struct.unpack_from('<%df' % n, self.d, self.p)
        self.p += 4 * n
        return v if n > 1 else v[0]

    def raw(self, n):
        v = self.d[self.p:self.p + n]
        self.p += n
        return v

    def cstr(self):
        e = self.d.index(b'\0', self.p)
        s = self.d[self.p:e].decode('latin1')
        self.p = e + 1
        return s


class Batch:
    def __init__(self):
        self.pos, self.uv, self.col, self.nrm, self.wt, self.idx = [], None, None, None, None, None
        self.skinned = False
        self.matrices = []

    def triangles(self):
        """Indices of the strip as a triangle list (degenerates dropped, winding alternated)."""
        s = self.idx if self.idx is not None else list(range(len(self.pos)))
        out = []
        for i in range(len(s) - 2):
            a, b, c = s[i], s[i + 1], s[i + 2]
            if a == b or b == c or a == c:
                continue
            out.append((a, b, c) if i % 2 == 0 else (b, a, c))
        return out


class Prim:
    def __init__(self, shader, flags):
        self.shader, self.flags, self.batches = shader, flags, []


def read_mesh(r, flags):
    nb = r.u32()
    batches, skinned, mats = [], False, []
    comp = flags & 0x10
    while True:
        op = r.u8()
        if op == 0:
            b = Batch()
            n = r.u32()
            if comp:
                b.pos = [struct.unpack_from('<3h', r.d, r.p + 8 * i) for i in range(n)]
                r.p += 8 * n
            else:
                b.pos = [struct.unpack_from('<3f', r.d, r.p + 16 * i) for i in range(n)]
                r.p += 16 * n
            if flags & 2:
                if comp:
                    b.uv = [struct.unpack_from('<2h', r.d, r.p + 4 * i) for i in range(n)]
                    r.p += 4 * n
                else:
                    b.uv = [struct.unpack_from('<2f', r.d, r.p + 8 * i) for i in range(n)]
                    r.p += 8 * n
            if flags & 4:
                b.col = [tuple(r.d[r.p + 4 * i:r.p + 4 * i + 4]) for i in range(n)]
                r.p += 4 * n
            if flags & 8:
                b.nrm = []
                for i in range(n):
                    v = struct.unpack_from('<I', r.d, r.p + 4 * i)[0]
                    x, y, z = v & 0x7FF, (v >> 11) & 0x7FF, v >> 22
                    x -= 0x800 if x & 0x400 else 0
                    y -= 0x800 if y & 0x400 else 0
                    z -= 0x400 if z & 0x200 else 0
                    b.nrm.append((x / 511.0, y / 511.0, z / 1023.0))
                r.p += 4 * n
            if skinned:
                b.wt = [tuple(c / 255.0 for c in r.d[r.p + 4 * i:r.p + 4 * i + 4]) for i in range(n)]
                r.p += 4 * n
            if flags & 0x20 and not flags & 0x10000000:
                ni = r.u32()
                b.idx = list(struct.unpack_from('<%dH' % ni, r.d, r.p))
                r.p += 2 * ni
            b.skinned, b.matrices = skinned, list(mats)
            batches.append(b)
        elif op == 1:
            mats.append((r.u16(), r.u8()))
        elif op == 2:
            skinned = True
        elif op == 3:
            skinned = False
        elif op == 4:
            skinned = True
        elif op == 5:
            skinned = False
        elif op == 6:
            break
        else:
            raise ValueError('mesh opcode %d at 0x%x' % (op, r.p - 1))
    if len(batches) != nb:
        raise ValueError('%d batches, header says %d' % (len(batches), nb))
    return batches


def decode_poly(d, o):
    """-> (vertex indices, size of the record)."""
    h = d[o + 2]
    n, mode = h >> 3, h & 7
    p = o + 3
    be16 = lambda q: d[q] << 8 | d[q + 1]
    be24 = lambda q: d[q] << 16 | d[q + 1] << 8 | d[q + 2]
    out = []
    if mode == 0:
        out = list(d[p:p + n]); p += n
    elif mode in (1, 2):
        w = 2 if mode == 1 else 3
        v = be16(p) if mode == 1 else be24(p); p += w
        out.append(v)
        for _ in range(n - 1):
            v += d[p] - (256 if d[p] & 0x80 else 0); p += 1  # signed byte deltas (movsx)
            out.append(v)
    elif mode == 3:
        for _ in range(n):
            out.append(be16(p)); p += 2
    elif mode == 4:
        v = be24(p); p += 3
        out.append(v)
        for _ in range(n - 1):
            dv = be16(p); p += 2
            v += dv - (0x10000 if dv & 0x8000 else 0)  # signed 16-bit deltas
            out.append(v)
    elif mode == 5:
        for _ in range(n):
            out.append(be24(p)); p += 3
    else:
        raise ValueError('polygon mode %d at 0x%x' % (mode, o))
    return out, p - o


class ColOctree:
    def __init__(self, r):
        nb = r.u32()
        self.polys = r.raw(nb)
        n = r.u32()
        self.leafPolys = struct.unpack_from('<%dI' % n, r.d, r.p); r.p += 4 * n
        n = r.u32()
        self.nodes = [struct.unpack_from('<4I', r.d, r.p + 16 * i) for i in range(n)]; r.p += 16 * n
        n = r.u32()
        self.leaves = [struct.unpack_from('<2I', r.d, r.p + 8 * i) for i in range(n)]; r.p += 8 * n
        self.cube = r.f32(6)

    def polygons(self):
        """[(offset, [vertex indices])] in file order."""
        out, o = [], 0
        while o < len(self.polys):
            v, sz = decode_poly(self.polys, o)
            out.append((o, v))
            o += sz
        return out


class Model:
    def __init__(self, data):
        r = Reader(data)
        self.header = r.raw(6)
        self.name = r.cstr()
        self.flag = r.u8()
        self.scale = r.f32()
        self.groups = []
        for _ in range(r.u32()):
            node = r.u32()
            prims = []
            for _ in range(r.u32()):
                shader = r.u32()
                flags = r.u32()
                p = Prim(shader, flags)
                p.batches = read_mesh(r, flags)
                prims.append(p)
            self.groups.append((node, prims))
        self.sphere = r.f32(4)
        self.bbox = r.f32(6)
        self.bbox2 = r.f32(6)
        self.flags = r.raw(4)
        self.v6c = r.u32()
        self.extra = read_graph_inline(r)
        n = r.u32()
        self.vranges = [struct.unpack_from('<5I', r.d, r.p + 20 * i) for i in range(n)]
        r.p += 20 * n
        self.colmeshes = []
        for _ in range(r.u32()):
            graph = read_graph_inline(r, {0x8F3D3B32: ColOctree})
            oct = graph.root if graph else None
            k = r.u32()
            surf = [struct.unpack_from('<3I', r.d, r.p + 12 * i) for i in range(k)]
            r.p += 12 * k
            tail = r.u32()
            self.colmeshes.append((oct, surf, tail))
        self.end = r.p
        if r.p != len(data):
            raise ValueError('%d bytes left after the model' % (len(data) - r.p))

    def global_vertices(self):
        """All batch positions in the collision numbering (vranges order)."""
        verts = []
        for last, first, _, g, pr in self.vranges:
            prim = self.groups[g][1][pr]
            vs = [v for b in prim.batches for v in b.pos]
            if len(vs) != last - first + 1 or len(verts) != first:
                raise ValueError('vertex range %d..%d does not match prim %d/%d (%d verts)' % (first, last, g, pr, len(vs)))
            verts += vs
        return verts


# ---------------------------------------------------------------- writing

def pack_normal(n):
    x = max(-1023, min(1023, int(round(n[0] * 511)))) & 0x7FF
    y = max(-1023, min(1023, int(round(n[1] * 511)))) & 0x7FF
    z = max(-511, min(511, int(round(n[2] * 1023)))) & 0x3FF
    return x | y << 11 | z << 22


def encode_poly(idx):
    if len(idx) > 4 or len(idx) < 3:
        raise ValueError('collision polygons have 3 or 4 vertices')
    if max(idx) < 0x10000:
        return bytes([0, 0, len(idx) << 3 | 3]) + b''.join(struct.pack('>H', i) for i in idx)
    return bytes([0, 0, len(idx) << 3 | 5]) + b''.join(struct.pack('>I', i)[1:] for i in idx)


def build_octree(verts, polys, max_polys=8, max_depth=8):
    """polys: [[vertex index]] (3 or 4 each). -> (EColOctree body bytes, polygon record offsets)."""
    blob, offs = bytearray(), []
    for p in polys:
        offs.append(len(blob))
        blob += encode_poly(p)
    import numpy as np
    V = np.asarray([v[:3] for v in verts], dtype=np.float64)
    bmin = np.empty((len(polys), 3)); bmax = np.empty((len(polys), 3))
    for i, p in enumerate(polys):
        q = V[p]
        bmin[i] = q.min(0); bmax[i] = q.max(0)
    lo = bmin.min(0); hi = bmax.max(0)
    size = float((hi - lo).max()) * 1.001 + 0.01
    cube = (float(lo[0]), float(lo[1]), float(lo[2]), float(lo[0]) + size, float(lo[1]) + size, float(lo[2]) + size)

    nodes, leaves, leaf_list = [], [], []

    def build(ids, mn, mx, depth):
        """-> ('node', i) or ('leaf', polys) or None"""
        if len(ids) == 0:
            return None
        if len(ids) <= max_polys or depth >= max_depth:
            return ('leaf', [int(i) for i in ids])
        ni = len(nodes)
        nodes.append([None] * 8)
        mid = (mn + mx) / 2
        bi, ba = bmin[ids], bmax[ids]
        for c in range(8):
            cmn = np.array([mid[0] if c & 4 else mn[0], mid[1] if c & 2 else mn[1], mid[2] if c & 1 else mn[2]])
            cmx = np.array([mx[0] if c & 4 else mid[0], mx[1] if c & 2 else mid[1], mx[2] if c & 1 else mid[2]])
            keep = np.all((bi <= cmx + 1e-3) & (ba >= cmn - 1e-3), axis=1)
            sub = ids[keep]
            # no progress (everything spans the split): stop here
            nodes[ni][c] = build(sub, cmn, cmx, depth + 1 if len(sub) < len(ids) else max_depth)
        return ('node', ni)

    root = build(np.arange(len(polys)), np.array(cube[:3]), np.array(cube[3:]), 0)
    if root is None or root[0] == 'leaf':  # the root must be a node
        nodes.append([root] + [None] * 7)
    for n in nodes:
        for c in range(8):
            ch = n[c]
            if ch is None:
                n[c] = 0
            elif ch[0] == 'node':
                n[c] = ch[1]
            else:
                ids = ch[1]
                if len(ids) == 1:
                    leaves.append((offs[ids[0]], 1))
                else:
                    leaves.append((len(leaf_list), len(ids)))
                    leaf_list.extend(offs[i] for i in ids)
                n[c] = len(nodes) + len(leaves) - 1  # patched below once all leaves exist
    # leaf child values are nNodes + leaf index: nNodes is final now, the index was counted in order
    k = 0
    for n in nodes:
        for c in range(8):
            if n[c] >= len(nodes):
                n[c] = len(nodes) + k
                k += 1
    if len(nodes) + len(leaves) > 0xFFFF:
        raise ValueError('octree too big (%d nodes + %d leaves)' % (len(nodes), len(leaves)))
    out = bytearray()
    out += struct.pack('<I', len(blob)) + blob
    out += struct.pack('<I', len(leaf_list)) + struct.pack('<%dI' % len(leaf_list), *leaf_list)
    out += struct.pack('<I', len(nodes)) + b''.join(struct.pack('<8H', *n) for n in nodes)
    out += struct.pack('<I', len(leaves)) + b''.join(struct.pack('<2I', *l) for l in leaves)
    out += struct.pack('<6f', *cube)
    return bytes(out), offs


def strip_from_polys(polys):
    """Convex polygons (vertex index lists, in the winding of a strip's even triangles) -> one strip:
    each polygon zigzags (p0 p1 pn-1 p2 pn-2 ...), joined by degenerate triangles so that every
    polygon starts on an even index."""
    s = []
    for p in polys:
        seq, i, j, front = [p[0]], 1, len(p) - 1, True
        while i <= j:
            if front:
                seq.append(p[i]); i += 1
            else:
                seq.append(p[j]); j -= 1
            front = not front
        if s:
            s += [s[-1], seq[0]]
            if len(s) % 2:
                s.append(seq[0])
        s += seq
    return s


class NewPrim:
    """For writing: one material, one batch. verts: [(pos, uv, rgba, normal)], polys: convex
    polygons as vertex index lists."""
    def __init__(self, shader, verts, polys, flags=0x2000002E):
        self.shader, self.verts, self.polys, self.flags = shader, verts, polys, flags


def write_model(name, groups, colpolys, surfaces, v6c=0x2048113F, tail=0x6F697369, colprims=None):
    """groups: [(node, [NewPrim])]. colpolys: [[global vertex index]] (vertices numbered prim after
    prim in group order; counter-clockwise around the outward normal, like the render strips),
    surfaces: [(lastPolyIndex, firstPolyIndex, shaderHash)] (turned into record offsets here).
    colprims: [(group, prim)] whose vertices the collision numbering covers, in order (default: all)."""
    out = bytearray(6) + name.encode('latin1') + b'\0' + struct.pack('<Bf', 0, 1.0)
    out += struct.pack('<I', len(groups))
    allpos, vr = [], []
    for gi, (node, prims) in enumerate(groups):
        out += struct.pack('<II', node, len(prims))
        for pi, p in enumerate(prims):
            if len(p.verts) > 0xFFFF:
                raise ValueError('more than 65535 vertices in one batch')
            out += struct.pack('<III', p.shader, p.flags, 1) + b'\0' + struct.pack('<I', len(p.verts))
            for v in p.verts:
                out += struct.pack('<4f', v[0][0], v[0][1], v[0][2], 0.0)
            if p.flags & 2:
                for v in p.verts:
                    out += struct.pack('<2f', *v[1])
            if p.flags & 4:
                for v in p.verts:
                    out += bytes(v[2])
            if p.flags & 8:
                for v in p.verts:
                    out += struct.pack('<I', pack_normal(v[3]))
            strip = strip_from_polys(p.polys) or [0, 0, 0]  # nothing to draw: one degenerate triangle
            out += struct.pack('<I', len(strip)) + struct.pack('<%dH' % len(strip), *strip) + b'\x06'
            if colprims is None:
                vr.append((len(allpos) + len(p.verts) - 1, len(allpos), 0, gi, pi))
                allpos += [v[0] for v in p.verts]
    if colprims is not None:
        for gi, pi in colprims:
            p = groups[gi][1][pi]
            vr.append((len(allpos) + len(p.verts) - 1, len(allpos), 0, gi, pi))
            allpos += [v[0] for v in p.verts]
    lo = [min(p[k] for p in allpos) for k in range(3)]
    hi = [max(p[k] for p in allpos) for k in range(3)]
    c = [(lo[k] + hi[k]) / 2 for k in range(3)]
    r = max(sum((p[k] - c[k]) ** 2 for k in range(3)) for p in allpos) ** 0.5
    out += struct.pack('<4f', c[0], c[1], c[2], r) + struct.pack('<6f', *lo, *hi) + struct.pack('<6f', *lo, *hi)
    out += bytes(4) + struct.pack('<I', v6c) + struct.pack('<I', 0)
    out += struct.pack('<I', len(vr)) + b''.join(struct.pack('<5I', *e) for e in vr)
    if colpolys:
        out += struct.pack('<I', 1)
        out += struct.pack('<I', 1) + struct.pack('<IHI', 0xF76B628F, 0, 0) + struct.pack('<IHI', 0x8F3D3B32, 0, 1)
        body, offs = build_octree(allpos, colpolys)
        out += body + b'\xb7' + struct.pack('<I', 0)  # the end-of-storable mark the game checks (0x6EB03B)
        out += struct.pack('<I', len(surfaces)) + b''.join(struct.pack('<3I', offs[a], offs[b], h) for a, b, h in surfaces)
        out += struct.pack('<I', tail)
    else:
        out += struct.pack('<I', 0)
    return bytes(out)


def write_obj(m, path, collision=False):
    with open(path, 'w') as f:
        f.write('# %s\n' % m.name)
        base = 1
        if collision:
            verts = m.global_vertices()
            for v in verts:
                f.write('v %g %g %g\n' % v[:3])
            for ci, (oct, surf, _) in enumerate(m.colmeshes):
                if not oct:
                    continue
                cur = None
                for off, vs in oct.polygons():
                    sh = next((h for last, first, h in surf if first <= off <= last), 0)
                    if sh != cur:
                        f.write('g col%d_%08x\n' % (ci, sh))
                        cur = sh
                    f.write('f %s\n' % ' '.join(str(i + 1) for i in vs))
            return
        for gi, (node, prims) in enumerate(m.groups):
            for pi, p in enumerate(prims):
                f.write('g g%d_p%d_%08x\n' % (gi, pi, p.shader))
                for b in p.batches:
                    for v in b.pos:
                        f.write('v %g %g %g\n' % v[:3])
                    if b.uv:
                        for t in b.uv:
                            f.write('vt %g %g\n' % (t[0], 1 - t[1]))
                    for t in b.triangles():
                        a, c, d = (base + i for i in t)
                        if b.uv:
                            f.write('f %d/%d %d/%d %d/%d\n' % (a, a, c, c, d, d))
                        else:
                            f.write('f %d %d %d\n' % (a, c, d))
                    base += len(b.pos)


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 1
    m = Model(open(argv[2], 'rb').read())
    if argv[1] == 'info':
        print('%s: %d groups, sphere %s' % (m.name, len(m.groups), ' '.join('%.1f' % x for x in m.sphere)))
        tris = 0
        for gi, (node, prims) in enumerate(m.groups):
            for p in prims:
                t = sum(len(b.triangles()) for b in p.batches)
                tris += t
                print('  group %2d node %08x shader %08x flags %08x  %d batches, %d verts, %d tris' %
                      (gi, node, p.shader, p.flags, len(p.batches), sum(len(b.pos) for b in p.batches), t))
        print('  %d render triangles' % tris)
        for oct, surf, tail in m.colmeshes:
            if oct:
                polys = oct.polygons()
                print('  collision: %d polygons, %d leaf refs, %d nodes, %d leaves, %d surface ranges, cube %s' %
                      (len(polys), len(oct.leafPolys), len(oct.nodes), len(oct.leaves), len(surf),
                       ' '.join('%.0f' % x for x in oct.cube)))
    elif argv[1] == 'obj':
        write_obj(m, argv[3], '--collision' in argv)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
