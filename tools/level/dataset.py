#!/usr/bin/env python3
"""Level datasets (Datasets section of the archives): every resource one level needs, in one blob.

Layout (PC, little-endian):
    u32 ?, u32 ?, u32 ?(0xB00?), u32 nameLen?  -- header, then the level name, NUL-terminated
    then sections, each:  name\\0  u32 count  count x {u32 hash, u32 size, u32 padLen, zero[padLen], data[size]}
(the padding puts Samples and Sounds data on 64-byte boundaries of the dataset; build() recomputes it.
 Entries are kept as [hash, data, b''], the last item for compatibility.)
Section names are the archive sections (Scripts, Samples, Sounds, Textures, Shaders,
ParticleTypes, Animations, Models, Characters, QuickDatas, Levels); the loader reads them in order.

usage: dataset.py list <file>
       dataset.py extract <file> <outdir>
"""
import os, struct, sys

SECTIONS = ['Scripts', 'Samples', 'Sounds', 'Textures', 'Shaders', 'ParticleTypes', 'Animations',
            'Models', 'Characters', 'QuickDatas', 'Levels', 'Fonts', 'Binaries']


class Dataset:
    def __init__(self, blob):
        self.blob = blob
        # header: 12 bytes, then u32 length? then the name
        i = 12
        n = struct.unpack_from('<I', blob, 9)[0]
        self.head = blob[:13]
        e = blob.index(b'\0', 13)
        self.name = blob[13:e].decode('latin1')
        p = e + 1
        self.sections = []  # [name, [[hash, data, b'']]]
        while p < len(blob):
            e = blob.index(b'\0', p)
            sname = blob[p:e].decode('latin1')
            if sname not in SECTIONS:
                raise ValueError('unknown section %r at %#x' % (sname, p))
            p = e + 1
            cnt = struct.unpack_from('<I', blob, p)[0]
            p += 4
            items = []
            for _ in range(cnt):
                h, sz, xl = struct.unpack_from('<III', blob, p)
                items.append([h, blob[p + 12 + xl:p + 12 + xl + sz], b''])
                p += 12 + sz + xl
            self.sections.append([sname, items])

    def section(self, name):
        for s in self.sections:
            if s[0] == name:
                return s[1]
        return None

    def build(self):
        out = [self.head, self.name.encode('latin1') + b'\0']
        pos = len(out[0]) + len(out[1])
        for sname, items in self.sections:
            out.append(sname.encode() + b'\0' + struct.pack('<I', len(items)))
            pos += len(out[-1])
            for h, data, _ in items:
                pad = (-(pos + 12)) % 64 if sname in ('Samples', 'Sounds') else 0
                out.append(struct.pack('<III', h, len(data), pad) + b'\0' * pad + data)
                pos += len(out[-1])
        return b''.join(out)


def main():
    if len(sys.argv) < 3:
        print(__doc__); sys.exit(1)
    ds = Dataset(open(sys.argv[2], 'rb').read())
    if sys.argv[1] == 'list':
        print('level', ds.name, 'header', ds.head.hex())
        for sname, items in ds.sections:
            print('%-14s %4d items %10d bytes' % (sname, len(items), sum(len(d) for _, d, _ in items)))
            for h, d, x in items:
                print('    %08x %9d  %s' % (h, len(d), x.split(b'\0')[0].decode('latin1')))
    elif sys.argv[1] == 'extract':
        for sname, items in ds.sections:
            od = os.path.join(sys.argv[3], sname); os.makedirs(od, exist_ok=True)
            for h, d, x in items:
                open(os.path.join(od, '%08x.bin' % h), 'wb').write(d)


if __name__ == '__main__':
    main()
