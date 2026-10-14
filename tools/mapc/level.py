"""Make a level file for a compiled world model, from a template level (the gym's).

The template's graph is rebuilt: its static sub-models and bound tree are replaced by one
EIStaticSubModel per group of the new model under a new bound tree; its splines, lights and light
octree are kept (renumbered), as are the subspace BSP, the Havok world and the game instances after
the graph. The player start can be moved (the gym's Harry record is an EIHarry... see levelfile.py).
"""
import os, struct, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'level'))
import levelhead as LH

ORDER = ['EBoundTreeNode', 'ERLevel', 'EIStaticSubModel', 'EIStaticSubModelShader', 'EIBezierSpline', 'EISpotLight',
         'EIPointLight', 'EIAmbLight', 'EIDirLight', 'ELightOctreeSmall', 'ELightOctreeBig']


def union(a, b):
    return tuple(min(a[k], b[k]) for k in range(3)) + tuple(max(a[3 + k], b[3 + k]) for k in range(3))


def build_tree(items):
    """items: [(key, aabb)] -> nested ('node', aabb, left, right) / ('leaf', key) (binary, median split)."""
    if len(items) == 1:
        return ('leaf', items[0][0], items[0][1])
    box = items[0][1]
    for _, b in items[1:]:
        box = union(box, b)
    axis = max(range(3), key=lambda k: box[3 + k] - box[k])
    items = sorted(items, key=lambda it: it[1][axis] + it[1][3 + axis])
    mid = len(items) // 2
    return ('node', box, build_tree(items[:mid]), build_tree(items[mid:]))


def build_level(template, model_hash, bounds):
    """bounds: [(aabb, sphere)] per model group. -> level file bytes."""
    h = LH.Head(template)
    old = h.objs
    keep = [o for o in old if o.cls not in ('EBoundTreeNode', 'EIStaticSubModel', 'EIStaticSubModelShader', 'ERLevel')]
    erlevel = next(o for o in old if o.cls == 'ERLevel')
    sub_tmpl = next(o for o in old if o.cls == 'EIStaticSubModel')

    # tree over the new sub-models and the kept instances that were in the old tree (splines: the
    # game crashes on a spline outside the tree)
    in_tree = set()
    for o in old:
        if o.cls == 'EBoundTreeNode':
            in_tree.update((o.f['a'], o.f['b']))
    old_index = {id(o): i + 1 for i, o in enumerate(old)}
    tree_keep = [k for k, o in enumerate(keep) if old_index[id(o)] in in_tree]
    items = [(('sub', i), b[0]) for i, b in enumerate(bounds)] + [(('keep', k), keep[k].f['box']) for k in tree_keep]
    tree = build_tree(items)
    if tree[0] == 'leaf':  # one group: a root node with the same sub-model on both sides
        tree = ('node', tree[2], tree, tree)
    nodes = []  # (aabb, parentIdx, childA, childB) with children as ('node', i) / ('sub', i)

    def walk(t, parent):
        i = len(nodes)
        nodes.append([t[1], parent, None, None])
        for side, c in ((2, t[2]), (3, t[3])):
            nodes[i][side] = c[1] if c[0] == 'leaf' else ('node', walk(c, i))
        return i
    walk(tree, -1)

    # new object order and 1-based indices
    nn, ns = len(nodes), len(bounds)
    lvl_ref = nn + 1
    sub_ref = lambda i: nn + 2 + i
    kept_start = nn + 2 + ns
    remap = {}
    for k, o in enumerate(keep):
        remap[old_index[id(o)]] = kept_start + k
    remap[old_index[id(erlevel)]] = lvl_ref

    def ref(v):
        return remap.get(v, 0) if v else 0

    def child(c):
        return c[1] + 1 if c[0] == 'node' else sub_ref(c[1]) if c[0] == 'sub' else kept_start + c[1]

    objs = []
    for box, parent, a, b in nodes:
        f = {'box': box, 'parent': parent + 1 if parent >= 0 else 0, 'a': child(a), 'b': child(b)}
        objs.append(LH.Obj('EBoundTreeNode', f, 0))
    lf = dict(erlevel.f)
    lf['lights'] = [ref(x) for x in erlevel.f['lights']]
    lf['sections'] = [(1, 0, [], [])]
    lf['lightOctree'] = ref(erlevel.f['lightOctree'])
    objs.append(LH.Obj('ERLevel', lf, erlevel.pad))
    for i, (box, sph) in enumerate(bounds):
        f = dict(sub_tmpl.f)
        f.update(owner=lvl_ref, box=tuple(box), model=model_hash, group=i, sphere=tuple(sph), e=0xFFFFFFFF, f=0xFFFFFFFF)
        objs.append(LH.Obj('EIStaticSubModel', f, 0))
    for o in keep:
        f = dict(o.f)
        if 'owner' in f:
            f['owner'] = ref(f['owner'])
        if 'lref' in f:
            f['lref'] = ref(f['lref'])
        if o.cls.startswith('ELightOctree'):
            f['leaves'] = [[ref(x) for x in leaf] for leaf in f['leaves']]
        objs.append(LH.Obj(o.cls, f, o.pad))
    # class groups: the template's list, with the counts of the new objects
    count = {}
    for o in objs:
        count[o.cls] = count.get(o.cls, 0) + 1
    name_of = {v: k for k, v in LH.CLASS.items()}
    groups = []
    for crc, ver, cnt in h.groups:
        c = LH.CLASS.get(crc)
        groups.append([crc, ver, count.pop(c, 0) if cnt or c in count else 0])
    for c, n in count.items():  # a class the template didn't have (not expected)
        groups.append([name_of[c], 0, n])
    # objects must follow the group order
    order = [LH.CLASS.get(g[0]) for g in groups]
    objs.sort(key=lambda o: order.index(o.cls))
    # sorting must not have moved anything (refs are positions)
    expect = [c for c in order for _ in range(next(g[2] for g in groups if LH.CLASS.get(g[0]) == c))]
    if [o.cls for o in objs] != expect:
        raise RuntimeError('object order')
    h.groups, h.objs = groups, objs
    h.root = lvl_ref - 1  # 0-based
    return h.build()
