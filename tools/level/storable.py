#!/usr/bin/env python3
"""The engine's object graph serialisation (e_storage.c, EStorage::Read 0x6EAEE0).

    u32 N                                  objects in the graph
    groups until N objects were created:
        u32 classCRC                       CRC32 of the upper-case class name (EStorable F76B628F,
                                           EColOctree 8F3D3B32, EBoundTreeNode 751BEF95, ...)
        u16 version
        u32 count                          objects of that class (0 is allowed: base classes)
    N times: the object's Read (vtable +0x20), then one byte (not used; junk in shipped files)
    u32 root                               0-based index of the object returned

References to other objects (0x6EB1E0) are a u32: 0 = null, otherwise the 1-based index in the
table of the graph being read. Outside any graph (a model resource is read straight from the
stream), a reference is a whole inline graph instead and the u32 is its N.

Each class's Read must be known to walk a graph, since nothing records the objects' sizes.
"""
import struct

CLASS_NAMES = {
    0xF76B628F: 'EStorable', 0xAC685E07: 'EInstance', 0x52C91BCF: 'EResource', 0xB77835A2: 'ELightOctree',
    0xCFF15AEA: 'EILight', 0x17912B55: 'EIGameInstance', 0x751BEF95: 'EBoundTreeNode',
    0x6091680A: 'EIStaticSubModel', 0xBDADC915: 'EIStaticSubModelShader', 0xA2ADD402: 'EIBezierSpline',
    0xC80C333D: 'EISpotLight', 0xACB9AEC9: 'EIPointLight', 0x88F000E5: 'ELightOctreeSmall',
    0x8F3D3B32: 'EColOctree',
}


class Graph:
    def __init__(self, groups, objects, root):
        self.groups, self.objects, self.root_index = groups, objects, root

    @property
    def root(self):
        return self.objects[self.root_index]


def read_graph(r, readers, n=None):
    """r: a Reader (model.Reader). readers: {classCRC: callable(r) -> object}."""
    if n is None:
        n = r.u32()
    groups, classes = [], []
    while len(classes) < n:
        crc, ver, cnt = r.u32(), r.u16(), r.u32()
        groups.append((crc, ver, cnt))
        classes += [crc] * cnt
    objs = []
    for crc in classes:
        if crc not in readers:
            raise ValueError('no reader for class %08x (%s) at 0x%x' % (crc, CLASS_NAMES.get(crc, '?'), r.p))
        objs.append(readers[crc](r))
        r.u8()  # 0xB7: the end mark of every object, checked by the game (0x6EB03B)
    root = r.u32()
    return Graph(groups, objs, root)


def read_graph_inline(r, readers=None):
    """An object reference read outside a graph: u32 0 or a whole graph."""
    n = r.u32()
    if not n:
        return None
    return read_graph(r, readers or {}, n)
