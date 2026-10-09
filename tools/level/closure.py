#!/usr/bin/env python3
"""Which resources of a level's dataset does one instance need? (transitive, by reference)

References are found by value: any aligned-or-not u32 in a resource that equals the hash of
another resource of the dataset, and any printable string whose CRC32 (upper-cased; for paths,
also the file name without extension) equals one. Levels and the level's world model (same hash
as the level) are never pulled in.

usage: closure.py <dataset.bin> <level.bin> <instance name>
"""
import os, re, struct, sys, zlib
sys.path.insert(0, os.path.dirname(__file__))
from dataset import Dataset
import levelfile

SKIP_SECTIONS = {'Levels'}


def crc(s):
    return zlib.crc32(s.upper().encode('latin1')) & 0xFFFFFFFF


def refs(blob, known):
    out = set()
    if len(blob) >= 4:
        n = len(blob) - 3
        # every byte offset: records are packed, so fields aren't aligned
        for o in range(4):
            cnt = (len(blob) - o) // 4
            for v in struct.unpack_from('<%dI' % cnt, blob, o):
                if v in known:
                    out.add(v)
    for m in re.finditer(rb'[\x20-\x7e]{3,}', blob):
        s = m.group().decode('latin1')
        for cand in (s, os.path.splitext(re.split(r'[\\/]', s)[-1])[0]):
            h = crc(cand)
            if h in known:
                out.add(h)
    return out


def closure(ds, seed_blob, level_hash):
    where = {}
    for sname, items in ds.sections:
        if sname in SKIP_SECTIONS:
            continue
        for h, d, x in items:
            if sname == 'Models' and h == level_hash:
                continue
            where.setdefault(h, []).append((sname, d))
    known = set(where)
    need, todo = set(), list(refs(seed_blob, known))
    while todo:
        h = todo.pop()
        if h in need:
            continue
        need.add(h)
        for sname, d in where[h]:
            todo.extend(refs(d, known) - need)
    return need, where


def main():
    ds = Dataset(open(sys.argv[1], 'rb').read())
    blob = open(sys.argv[2], 'rb').read()
    lv = levelfile.Level(blob)
    name = sys.argv[3]
    h = crc(name)
    rec = None
    for g in lv.groups:
        data = g.data
        i = data.find(struct.pack('<I', h) + name.encode('latin1') + b'\0')
        if i < 0:
            i = data.find(struct.pack('<I', h))
        if i >= 0:
            rec = (g.cls, data[i:i + 400])
            break
    if not rec:
        print('instance not found'); return
    need, where = closure(ds, rec[1], crc(ds.name))
    tot = 0
    by = {}
    for h in need:
        for sname, d in where[h]:
            by.setdefault(sname, []).append(len(d))
            tot += len(d)
    print(rec[0], name, '%d resources, %d bytes' % (len(need), tot))
    for s, v in by.items():
        print('  %-14s %4d %9d' % (s, len(v), sum(v)))


if __name__ == '__main__':
    main()
