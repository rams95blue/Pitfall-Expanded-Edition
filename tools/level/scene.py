#!/usr/bin/env python3
"""Prototype of the test-map scene (the DLL builds the same thing at start-up, src/qol/testscene.cpp):
copy characters from other levels into the gym: their records (renamed, moved) into the gym's level
file, and the resources they need (closure.py) into the gym's dataset.

usage: scene.py <extracted dir> <out dir> <level>:<instance>@x,y,z ...
writes <out>/Levels/gym.bin and <out>/Datasets/gym.bin (a Game\\mods\\res tree)
"""
import os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(__file__))
from dataset import Dataset
import levelfile, closure

crc = closure.crc
# sections where two versions of one resource can't both be right (samples, sounds and textures of
# the same name differ between levels harmlessly: the gym's copy is kept)
HARD = {'QuickDatas', 'Characters', 'Models', 'Animations', 'Scripts', 'ParticleTypes'}


def named_records(data):
    """offsets of records that start with hash + a name hashing to it"""
    out = []
    for i in range(0, len(data) - 6):
        h = struct.unpack_from('<I', data, i)[0]
        e = data.find(b'\0', i + 4, i + 68)
        if e > i + 4:
            s = data[i + 4:e]
            if all(32 <= c < 127 for c in s) and crc(s.decode('latin1')) == h:
                out.append((i, s.decode('latin1')))
    return out


def plausible(body, p):
    if p + 12 > len(body):
        return False
    v = struct.unpack_from('<3f', body, p)
    return all(abs(x) < 1e5 and (x == 0 or abs(x) > 1e-4) for x in v)


def pos_offset(body):
    """position after the name: some classes put more strings first (EIMole: its model name)"""
    p = 0
    while not plausible(body, p):
        e = body.find(b'\0', p, p + 64)
        if e > p and all(32 <= c < 127 for c in body[p:e]):
            p = e + 1
        else:
            raise ValueError('no position')
    return p


def take_record(lv, name):
    for g in lv.groups:
        data = g.data
        recs = named_records(data)
        for k, (off, n) in enumerate(recs):
            if n.lower() == name.lower():
                end = recs[k + 1][0] if k + 1 < len(recs) else len(data)
                if k + 1 >= len(recs) and len(recs) != _count(lv, g):
                    return None
                return g.cls, g.version, data[off:end]
    return None


def _count(lv, g):
    return g.count


def main():
    ex, out = sys.argv[1], sys.argv[2]
    gh = crc('gym')
    gds = Dataset(open(f'{ex}/Datasets/{gh:08x}.bin', 'rb').read())
    glv_blob = open(f'{ex}/Levels/{gh:08x}.bin', 'rb').read()
    glv = levelfile.Level(glv_blob)
    have = set((sn, h) for sn, items in gds.sections for h, _, _ in items)
    adds = {}  # cls -> (version, [records])
    for k, spec in enumerate(sys.argv[3:]):
        src, rest = spec.split(':')
        name, pos = rest.split('@')
        pos = [float(v) for v in pos.split(',')]
        sh = int(src, 16) if len(src) == 8 else crc(src)
        sds = Dataset(open(f'{ex}/Datasets/{sh:08x}.bin', 'rb').read())
        slv = levelfile.Level(open(f'{ex}/Levels/{sh:08x}.bin', 'rb').read())
        r = take_record(slv, name)
        if not r:
            print('no record', spec); continue
        cls, ver, rec = r
        need, where = closure.closure(sds, rec, sh)
        # a resource the gym already has with other contents (a shared QuickData table listing
        # other rows, say) would break one of the two characters: skip this one
        cur = {(sn, h): d for sn, items in gds.sections for h, d, _ in items}
        clash = [h for h in need if any(sn in HARD and (sn, h) in cur and d != cur[(sn, h)] for sn, d in where[h])]
        if clash:
            print('%-20s %-24s skipped: %d shared resource(s) differ (%s)' % (cls, name, len(clash), ' '.join('%08x' % h for h in clash[:4])))
            continue
        n0 = 0
        for h in need:
            for sname, d in where[h]:
                if (sname, h) in have:
                    continue
                sec = next((s for s in gds.sections if s[0] == sname), None)
                if sec is None:
                    print('  section', sname, 'missing in gym'); continue
                ext = next(x for hh, dd, x in sds.section(sname) if hh == h)
                sec[1].append([h, d, ext])
                n0 += len(d)
                have.add((sname, h))
        newname = 'EE_%s' % name
        old = rec[4:rec.index(b'\0', 4)]
        body = rec[4 + len(old) + 1:]
        po = pos_offset(body)
        body = body[:po] + struct.pack('<3f', *pos) + body[po + 12:]
        newrec = struct.pack('<I', crc(newname)) + newname.encode() + b'\0' + body
        adds.setdefault(cls, (ver, []))[1].append(newrec)
        print('%-20s %-24s +%d bytes of resources' % (cls, name, n0))
    # rebuild the gym level
    body = bytearray(glv.head)
    groups = [(g.cls, g.version, g.count, g.data) for g in glv.groups]
    for cls, (ver, recs) in adds.items():
        for i, (c, v, n, d) in enumerate(groups):
            if c == cls:
                groups[i] = (c, v, n + len(recs), d + b''.join(recs)); break
        else:
            groups.append((cls, ver, len(recs), b''.join(recs)))
    groups.sort(key=lambda g: g[0])
    body += struct.pack('<I', sum(g[2] for g in groups))
    for c, v, n, d in groups:
        body += c.encode() + b'\0' + struct.pack('<HII', v, n, len(d)) + d + struct.pack('<I', 0x900DBEEF)
    lvb = bytes(body)
    for sname, items in gds.sections:
        if sname == 'Levels':
            for it in items:
                if it[0] == gh:
                    it[1] = lvb
    os.makedirs(f'{out}/Levels', exist_ok=True); os.makedirs(f'{out}/Datasets', exist_ok=True)
    open(f'{out}/Levels/gym.bin', 'wb').write(lvb)
    dsb = gds.build()
    open(f'{out}/Datasets/gym.bin', 'wb').write(dsb)
    print('gym level %d bytes, dataset %d bytes' % (len(lvb), len(dsb)))


if __name__ == '__main__':
    main()
