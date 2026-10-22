#!/usr/bin/env python3
"""Convert a compiled script of the Wii version (Pitfall: The Big Adventure, big-endian) to the PC's
format.

usage: wii2pc.py <wii script.bin> <out.bin>

A script resource is a storable graph (tools/level/storable.py): u32 N, groups {u32 class, u16
version, u32 count}, the objects (each followed by 0xB7), u32 root. Classes in scripts:
    1AFAC8D1  the script: name, u32 n + n commands, u32 m + m constant slots, u32
    3D002228 / 56CF054E / 4CED2E3C  resource hash / int / float constants (4 bytes)
    3131E195  string constants (zero-terminated)
The Wii's native table 6 has one function more at index 390 (its control hints): later indices are
moved down by one; a script calling 6:390 itself can't run on the PC and is refused.
The launcher does the same for the scripts worth having (src/launcher/ports.cpp).
"""
import struct, sys

SCRIPT, STRING = 0x1AFAC8D1, 0x3131E195
FOUR = {0x3D002228, 0x56CF054E, 0x4CED2E3C}


def parse(d, e):
    p = 0
    def u(f):
        nonlocal p
        v = struct.unpack_from(e + f, d, p)
        p += struct.calcsize(e + f)
        return v
    n, = u('I')
    groups, tot = [], 0
    while tot < n:
        g = u('IHI')
        groups.append(g)
        tot += g[2]
    objs = []
    for cls, ver, cnt in groups:
        for _ in range(cnt):
            if cls == SCRIPT:
                z = d.index(b'\0', p); name = d[p:z]; p = z + 1
                nc, = u('I'); cmds = u('%dI' % nc)
                m, = u('I'); slots = u('%dI' % m)
                ex, = u('I')
                objs.append(('script', name, cmds, slots, ex))
            elif cls in FOUR:
                objs.append(('u32', u('I')[0]))
            elif cls == STRING:
                z = d.index(b'\0', p); objs.append(('str', d[p:z])); p = z + 1
            else:
                raise SystemExit('unknown class %08x' % cls)
            if d[p] != 0xB7:
                raise SystemExit('object end mark missing at 0x%x' % p)
            p += 1
    root, = u('I')
    if p != len(d):
        raise SystemExit('trailing bytes')
    return n, groups, objs, root


def emit(n, groups, objs, root, e):
    o = [struct.pack(e + 'I', n)] + [struct.pack(e + 'IHI', *g) for g in groups]
    for ob in objs:
        if ob[0] == 'script':
            _, name, cmds, slots, ex = ob
            o += [name + b'\0', struct.pack(e + 'I%dI' % len(cmds), len(cmds), *cmds),
                  struct.pack(e + 'I%dI' % len(slots), len(slots), *slots), struct.pack(e + 'I', ex)]
        elif ob[0] == 'u32':
            o.append(struct.pack(e + 'I', ob[1]))
        else:
            o.append(ob[1] + b'\0')
        o.append(b'\xb7')
    o.append(struct.pack(e + 'I', root))
    return b''.join(o)


def remap(cmds):
    out = []
    for c in cmds:
        if c & 0xF == 8 and c >> 24 == 6:
            idx = (c >> 4) & 0xFFFFF
            if idx == 390:
                raise SystemExit('calls a Wii-only native function (6:390)')
            if idx > 390:
                c = (6 << 24) | ((idx - 1) << 4) | 8
        out.append(c)
    return tuple(out)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    n, groups, objs, root = parse(open(sys.argv[1], 'rb').read(), '>')
    objs = [(o[0], o[1], remap(o[2]), o[3], o[4]) if o[0] == 'script' else o for o in objs]
    open(sys.argv[2], 'wb').write(emit(n, groups, objs, root, '<'))


if __name__ == '__main__':
    main()
