#!/usr/bin/env python3
"""Inspect index.ind: header = count N, N offsets, total size; sections alternate name / table."""
import struct, sys
d = open(sys.argv[1], 'rb').read()
be = len(sys.argv) > 2 and sys.argv[2] == 'be'
E = '>' if be else '<'
n = struct.unpack_from(E + 'I', d, 0)[0]
offs = struct.unpack_from(E + '%dI' % (n + 1), d, 4)
print('count', n, 'offsets', [hex(o) for o in offs])
for i in range(0, n, 2):
    name = d[offs[i]:offs[i + 1]].split(b'\0')[0].decode()
    t = offs[i + 1]
    end = offs[i + 2] if i + 2 <= n else len(d)
    cnt = struct.unpack_from(E + 'I', d, t)[0]
    size = end - t - 4
    print(f'{name:12s} entries {cnt:6d} table bytes {size} ({size / max(cnt,1):.1f}/entry)')
    a = struct.unpack_from(E + '%dI' % min(cnt, 4), d, t + 4)
    b = struct.unpack_from(E + '%dI' % min(cnt, 4), d, t + 4 + cnt * 4)
    c = struct.unpack_from(E + '%dI' % min(cnt, 4), d, t + 4 + cnt * 8) if size >= cnt * 12 else ()
    print('   A', [hex(x) for x in a], 'B', [hex(x) for x in b], 'C', [hex(x) for x in c])
