#!/usr/bin/env python3
"""Extract PTLE resource archives (PC little-endian, Wii big-endian).

index.ind: u32 N, u32 offsets[N+1] (last = file size); N/2 sections, each a name (padded string)
followed by a table: u32 count, u32 hash[count] (sorted), {u32 offset, u32 size}[count].
Each section maps to one .arc file (8.3 name of the section); offsets are into that file.

usage: extract.py <data dir> <out dir> [--be] [--index f_index.ind] [--only Section,...] [--list]
"""
import argparse, collections, os, struct

ARC = {'Levels': 'levels', 'QuickDatas': 'quickdat', 'Characters': 'characte', 'Models': 'models',
       'Animations': 'animatio', 'Fonts': 'fonts', 'Movies': 'movies', 'ParticleTypes': 'particle',
       'Shaders': 'shaders', 'Textures': 'textures', 'Sounds': 'sounds', 'Binaries': 'binaries',
       'Samples': 'samples', 'AudioStreams': 'audiostr', 'Scripts': 'scripts', 'Datasets': 'datasets'}


def read_index(path, be):
    d = open(path, 'rb').read()
    E = '>' if be else '<'
    n = struct.unpack_from(E + 'I', d, 0)[0]
    offs = struct.unpack_from(E + '%dI' % (n + 1), d, 4)
    secs = collections.OrderedDict()
    for i in range(0, n, 2):
        name = d[offs[i]:offs[i + 1]].split(b'\0')[0].decode()
        t = offs[i + 1]
        cnt = struct.unpack_from(E + 'I', d, t)[0]
        hashes = struct.unpack_from(E + '%dI' % cnt, d, t + 4)
        pairs = struct.unpack_from(E + '%dI' % (cnt * 2), d, t + 4 + cnt * 4)
        secs[name] = [(hashes[k], pairs[2 * k], pairs[2 * k + 1]) for k in range(cnt)]
    return secs


def find_arc(data, stem, prefix=''):
    for f in os.listdir(data):
        if f.lower() == (prefix + stem)[:8].lower() + '.arc' or f.lower() == (prefix + stem).lower() + '.arc':
            return os.path.join(data, f)
    return None


def read_resource(data, section, h, be=False):
    """one resource's bytes, by section name and hash"""
    secs = read_index(os.path.join(data, 'index.ind'), be)
    arc = find_arc(data, ARC.get(section, section.lower()))
    for hh, off, size in secs[section]:
        if hh == h:
            with open(arc, 'rb') as f:
                f.seek(off)
                return f.read(size)
    raise KeyError('%s/%08x not in the archives' % (section, h))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('data'); ap.add_argument('out')
    ap.add_argument('--be', action='store_true'); ap.add_argument('--index', default='index.ind')
    ap.add_argument('--prefix', default='', help="arc name prefix, e.g. 'f_' for the Wii French set")
    ap.add_argument('--only', default=''); ap.add_argument('--list', action='store_true')
    a = ap.parse_args()
    secs = read_index(os.path.join(a.data, a.index), a.be)
    only = set(a.only.split(',')) if a.only else None
    for name, entries in secs.items():
        if only and name not in only:
            continue
        stem = ARC.get(name, name.lower())
        arc = find_arc(a.data, stem, a.prefix) or find_arc(a.data, stem)
        total = sum(e[2] for e in entries)
        print(f'{name:14s} {len(entries):5d} files {total:12d} bytes  <- {arc}')
        if a.list or not arc or os.path.getsize(arc) == 0:
            continue
        od = os.path.join(a.out, name)
        os.makedirs(od, exist_ok=True)
        with open(arc, 'rb') as f:
            for h, off, size in entries:
                f.seek(off)
                open(os.path.join(od, f'{h:08x}.bin'), 'wb').write(f.read(size))


if __name__ == '__main__':
    main()
