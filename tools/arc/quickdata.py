#!/usr/bin/env python3
"""Parse / dump PTLE QuickData (.qdp) tables from the QuickDatas section.

Container (all u32, little-endian on PC/Xbox, big-endian on Wii):

  file header (0x18):  hdrSize(=0x18) dataOfs dataSize relocOfs relocSize origBase(=0x00500000)
  sub-headers:         (dataOfs-0x18)/0x18 more 0x18-byte headers, same layout, describing optional
                       extra chunks (PC: at most one, the localised-string chunk; loader 0x63ADB0
                       picks one by index, appends it at align4(dataSize) in the same allocation)
  data blob:           dataSize bytes at dataOfs, loaded verbatim; every pointer inside is stored as
                       0x00500000 + offset-into-blob and is fixed up by adding (alloc - 0x500000)
  reloc stream:        relocSize/4 u32 at relocOfs (loader 0x63B0B0), each word w:
                         w&3==0: patch 1 dword at blob+w
                         w&3==1: next word = offset; patch (w>>2) consecutive dwords there
                         w&3==2: patch 2 dwords at blob+(w&~3)
                         w&3==3: patch 3 dwords at blob+(w&~3)

Blob root (the "project", ERQuickDataProject):
  +0  char *qdpPath            e.g. "c:\\eor\\projects\\pitfall\\qdata\\beasts\\explorer\\explorer.qdp"
  +4  u32   numTables
  +8  Table tables[numTables], 0x14 each:
        char  *name            C struct/type name of a row, e.g. "EBeastStateInfo"; tables are
                               sorted by name (strcmp binary search)
        void  *rows            row array
        char **rowNames        sorted row-name array (binary search 0x63A770 / 0x63A8D0), may be 0
        u32    numRows
        u32    rowSize         (0 => 1); code asserts rowSize >= sizeof(Type)

Field names/types are NOT stored: a row is a raw C struct. Pointers are known exactly from the
reloc stream; everything else is typed heuristically (float / int / hash / string ptr / row ref).
Optional per-table schemas (SCHEMAS below) give real field names where they were recovered
from code.

usage:
  quickdata.py dump <file.bin> [--be] [--table NAME] [--row NAME] [--raw]
  quickdata.py list <dir> [--be]                         table summary for a QuickDatas dir
  quickdata.py diff <a.bin> <b.bin> [--be-a] [--be-b] [--table NAME]   field-level compare
"""
import argparse
import os
import struct
import sys
import zlib

BASE = 0x00500000

# Known schemas: table name -> list of (offset, fieldname, type) ; type in f,i,u,x,s,p,b
SCHEMAS = {}


class QD:
    def __init__(self, data, be=False, sub=0):
        self.E = E = '>' if be else '<'
        self.be = be
        h = struct.unpack_from(E + '6I', data, 0)
        if h[0] != 0x18:
            raise ValueError('not a QuickData (hdr=%#x)' % h[0])
        self.hdr = h
        nsub = (h[1] - 0x18) // 0x18
        self.subs = [struct.unpack_from(E + '6I', data, 0x18 + 0x18 * i) for i in range(nsub)]
        _, dofs, dsize, rofs, rsize, obase = h
        self.obase = obase
        mem = bytearray(data[dofs:dofs + dsize])
        self.ptrs = set(self._relocs(data, rofs, rsize, 0))
        self.main_size = dsize
        self.sub_base = None
        if self.subs and 0 <= sub < len(self.subs):
            s = self.subs[sub]
            off = (dsize + 3) & ~3
            mem += b'\0' * (off - len(mem))
            mem += data[s[1]:s[1] + s[2]]
            self.sub_base = off
            self.ptrs |= set(self._relocs(data, s[3], s[4], off))
        self.mem = bytes(mem)
        self._parse_root()

    def _relocs(self, data, ofs, size, add):
        w = struct.unpack_from(self.E + '%dI' % (size // 4), data, ofs)
        i = 0
        out = []
        while i < len(w):
            v = w[i]
            i += 1
            t = v & 3
            if t == 0:
                out.append(v + add)
            elif t == 1:
                n, o = v >> 2, w[i]
                i += 1
                out += [add + o + 4 * k for k in range(n)]
            else:
                b = v & ~3
                out += [add + b + 4 * k for k in range(t)]
        return out

    # --- memory helpers
    def u32(self, o):
        return struct.unpack_from(self.E + 'I', self.mem, o)[0]

    def f32(self, o):
        return struct.unpack_from(self.E + 'f', self.mem, o)[0]

    def ptr(self, o):
        """offset of the pointee, or None if the word at o is not a relocated pointer"""
        if o not in self.ptrs:
            return None
        v = self.u32(o)
        return v - self.obase if v else None

    def cstr(self, o):
        if o is None or o < 0 or o >= len(self.mem):
            return None
        e = self.mem.find(b'\0', o)
        return self.mem[o:e].decode('latin1')

    def _parse_root(self):
        self.path = self.cstr(self.ptr(0))
        n = self.u32(4)
        self.tables = []
        for i in range(n):
            b = 8 + 0x14 * i
            name = self.cstr(self.ptr(b))
            rows = self.ptr(b + 4)
            rn = self.ptr(b + 8)
            cnt, rs = self.u32(b + 12), self.u32(b + 16)
            rs1 = rs or 1
            names = [self.cstr(self.ptr(rn + 4 * k)) for k in range(cnt)] if rn is not None else [None] * cnt
            self.tables.append(dict(name=name, rows=rows, rownames_ofs=rn, count=cnt, rowsize=rs,
                                    rs1=rs1, names=names))
        # string pool = from the first table-name string onwards (strings are pooled after all rows)
        self.strpool = min([self.ptr(8 + 0x14 * i) for i in range(n)] + [self.ptr(0)])

    @property
    def stem(self):
        if not self.path:
            return None
        return self.path.replace('\\', '/').split('/')[-1].rsplit('.', 1)[0]

    def table(self, name):
        for t in self.tables:
            if t['name'] == name:
                return t
        return None

    def where(self, off):
        """map a blob offset to (table, row index, offset inside row)"""
        for t in self.tables:
            if t['rows'] is not None and t['rows'] <= off < t['rows'] + t['count'] * t['rs1']:
                r, k = divmod(off - t['rows'], t['rs1'])
                return t, r, k
        return None

    def row(self, t, r):
        return t['rows'] + r * t['rs1']

    # --- typing
    def describe(self, o, hashes=None, raw=False):
        v = self.u32(o)
        if o in self.ptrs:
            p = self.ptr(o)
            if p is None:
                return 'p', 'NULL'
            if p >= self.strpool or (self.sub_base is not None and p >= self.sub_base):
                s = self.cstr(p)
                if s is not None:
                    return 's', repr(s)
            w = self.where(p)
            if w:
                t, r, k = w
                rn = t['names'][r]
                return 'p', '&%s[%s]%s' % (t['name'], repr(rn) if rn else r, ('+%#x' % k) if k else '')
            return 'p', 'ptr(+%#x)' % p
        if raw:
            return 'x', '%08x' % v
        if v == 0:
            return 'z', '0'
        f = self.f32(o)
        e = (v >> 23) & 0xff
        if 0x60 <= e <= 0x9a and f == f:  # |f| roughly 1e-10 .. 1e8
            # reject floats that are obviously small ints or hashes
            if not (v < 0x10000):
                return 'f', ('%.7g' % f)
        if v < 0x100000 or v > 0xfff00000:
            return 'i', str(struct.unpack('<i', struct.pack('<I', v))[0])
        if hashes and v in hashes:
            return 'h', '%08x(%s)' % (v, hashes[v])
        return 'x', '%08x' % v


def load_hashes(qd=None):
    h = {}
    here = os.path.dirname(os.path.abspath(__file__))
    for csv in ('/home/claude/extract/pc_names.csv', '/home/claude/extract/wii_names.csv'):
        if os.path.exists(csv):
            for line in open(csv, encoding='latin1'):
                p = line.rstrip('\n').split(',', 2)
                if len(p) == 3 and p[2] and len(p[0]) == 8:
                    try:
                        h[int(p[0], 16)] = p[2]
                    except ValueError:
                        pass
    if qd is not None:
        # every string in the blob, crc'd upper-cased (the engine's name hash) and as-is
        import re
        for m in re.finditer(rb'[\x20-\x7e]{2,}', qd.mem):
            s = m.group().decode('latin1')
            for v in (s.upper(), s):
                h.setdefault(zlib.crc32(v.encode('latin1')) & 0xffffffff, s)
    return h


def dump(qd, table=None, rowname=None, raw=False, out=sys.stdout):
    hashes = load_hashes(qd)
    print('# %s  (%s, %d tables, blob %#x, %d pointers%s)' % (
        qd.path, 'BE' if qd.be else 'LE', len(qd.tables), len(qd.mem), len(qd.ptrs),
        ', sub-chunk @%#x' % qd.sub_base if qd.sub_base is not None else ''), file=out)
    for t in qd.tables:
        if table and t['name'] != table:
            continue
        print('\n[%s] rows=%d rowsize=%#x at +%#x' % (t['name'], t['count'], t['rowsize'],
                                                      t['rows'] if t['rows'] is not None else -1), file=out)
        schema = {o: (n, ty) for o, n, ty in SCHEMAS.get(t['name'], [])}
        for r in range(t['count']):
            rn = t['names'][r]
            if rowname and rn != rowname:
                continue
            b = qd.row(t, r)
            print('  row %d %s' % (r, repr(rn) if rn else ''), file=out)
            for k in range(0, t['rs1'] - t['rs1'] % 4, 4):
                ty, s = qd.describe(b + k, hashes, raw)
                if ty == 'z' and k not in schema:
                    continue
                nm = schema.get(k, ('', ''))[0]
                if k in schema and schema[k][1] == 'f' and b + k not in qd.ptrs:
                    s = '%.7g' % qd.f32(b + k)
                print('    +%03x %-24s %s %s' % (k, nm, ty, s), file=out)


def row_words(qd, t, r):
    b = qd.row(t, r)
    return [(k, qd.u32(b + k), (b + k) in qd.ptrs) for k in range(0, t['rs1'] - t['rs1'] % 4, 4)]


def diff(a, b, table=None, out=sys.stdout):
    ha, hb = load_hashes(a), load_hashes(b)
    names_a = {t['name'] for t in a.tables}
    names_b = {t['name'] for t in b.tables}
    for n in sorted(names_a - names_b):
        print('only in A: table %s' % n, file=out)
    for n in sorted(names_b - names_a):
        print('only in B: table %s' % n, file=out)
    for ta in a.tables:
        tb = b.table(ta['name'])
        if tb is None or (table and ta['name'] != table):
            continue
        hdr = False

        def H():
            nonlocal hdr
            if not hdr:
                print('\n[%s] A rows=%d size=%#x | B rows=%d size=%#x' % (
                    ta['name'], ta['count'], ta['rowsize'], tb['count'], tb['rowsize']), file=out)
                hdr = True
        if ta['rowsize'] != tb['rowsize']:
            H()
        ra = {n if n else i: i for i, n in enumerate(ta['names'])}
        rb = {n if n else i: i for i, n in enumerate(tb['names'])}
        for k in ra:
            if k not in rb:
                H(); print('  - row %r only in A' % (k,), file=out)
        for k in rb:
            if k not in ra:
                H(); print('  + row %r only in B' % (k,), file=out)
        for k in ra:
            if k not in rb:
                continue
            ia, ib = ra[k], rb[k]
            pa, pb = a.row(ta, ia), b.row(tb, ib)
            n = min(ta['rs1'], tb['rs1'])
            lines = []
            for o in range(0, n - n % 4, 4):
                sa = a.describe(pa + o, ha)[1]
                sb = b.describe(pb + o, hb)[1]
                if sa != sb:
                    lines.append('    +%03x  %s  ->  %s' % (o, sa, sb))
            if lines:
                H(); print('  row %r' % (k,), file=out)
                print('\n'.join(lines), file=out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('cmd', choices=['dump', 'list', 'diff'])
    ap.add_argument('paths', nargs='+')
    ap.add_argument('--be', action='store_true', help='big-endian (Wii)')
    ap.add_argument('--be-a', action='store_true')
    ap.add_argument('--be-b', action='store_true')
    ap.add_argument('--table')
    ap.add_argument('--row')
    ap.add_argument('--raw', action='store_true')
    ap.add_argument('--sub', type=int, default=0, help='sub-chunk (language) index')
    a = ap.parse_args()
    if a.cmd == 'dump':
        for p in a.paths:
            dump(QD(open(p, 'rb').read(), a.be, a.sub), a.table, a.row, a.raw)
    elif a.cmd == 'list':
        d = a.paths[0]
        for f in sorted(os.listdir(d)):
            q = QD(open(os.path.join(d, f), 'rb').read(), a.be, a.sub)
            print('%s %-24s %s' % (f[:8], q.stem, ' '.join('%s(%dx%#x)' % (t['name'], t['count'], t['rowsize'])
                                                            for t in q.tables)))
    elif a.cmd == 'diff':
        A = QD(open(a.paths[0], 'rb').read(), a.be_a, a.sub)
        B = QD(open(a.paths[1], 'rb').read(), a.be_b, a.sub)
        diff(A, B, a.table)


if __name__ == '__main__':
    main()
