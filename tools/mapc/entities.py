"""Point entities of a compiled map -> game instances (characters, enemies, objects).

The game's instances are records in the level file's last section (levelfile.py): per class a group
of records, each a u32 name hash and then the class's fields. Those fields are not decoded for most
classes, so an entity is made by copying a real record from a shipped level (a *template*: the
record of one named instance, or one record of a group whose records all have the same size) and
writing the entity's position into it. The template's resources (model, skeleton, animations,
sounds, QuickData rows...) come along into the map's dataset (closure.py), as the test map's cast does.

An entity names its template with `template` ("<level>:<instance name>" or "<level>:<Class>#<n>"),
or its classname is one of PALETTE (ptle.fgd lists them for the editors). The entity's origin is
where the record's position goes (the instance's feet for characters).
"""
import os, struct, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'level'))
sys.path.insert(0, os.path.join(HERE, '..', 'arc'))
import closure, levelfile, scene
from dataset import Dataset

END = 0x900DBEEF

# classname -> (template, description). Characters from the test map's cast (known to work in the
# gym's dataset), the gym's own objects, and a few objects from story levels.
PALETTE = {
    'ptle_scorpion': ('gym:BasicScorp01', 'Scorpion'),
    'ptle_shaman': ('gym:Shaman01', 'Shaman (talks, sells)'),
    'ptle_wall_tucotuco': ('gym:WallTucoTuco01', 'Tuco-tuco popping out of a wall'),
    'ptle_platform': ('gym:EIGamePlatform#0', 'Platform (the gym\'s first)'),
    'ptle_vine': ('gym:EIHavokVine#0', 'Swinging vine'),
    'ptle_ladder': ('gym:EILadder#0', 'Ladder'),
    'ptle_howler_monkey': ('b05:HowlerMonkey01', 'Howler monkey'),
    'ptle_mega_monkey': ('a70:MegaMonkeyParent01', 'Mega monkey'),
    'ptle_mega_monkey_child': ('a70:MegaMonkeyChild01', 'Mega monkey (child)'),
    'ptle_micay': ('b05:micay', 'Micay'),
    'ptle_chief': ('b05:chief', 'The chief'),
    'ptle_leech': ('m05:Leech', 'Leech'),
    'ptle_bernard': ('m05:Bernard', 'Bernard'),
    'ptle_yoyo_monkey': ('a04:YoYoMonkey02', 'Yo-yo monkey'),
    'ptle_porcupine': ('b05:BasicPorcupine01', 'Porcupine'),
    'ptle_pusca_minion': ('a62:PuscaMinion01', 'Pusca minion'),
    'ptle_renegade_native': ('b09:RenegadeNative01', 'Renegade native'),
    'ptle_snow_bowler': ('s51:SnowBowler01', 'Snow bowler'),
}


def crc(s):
    return zlib.crc32(s.upper().encode('latin1')) & 0xFFFFFFFF


class Source:
    """a shipped level and its dataset, read from the game's archives"""
    cache = {}

    def __init__(self, game, name):
        import extract
        h = int(name, 16) if len(name) == 8 and all(c in '0123456789abcdefABCDEF' for c in name) else crc(name)
        data = os.path.join(game, 'data')
        self.hash = h
        self.level = levelfile.Level(extract.read_resource(data, 'Levels', h))
        self.ds = Dataset(extract.read_resource(data, 'Datasets', h))

    @classmethod
    def get(cls, game, name):
        if name.lower() not in cls.cache:
            cls.cache[name.lower()] = Source(game, name)
        return cls.cache[name.lower()]


def find_record(src, spec):
    """-> (class, version, record bytes, named) for "<name>" or "<Class>#<n>" """
    if '#' in spec:
        cname, n = spec.split('#')
        n = int(n)
        for g in src.level.groups:
            if g.cls == cname:
                if len(g.data) % g.count:
                    raise ValueError('%s: records of %s have different sizes, name one instead' % (spec, cname))
                size = len(g.data) // g.count
                return g.cls, g.version, g.data[n * size:(n + 1) * size], False
        raise KeyError(spec)
    r = scene.take_record(src.level, spec)
    if not r:
        raise KeyError('no record named %s (only named records can be found by name)' % spec)
    return r[0], r[1], r[2], True


def place(rec, named, newname, pos):
    """copy of a record renamed and moved"""
    if named:
        old = rec[4:rec.index(b'\0', 4)]
        body = rec[4 + len(old) + 1:]
        po = scene.pos_offset(body)
        body = body[:po] + struct.pack('<3f', *pos) + body[po + 12:]
        return struct.pack('<I', crc(newname)) + newname.encode() + b'\0' + body
    body = rec[4:]
    po = scene.pos_offset(body)
    body = body[:po] + struct.pack('<3f', *pos) + body[po + 12:]
    return struct.pack('<I', crc(newname)) + body


def build(game, level_blob, dataset, ents, scale, keep_template_objects=False, log=print):
    """level_blob: the compiled level (instances = the template's). dataset: the map's Dataset (gets
    the resources). -> new level bytes"""
    lv = levelfile.Level(level_blob)
    groups = {} if not keep_template_objects else {g.cls: [g.version, g.count, g.data] for g in lv.groups}
    have = set((sn, h) for sn, items in dataset.sections for h, _, _ in items)
    cur = {(sn, h): d for sn, items in dataset.sections for h, d, _ in items}
    n = 0
    for e in ents:
        spec = e.props.get('template') or (PALETTE[e.classname][0] if e.classname in PALETTE else None)
        if not spec:
            continue
        lvl, rname = spec.split(':', 1)
        try:
            src = Source.get(game, lvl)
            cls, ver, rec, named = find_record(src, rname)
        except Exception as ex:
            log('  entity %s (%s): %s' % (e.classname, spec, ex))
            continue
        need, where = closure.closure(src.ds, rec, src.hash)
        clash = [h for h in need if any(sn in scene.HARD and (sn, h) in cur and d != cur[(sn, h)] for sn, d in where[h])]
        if clash:
            log('  entity %s (%s): skipped, %d resource(s) differ from the map\'s (%s)' %
                (e.classname, spec, len(clash), ' '.join('%08x' % h for h in clash[:4])))
            continue
        added = 0
        for h in need:
            for sname, d in where[h]:
                if (sname, h) in have:
                    continue
                sec = dataset.section(sname)
                if sec is None:
                    log('  section %s missing in the map dataset' % sname)
                    continue
                ext = next(x for hh, dd, x in src.ds.section(sname) if hh == h)
                sec.append([h, d, ext])
                have.add((sname, h))
                cur[(sname, h)] = d
                added += len(d)
        n += 1
        name = e.props.get('targetname') or 'M_%s_%d' % (rname.split('#')[0], n)
        pos = tuple(c * scale for c in e.origin())
        g = groups.setdefault(cls, [ver, 0, b''])
        if g[0] != ver:
            log('  entity %s: %s version %d, the map has %d' % (e.classname, cls, ver, g[0]))
            continue
        g[1] += 1
        g[2] += place(rec, named, name, pos)
        log('  %-22s %-24s at %6.1f %6.1f %6.1f  (+%d bytes of resources)' % (e.classname, spec, pos[0], pos[1], pos[2], added))
    # rebuild the instance section
    body = bytearray(lv.head)
    order = sorted(groups)
    body += struct.pack('<I', sum(groups[c][1] for c in order))
    for c in order:
        ver, cnt, data = groups[c]
        body += c.encode() + b'\0' + struct.pack('<HII', ver, cnt, len(data)) + data + struct.pack('<I', END)
    return bytes(body) + lv.tail, n


def fgd():
    """an FGD for TrenchBroom / J.A.C.K. / Hammer"""
    out = ['// Pitfall: The Lost Expedition (tools/mapc). Point entities become game instances: the',
           '// origin is the feet. "template" overrides the class: <level>:<instance name> or',
           '// <level>:<Class>#<n> (any record of a shipped level, see tools/mapc/README.md).', '',
           '@SolidClass = worldspawn : "World" [ _ambient(color255) : "Ambient light" : "70 70 80" ]',
           '@SolidClass = func_detail : "Detail brushes" []',
           '@SolidClass = func_group : "Group" []',
           '@PointClass size(-16 -16 0, 16 16 72) color(0 255 0) = info_player_start : "Harry\'s start (the map is moved so this lands on the test map\'s spawn)" []',
           '@PointClass size(-8 -8 -8, 8 8 8) color(255 255 128) = light : "Light (baked into vertex colours)" [ light(integer) : "Radius" : 300 _light(color255) : "Colour" : "255 255 255 300" ]',
           '@PointClass size(-16 -16 0, 16 16 64) color(200 120 40) = ptle_instance : "A record copied from a shipped level" [ template(string) : "Template (<level>:<name> or <level>:<Class>#<n>)" ]', '']
    for k, (tpl, desc) in PALETTE.items():
        out.append('@PointClass size(-16 -16 0, 16 16 64) color(200 80 40) = %s : "%s" [ template(string) : "Template" : "%s" ]' % (k, desc, tpl))
    return '\n'.join(out) + '\n'
