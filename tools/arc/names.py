#!/usr/bin/env python3
"""Build a hash -> name table for PTLE resources (hash = CRC32 of the upper-cased name).

Collects every printable string (>= 3 chars) from the given files/directories (exe, extracted
resources), tries it and a few variants, and keeps those whose CRC matches a resource hash.
usage: names.py <index.ind> [--be] <out.csv> <sources...>
"""
import os, re, struct, sys, zlib
sys.path.insert(0, os.path.dirname(__file__))
from extract import read_index

def strings(data):
    for m in re.finditer(rb'[\x20-\x7e]{3,}', data):
        yield m.group()

def main():
    args = sys.argv[1:]
    be = '--be' in args
    args = [a for a in args if a != '--be']
    ind, out, srcs = args[0], args[1], args[2:]
    secs = read_index(ind, be)
    want = {}
    for name, ents in secs.items():
        for h, _, _ in ents:
            want.setdefault(h, set()).add(name)
    found = {}
    def tryname(s):
        for v in {s, s.split(b'.')[0], s.split(b'/')[-1], s.split(b'\\')[-1]}:
            v = v.strip()
            if not v: continue
            h = zlib.crc32(v.upper()) & 0xffffffff
            if h in want and h not in found:
                found[h] = v.decode('latin-1')
    files = []
    for s in srcs:
        if os.path.isdir(s):
            for root, _, fs in os.walk(s):
                files += [os.path.join(root, f) for f in fs]
        else:
            files.append(s)
    for f in files:
        data = open(f, 'rb').read()
        for s in strings(data):
            tryname(s)
            for part in re.split(rb'[ ,;:=()\[\]"\'<>|]+', s):
                if len(part) >= 3: tryname(part)
    with open(out, 'w') as fo:
        fo.write('hash,section,name\n')
        for h in sorted(want):
            fo.write(f'{h:08x},{"|".join(sorted(want[h]))},{found.get(h, "")}\n')
    tot = len(want)
    print(f'{len(found)}/{tot} names resolved')
    for name, ents in secs.items():
        n = sum(1 for h, _, _ in ents if h in found)
        print(f'  {name:14s} {n:5d}/{len(ents)}')

if __name__ == '__main__':
    main()
