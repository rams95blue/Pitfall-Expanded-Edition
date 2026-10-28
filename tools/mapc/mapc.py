#!/usr/bin/env python3
"""PTLE map compiler: a brush map from TrenchBroom / J.A.C.K. / Hammer -> a PTLE world model (render
meshes + EColOctree collision), the same kind of resource as each level's own world model.

    mapc.py <in.map|in.vmf> <out model.bin> [--name gym] [--scale 0.0625] [--textures textures.txt]
            [--obj preview.obj]

Units: the editor's units times --scale (default 1/12: editor units read as inches, game units are
about a foot; Harry is ~5.5 game units tall, the Quake player 56 editor units).
Axes: z is up in both.

Textures: the editor's texture name picks the game shader (material) of a face:
    - "ptle_XXXXXXXX" or "XXXXXXXX" (8 hex digits): that shader hash
    - a name listed in --textures ("name = hash [width height]")
    - otherwise the default shader (--default-shader), with a warning
  Special names: "clip" / "*clip*" = collision only, "nodraw" = collision only, "sky*" / "skip" /
  "hint*" / "trigger*" / "origin" = neither.
  UVs come from the face's texture axes divided by the texture size (from --textures, else 256).

Brush entities: worldspawn, func_group and func_detail are world geometry. Point entities are listed
(see fgd.py for the ones the game understands) but not compiled into the model.

Lighting: vertex colours are baked from the map's "light" entities, worldspawn "_ambient" and a sun
("_sunlight" "pitch yaw r g b", or light_environment; a soft default one unless "_nosun" "1"),
without shadows. The game's world shaders use the vertex colour as
the light, as the shipped levels do.
"""
import argparse, math, os, re, struct, sys, zlib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'level'))
import mapfile
from mapfile import add, cross, dot, length, mul, norm, sub
import model as ptlemodel

WORLD = {'worldspawn', 'func_group', 'func_detail', 'func_detail_illusionary', 'func_wall'}
NODRAW_COLLIDE = {'clip', 'playerclip', 'nodraw', 'tools/toolsclip', 'tools/toolsplayerclip',
                  'tools/toolsnodraw', 'common/clip', 'common/nodraw', 'common/caulk', 'caulk'}
SKIP = re.compile(r'^(sky|skip|hint|trigger|origin|tools/toolsskybox|tools/toolstrigger|tools/toolsskip|tools/toolshint|common/(sky|skip|hint|trigger|origin))', re.I)


def crc(s):
    return zlib.crc32(s.upper().encode('latin1')) & 0xFFFFFFFF


HERE = os.path.dirname(os.path.abspath(__file__))
CLIP_SHADER = 0x1F0F3D51  # "collision": collides, never drawn


class Textures:
    def __init__(self, path, default):
        self.map, self.default, self.warned = {}, default, set()
        for p in [os.path.join(HERE, 'gym_shaders.txt')] + ([path] if path else []):
            for line in open(p, encoding='latin1'):
                line = line.split('#')[0].strip()
                if not line or '=' not in line:
                    continue
                k, v = (x.strip() for x in line.split('=', 1))
                f = v.split()
                self.map[k.lower()] = (int(f[0], 16), int(f[1]) if len(f) > 1 else 256, int(f[2]) if len(f) > 2 else 256)

    def lookup(self, name):
        key = name.lower()
        if key in self.map:
            return self.map[key]
        base = key.split('/')[-1]
        if base in self.map:
            return self.map[base]
        m = re.match(r'^(?:ptle_)?([0-9a-f]{8})$', base)
        if m:
            return int(m.group(1), 16), 256, 256
        if name not in self.warned:
            self.warned.add(name)
            print('  texture %r: no shader, using %08x' % (name, self.default), file=sys.stderr)
        return self.default, 256, 256


def kind(texture):
    t = texture.lower()
    if SKIP.match(t):
        return 'skip'
    if t in NODRAW_COLLIDE or 'clip' in t.split('/')[-1]:
        return 'collide'
    return 'normal'


class Light:
    def __init__(self, pos, color, radius):
        self.pos, self.color, self.radius = pos, color, radius


def lights_of(ents, scale):
    out = []
    ambient, sun = (0.35, 0.35, 0.35), None
    for e in ents:
        p = e.props
        if e.classname == 'worldspawn':
            if '_ambient' in p:
                v = [float(x) for x in p['_ambient'].split()]
                ambient = tuple(x / 255.0 for x in v[:3]) if len(v) >= 3 else (v[0] / 255.0,) * 3
            if '_sunlight' in p:  # "pitch yaw r g b"
                v = [float(x) for x in p['_sunlight'].split()]
                pitch, yaw = math.radians(v[0]), math.radians(v[1])
                d = (math.cos(pitch) * math.cos(yaw), math.cos(pitch) * math.sin(yaw), math.sin(pitch))
                sun = (norm(d), tuple(x / 255.0 for x in v[2:5]) if len(v) >= 5 else (1, 1, 1))
        elif e.classname.startswith('light') and e.classname != 'light_environment':
            o = mul(e.origin(), scale)
            v = (p.get('_light') or p.get('light') or '255 255 255 300').split()
            v = [float(x) for x in v]
            if len(v) == 1:
                col, inten = (1, 1, 1), v[0]
            else:
                col, inten = tuple(x / 255.0 for x in v[:3]), (v[3] if len(v) > 3 else 300)
            out.append(Light(o, col, inten * scale))
        elif e.classname == 'light_environment':
            v = [float(x) for x in p.get('_light', '255 255 255 200').split()]
            ang = [float(x) for x in p.get('angles', '0 0 0').split()]
            pitch = -float(p.get('pitch', ang[0]))
            yaw = math.radians(ang[1])
            pr = math.radians(pitch)
            d = (math.cos(pr) * math.cos(yaw), math.cos(pr) * math.sin(yaw), math.sin(pr))
            sun = (norm(d), tuple(x / 255.0 for x in v[:3]))
            if '_ambient' in p:
                a = [float(x) for x in p['_ambient'].split()]
                ambient = tuple(x / 255.0 for x in a[:3])
    world = next((e for e in ents if e.classname == 'worldspawn'), None)
    if not sun and not (world and world.props.get('_nosun', '0') not in ('0', '')):
        # a default sky light from above (worldspawn _nosun 1 for indoor maps lit by lights only)
        sun = (norm((0.4, 0.3, 1.0)), (0.75, 0.72, 0.65))
    return ambient, sun, out


def shade(p, n, ambient, sun, lights):
    c = list(ambient)
    if sun:
        d = max(0.0, dot(n, sun[0]))  # sun[0]: direction towards the sun
        for k in range(3):
            c[k] += sun[1][k] * d
    for l in lights:
        v = sub(l.pos, p)
        dist = length(v)
        if dist >= l.radius or dist < 1e-6:
            continue
        a = max(0.0, dot(n, mul(v, 1 / dist))) * (1 - dist / l.radius)
        for k in range(3):
            c[k] += l.color[k] * a
    return tuple(max(0, min(255, int(x * 255 / 2 + 0.5))) for x in c)  # the shaders double it (?)


def compile_map(ents, scale, tex, name):
    ambient, sun, lights = lights_of(ents, scale)
    prims = {}   # (shader) -> [verts, polys]
    hidden = []  # collision-only faces: positions
    colfaces = []  # (shader, [positions])
    nbr, nface = 0, 0
    for e in ents:
        if e.classname not in WORLD:
            continue
        for b in e.brushes:
            nbr += 1
            for f in b.faces:
                k = kind(f.texture)
                if k == 'skip':
                    continue
                pts = [mul(p, scale) for p in f.points]
                if k == 'collide':
                    shader = tex.lookup(f.texture)[0] if f.texture.lower() in tex.map else CLIP_SHADER
                    colfaces.append((shader, pts))
                    hidden.append(pts)
                    continue
                shader, tw, th = tex.lookup(f.texture)
                nface += 1
                # faces go into chunks (model groups, one EIStaticSubModel each: the game culls
                # whole groups), then into one prim per shader
                c = tuple(int(math.floor(sum(p[k] for p in pts) / len(pts) / chunk)) for k in range(3))
                vs, ps = prims.setdefault(c, {}).setdefault(shader, ([], []))
                base = len(vs)
                for q, p in zip(f.points, pts):
                    u, v = f.uv(q, tw, th)
                    vs.append((p, (u, v), shade(p, f.normal, ambient, sun, lights) + (255,), f.normal))
                ps.append(list(range(base, base + len(pts))))
                colfaces.append((shader, pts))
    if not prims:
        raise SystemExit('no world brushes')
    groups = []
    for cell in sorted(prims):
        g = [0xFFFFFFFF, []]
        for shader, (vs, ps) in sorted(prims[cell].items()):
            # front faces are counter-clockwise around the normal in the game's model space, like
            # the brush polygons
            for k in range(0, len(ps), 4000):  # a batch holds at most 65535 vertices
                sub_ps = ps[k:k + 4000]
                used = sorted({i for poly in sub_ps for i in poly})
                remap = {i: j for j, i in enumerate(used)}
                g[1].append(ptlemodel.NewPrim(shader, [vs[i] for i in used], [[remap[i] for i in poly] for poly in sub_ps]))
        groups.append(g)
    if hidden:
        vs, ps = [], []
        for pts in hidden:
            ps.append(list(range(len(vs), len(vs) + len(pts))))
            vs += [(p, (0, 0), (0, 0, 0, 0), (0, 0, 1)) for p in pts]
        groups[-1][1].append(ptlemodel.NewPrim(CLIP_SHADER, vs, []))  # drawn as one degenerate triangle
    # collision: global vertex numbering follows the prims; find each face's vertices again
    index = {}
    base = 0
    for g in groups:
        for p in g[1]:
            for i, v in enumerate(p.verts):
                index.setdefault(v[0], base + i)
            base += len(p.verts)
    colfaces.sort(key=lambda c: c[0])
    polys, surfaces = [], []
    for shader, pts in colfaces:
        ids = [index[p] for p in pts]
        first = len(polys)
        # split into quads/triangles (fan), counter-clockwise like the render polygons
        i = 1
        while i + 1 < len(ids):
            if i + 2 < len(ids):
                polys.append([ids[0], ids[i], ids[i + 1], ids[i + 2]]); i += 2
            else:
                polys.append([ids[0], ids[i], ids[i + 1]]); i += 1
        if surfaces and surfaces[-1][2] == shader and surfaces[-1][0] == first - 1:
            surfaces[-1] = (len(polys) - 1, surfaces[-1][1], shader)
        elif len(polys) > first:
            surfaces.append((len(polys) - 1, first, shader))
    # +0x6C: what the model collides as (bit mask; the world models use 0x2048113F, an effector 0x800,
    # a model without collision 0x20000000)
    blob = ptlemodel.write_model(name, [(g[0], g[1]) for g in groups], polys, surfaces, v6c=0x2048113F)
    print('%s: %d brushes, %d faces, %d groups, %d collision polygons, %d bytes' %
          (name, nbr, nface, len(groups), len(polys), len(blob)))
    # per group: bounding box and sphere (for the level's EIStaticSubModels and bound tree)
    bounds = []
    for g in groups:
        pts = [v[0] for p in g[1] for v in p.verts]
        lo = tuple(min(q[k] for q in pts) for k in range(3))
        hi = tuple(max(q[k] for q in pts) for k in range(3))
        c = tuple((lo[k] + hi[k]) / 2 for k in range(3))
        r = max(math.sqrt(sum((q[k] - c[k]) ** 2 for k in range(3))) for q in pts)
        bounds.append((lo + hi, c + (r,)))
    return blob, bounds


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('map', nargs='?')
    ap.add_argument('out', nargs='?', help='Game folder (writes mods\\res\\Models and Levels), or a .bin for the model only')
    ap.add_argument('--name', default='gym', help='the level it replaces (gym = the test map), or "box": a level of its own on --base\'s dataset (the debug box; dev command "map box")')
    ap.add_argument('--base', default='gym', help='for a new --name: the shipped level whose level file and dataset (scripts, materials, Harry\'s set-up) the map is built on')
    ap.add_argument('--template', help='the level file to build on (default: extracted from the game data)')
    ap.add_argument('--scale', type=float, default=1 / 12.0)
    ap.add_argument('--chunk', type=float, default=1024, help='editor units per model group (culling cell)')
    ap.add_argument('--textures')
    ap.add_argument('--default-shader', default='57ec9648', help='shader of unknown textures (gym_grass)')
    ap.add_argument('--spawn', default='7.31,95.32,0', help='x,y,z in game units where the level puts Harry (the gym script puts his feet at 7.31,95.32,0); the map is moved so that info_player_start lands there')
    ap.add_argument('--obj')
    ap.add_argument('--fgd', help='write the entity definitions for the editor to this file and stop')
    a = ap.parse_args()
    if a.fgd:
        import entities
        open(a.fgd, 'w').write(entities.fgd())
        print('->', a.fgd)
        return
    ents = mapfile.load(a.map)
    # put the player start where the level spawns Harry: move the whole map
    start = next((e for e in ents if e.classname in ('info_player_start', 'info_player_deathmatch')), None)
    if a.spawn and start:
        sp = [float(v) for v in a.spawn.split(',')]
        o = start.origin()
        o = (o[0], o[1], o[2] - 24)  # the player start is the middle of a Quake/Half-Life player box: feet 24 below
        d = tuple(sp[k] / a.scale - o[k] for k in range(3))
        for e in ents:
            for b in e.brushes:
                for f in b.faces:
                    f.points = [add(p, d) for p in f.points]
                    # keep the texture where it was on the face: shift the offsets
                    f.uaxis = f.uaxis[:3] + (f.uaxis[3] - dot(d, f.uaxis[:3]),)
                    f.vaxis = f.vaxis[:3] + (f.vaxis[3] - dot(d, f.vaxis[:3]),)
            if 'origin' in e.props:
                oo = e.origin()
                e.props['origin'] = '%g %g %g' % tuple(oo[k] + d[k] for k in range(3))
    tex = Textures(a.textures, int(a.default_shader, 16))
    global chunk
    chunk = a.chunk * a.scale
    blob, bounds = compile_map(ents, a.scale, tex, a.name)
    m = ptlemodel.Model(blob)  # read back: the writer and the reader must agree
    if a.obj:
        ptlemodel.write_obj(m, a.obj)
    if a.out.lower().endswith('.bin'):
        open(a.out, 'wb').write(blob)
        return
    import level, entities
    h = crc(a.name)
    sys.path.insert(0, os.path.join(HERE, '..', 'arc'))
    import extract
    from dataset import Dataset
    data_dir = os.path.join(a.out, 'data')
    new = h not in extract_hashes(data_dir, 'Levels')
    base = crc(a.base) if new else h
    if new and a.name.lower() != 'box':
        print('note: the dll gives a level description (without which the game won\'t load a level) only to "box"')
    if new and len(a.name) != len(a.base):
        sys.exit('a new level needs a name as long as the base\'s (%r: %d letters)' % (a.base, len(a.base)))
    tmpl = open(a.template, 'rb').read() if a.template else extract_level(a.out, base)
    lv = level.build_level(tmpl, h, bounds)
    if new:
        lv = rename_world(lv, a.base, a.name)
    outputs = [('Models', blob), ('Levels', lv)]
    world = next((e for e in ents if e.classname == 'worldspawn'), None)
    keep = world is not None and world.props.get('_keep_gym_objects', '0') not in ('0', '')
    placed = [e for e in ents if e.props.get('template') or e.classname in entities.PALETTE]
    if placed or not keep or new:
        # the map's own objects replace the gym's: the dataset gets the templates' resources
        ds = Dataset(extract.read_resource(data_dir, 'Datasets', base))
        if new:
            # a level of its own: the base's dataset under the new name, its level and world model
            # re-keyed (the game finds both by the level's hash)
            ds.name = a.name
            for sname, items in ds.sections:
                if sname in ('Models', 'Levels'):
                    for it in items:
                        if it[0] == base:
                            it[0] = h
                    items.sort(key=lambda it: it[0])
        lv, n = entities.build(a.out, lv, ds, placed, a.scale, keep_template_objects=keep)
        print('%d objects placed%s' % (n, ', the gym\'s kept' if keep else ' (the gym\'s removed: worldspawn _keep_gym_objects 1 keeps them)'))
        for sname, items in ds.sections:
            for it in items:
                if it[0] == h and sname in ('Models', 'Levels'):
                    it[1] = blob if sname == 'Models' else lv
        outputs = [('Models', blob), ('Levels', lv), ('Datasets', ds.build())]
    for sec, data in outputs:
        d = os.path.join(a.out, 'mods', 'res', sec)
        os.makedirs(d, exist_ok=True)
        open(os.path.join(d, a.name + '.bin'), 'wb').write(data)
        print('->', os.path.join(d, a.name + '.bin'), len(data), 'bytes')


def extract_hashes(data, section):
    import extract
    return set(e[0] for e in extract.read_index(os.path.join(data, 'index.ind'), False)[section])


def rename_world(lv, old, new):
    """the world tree's root node is named after the level (the game looks the world model up by
    it); same length only. The name stands alone (NUL before and after) near the start."""
    o = old.encode() + b'\0'
    hits = [i for i in range(1, min(len(lv), 0x4000) - len(o)) if lv[i:i + len(o)] == o and not chr(lv[i - 1]).isalnum()]
    if len(hits) != 1:
        sys.exit('the level template\'s world name %r: %d places, expected 1' % (old, len(hits)))
    i = hits[0]
    return lv[:i] + new.encode() + b'\0' + lv[i + len(o):]


def extract_level(game, h):
    """the original level file (Levels section of levels.arc, through index.ind)"""
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'arc'))
    import extract
    data = os.path.join(game, 'data')
    return extract.read_resource(data, 'Levels', h)


if __name__ == '__main__':
    main()
