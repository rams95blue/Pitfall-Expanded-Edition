#!/usr/bin/env python3
"""The head of a level file: the ERLevel object graph (see storable.py for the graph container).

    u32       bytes from after this word to the end of the BSP blob (rewritten by build())
    graph     ERLevel and everything it owns, read by ERLevel::ReadLevel (0x6257A0) through 0x6EB1E0
    u32 n, u8[n]   "JBSP" subspace BSP (0x6B4AB0)
    EHavokWorld    (0x67C160; Havok 2 snapshot, tagged, kept byte for byte)
    game instances (levelfile.py)

Field layouts below were traced by running the game's own Read functions in an emulator over all 90
levels (tools: the stream reads each Read makes, by call site). Offsets in comments are the
object's in-memory fields.

  EInstance (Read 0x613A80, the base of every placed thing)
      u32 +4, u32 +0x10, ref owner +0xC (the ERLevel), u32 flags +0x2C, aabb +0x3C, u32 +0x54, u32 +0x58
  EIStaticSubModel (0x6DE3C0) / EIStaticSubModelShader (0x6DDC60): one group of the world model
      EInstance, u32 model hash +0x74, u32 group +0x78, sphere +0x64, u32 +0x7C, u32 +0x80
      (+0x7C/+0x80: -1, or a pair of indices handed to ERModel 0x622D80)
  EBoundTreeNode (0x704460): bounding volume tree over the instances (culling)
      aabb, ref parent, ref child A, ref child B (nodes or instances)
  EIBezierSpline (0x656D30): EInstance, u32, u32, u32 n, vec3[n]
  EILight (0x689850): EInstance, u8 x3, f32, vec3 colour, ref
  EIPointLight (0x687770): EILight, vec3 position, f32 inner, f32 outer, u8
  EISpotLight (0x6DB210): EILight, vec3, vec3, f32 x4, u8
  EIAmbLight: EILight      EIDirLight: EILight, vec3 direction
  ELightOctreeSmall (0x6B7450): u32 n, u16[8] x n nodes; u32 m, {u32 k, ref[k]} x m leaves; aabb
  ERLevel (0x625210): EResource name (cstr); 0x62C440 list; ref list (lights); u32 n sections
      {ref bound tree root, ref, ref list, ref list}; ref light octree

usage: levelhead.py dump <level.bin>
       levelhead.py roundtrip <level.bin>...
"""
import struct, sys
import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

CLASS = {
    0xF76B628F: 'EStorable', 0xAC685E07: 'EInstance', 0x52C91BCF: 'EResource', 0xB77835A2: 'ELightOctree',
    0xCFF15AEA: 'EILight', 0x17912B55: 'EIGameInstance', 0x751BEF95: 'EBoundTreeNode', 0x57103856: 'ERLevel',
    0x6091680A: 'EIStaticSubModel', 0xBDADC915: 'EIStaticSubModelShader', 0xA2ADD402: 'EIBezierSpline',
    0xC80C333D: 'EISpotLight', 0xACB9AEC9: 'EIPointLight', 0x88F000E5: 'ELightOctreeSmall', 0xCDA516A8: 'ELightOctreeBig',
    0xCFBBD427: 'EIAmbLight', 0x70C2FCCB: 'EIDirLight',
}

INSTANCE = [('u32', 'a'), ('u32', 'b'), ('ref', 'owner'), ('u32', 'flags'), ('aabb', 'box'), ('u32', 'c'), ('u32', 'd')]
LIGHT = INSTANCE + [('u8', 'l0'), ('u8', 'l1'), ('u8', 'l2'), ('f32', 'intensity'), ('vec3', 'colour'), ('ref', 'lref')]
SUBMODEL = INSTANCE + [('u32', 'model'), ('u32', 'group'), ('sphere', 'sphere'), ('u32', 'e'), ('u32', 'f')]

SPECS = {
    'EBoundTreeNode': [('aabb', 'box'), ('ref', 'parent'), ('ref', 'a'), ('ref', 'b')],
    'EIStaticSubModel': SUBMODEL,
    'EIStaticSubModelShader': SUBMODEL,
    'EIBezierSpline': INSTANCE + [('u32', 's0'), ('u32', 's1'), ('vec3list', 'points')],
    'EIPointLight': LIGHT + [('vec3', 'pos'), ('f32', 'inner'), ('f32', 'outer'), ('u8', 'p0')],
    'EISpotLight': LIGHT + [('vec3', 'pos'), ('vec3', 'dir'), ('f32', 'f0'), ('f32', 'f1'), ('f32', 'f2'), ('f32', 'f3'), ('u8', 'p0')],
    'EIAmbLight': LIGHT,
    'EIDirLight': LIGHT + [('vec3', 'dir')],
    'ELightOctreeSmall': [('u16x8list', 'nodes'), ('reflistlist', 'leaves'), ('aabb', 'box')],
    'ERLevel': [('cstr', 'name'), ('list0', 'list0'), ('reflist', 'lights'), ('sections', 'sections'), ('ref', 'lightOctree')],
}


class R:
    def __init__(self, d, p):
        self.d, self.p = d, p

    def take(self, fmt):
        v = struct.unpack_from('<' + fmt, self.d, self.p)
        self.p += struct.calcsize('<' + fmt)
        return v


def read_field(r, kind):
    if kind == 'u8': return r.take('B')[0]
    if kind == 'u16': return r.take('H')[0]
    if kind == 'u32' or kind == 'ref': return r.take('I')[0]
    if kind == 'f32': return r.take('f')[0]
    if kind == 'vec3': return r.take('3f')
    if kind == 'sphere': return r.take('4f')
    if kind == 'aabb': return r.take('6f')
    if kind == 'cstr':
        e = r.d.index(b'\0', r.p)
        s = r.d[r.p:e].decode('latin1')
        r.p = e + 1
        return s
    if kind == 'vec3list':
        n = r.take('I')[0]
        return [r.take('3f') for _ in range(n)]
    if kind == 'reflist':
        n = r.take('I')[0]
        return list(r.take('%dI' % n)) if n else []
    if kind == 'u16x8list':
        n = r.take('I')[0]
        return [r.take('8H') for _ in range(n)]
    if kind == 'reflistlist':
        n = r.take('I')[0]
        out = []
        for _ in range(n):
            k = r.take('I')[0]
            out.append(list(r.take('%dI' % k)) if k else [])
        return out
    if kind == 'list0':  # 0x62C440; element layout: see SPECS notes
        n = r.take('I')[0]
        return [read_list0(r) for _ in range(n)]
    if kind == 'sections':
        n = r.take('I')[0]
        return [(r.take('I')[0], r.take('I')[0], read_field(r, 'reflist'), read_field(r, 'reflist')) for _ in range(n)]
    raise ValueError(kind)


def read_list0(r):
    raise NotImplementedError('ERLevel list0 entries')


def write_field(kind, v):
    if kind == 'u8': return struct.pack('<B', v)
    if kind == 'u16': return struct.pack('<H', v)
    if kind in ('u32', 'ref'): return struct.pack('<I', v)
    if kind == 'f32': return struct.pack('<f', v)
    if kind == 'vec3': return struct.pack('<3f', *v)
    if kind == 'sphere': return struct.pack('<4f', *v)
    if kind == 'aabb': return struct.pack('<6f', *v)
    if kind == 'cstr': return v.encode('latin1') + b'\0'
    if kind == 'vec3list': return struct.pack('<I', len(v)) + b''.join(struct.pack('<3f', *p) for p in v)
    if kind == 'reflist': return struct.pack('<I', len(v)) + b''.join(struct.pack('<I', x) for x in v)
    if kind == 'u16x8list': return struct.pack('<I', len(v)) + b''.join(struct.pack('<8H', *x) for x in v)
    if kind == 'reflistlist':
        return struct.pack('<I', len(v)) + b''.join(write_field('reflist', x) for x in v)
    if kind == 'list0':
        if v:
            raise NotImplementedError('ERLevel list0 entries')
        return struct.pack('<I', 0)
    if kind == 'sections':
        return struct.pack('<I', len(v)) + b''.join(struct.pack('<II', a, b) + write_field('reflist', c) + write_field('reflist', d)
                                                     for a, b, c, d in v)
    raise ValueError(kind)


class Obj:
    def __init__(self, cls, fields, pad=0):
        self.cls, self.f, self.pad = cls, fields, pad

    def __repr__(self):
        return '%s(%s)' % (self.cls, ', '.join('%s=%r' % kv for kv in self.f.items()))


class Head:
    """header u32, the graph (groups, objects, root), and the rest of the file as bytes."""
    def __init__(self, data):
        r = R(data, 0)
        self.header = r.take('I')[0]
        n = r.take('I')[0]
        self.groups, classes = [], []
        while len(classes) < n:
            crc, ver, cnt = r.take('I')[0], r.take('H')[0], r.take('I')[0]
            self.groups.append([crc, ver, cnt])
            classes += [CLASS.get(crc, '%08x' % crc)] * cnt
        self.objs = []
        for c in classes:
            if c not in SPECS:
                raise ValueError('no layout for %s at 0x%x' % (c, r.p))
            f = {}
            for kind, name in SPECS[c]:
                f[name] = read_field(r, kind)
            pad = r.take('B')[0]
            self.objs.append(Obj(c, f, pad))
        self.root = r.take('I')[0]
        self.graph_end = r.p
        self.rest = data[r.p:]

    def build(self):
        out = bytearray(struct.pack('<I', self.header))
        out += struct.pack('<I', len(self.objs))
        for crc, ver, cnt in self.groups:
            out += struct.pack('<IHI', crc, ver, cnt)
        for o in self.objs:
            for kind, name in SPECS[o.cls]:
                out += write_field(kind, o.f[name])
            out += struct.pack('<B', o.pad)
        out += struct.pack('<I', self.root)
        n = struct.unpack_from('<I', self.rest, 0)[0]
        struct.pack_into('<I', out, 0, len(out) + n)  # graph + u32 + BSP, minus the header word
        return bytes(out) + self.rest


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 1
    if argv[1] == 'dump':
        h = Head(open(argv[2], 'rb').read())
        print('header %#x, %d objects, root %d (%s), graph ends at %#x' % (h.header, len(h.objs), h.root, h.objs[h.root].cls, h.graph_end))
        for i, o in enumerate(h.objs):
            print('%4d %r' % (i + 1, o))
    elif argv[1] == 'roundtrip':
        bad = 0
        for p in argv[2:]:
            d = open(p, 'rb').read()
            try:
                h = Head(d)
                ok = h.build() == d
            except Exception as e:
                print(p, 'ERROR', e)
                bad += 1
                continue
            print(p, 'ok' if ok else 'DIFFERS', len(h.objs))
            bad += not ok
        return 1 if bad else 0
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
