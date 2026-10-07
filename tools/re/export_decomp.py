#!/usr/bin/env python3
"""
Export decompiled pseudo-C for the game, one file per original source file.

The Xbox debug prototype tells us which .cpp each matched function came from
(symbols/ptle_pc_full.csv, column source_file). This script decompiles those functions with
r2ghidra, with every known name applied (so calls read `Harry::DoMoveWalkRun(...)` instead of
`fcn.004d2260(...)`), and writes decomp/<source>.c. Functions with no known source file go to
decomp/_unsorted/<address range>.c in link order, 256 per file.

    python tools/re/export_decomp.py --file harrymove.cpp --file harry.cpp
    python tools/re/export_decomp.py --match "harry|beast"       # regex on the source file
    python tools/re/export_decomp.py --all                       # everything (takes hours)
    python tools/re/export_decomp.py --addr 0x4D2260 0x4CF440    # single functions to stdout

Needs radare2 with r2ghidra (see docs/how-it-works.md, section 16) and work/PITFALL_unpacked.exe
(tools/unpack/unpack.py). The output is a reading aid, not compilable source: the decompiler's
types are guesses, and the matching decomp (byte-identical C++) is a separate, long-term goal.
"""
import argparse
import collections
import csv
import math
import os
import re
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
EXE = os.path.join(ROOT, 'work', 'PITFALL_unpacked.exe')
SYMS = os.path.join(ROOT, 'symbols', 'ptle_pc_full.csv')
FIELDS = os.path.join(ROOT, 'symbols', 'ptle_pc_fields.csv')  # class,offset,name: this->name
MARK = '=====PTLEFUNC '  # no '@': r2 would parse it as an iterator


def load_symbols():
    rows = list(csv.DictReader(open(SYMS, newline='')))
    funcs = sorted((r for r in rows if r['kind'] == 'func'), key=lambda r: int(r['address'], 16))
    data = [r for r in rows if r['kind'] != 'func' and r['name']]
    return funcs, data


def r2_name(name):
    # r2 flag names: no spaces, no '::' (r2ghidra prints them back as written)
    return re.sub(r'[^A-Za-z0-9_.]', '_', name.replace('::', '__'))


def build_script(funcs, data, targets):
    """r2 commands: name everything, then decompile the targets with markers between them."""
    lines = ['e scr.color=0', 'e asm.bytes=false', 'e scr.utf8=false', 'e bin.relocs.apply=true',
             'e r2ghidra.indent=4', 'e r2ghidra.linelen=110', 'e r2ghidra.casts=false']
    for r in funcs:
        a = int(r['address'], 16)
        nm = r2_name(r['name']) if r['name'] else 'fcn_%08x' % a
        lines.append('af @ 0x%08x' % a)
        lines.append('afn %s @ 0x%08x' % (nm, a))
    for r in data:
        lines.append('f %s @ %s' % ('obj.' + r2_name(r['name']), r['address']))
    for r in targets:
        a = int(r['address'], 16)
        lines.append('?e %s0x%08x' % (MARK, a))
        lines.append('s 0x%08x' % a)
        lines.append('pdg')
    return '\n'.join(lines) + '\n'


def run_r2(script, timeout):
    with tempfile.NamedTemporaryFile('w', suffix='.r2', delete=False) as f:
        f.write(script)
        path = f.name
    try:
        p = subprocess.run(['r2', '-q', '-e', 'bin.cache=true', '-i', path, EXE], capture_output=True,
                           text=True, timeout=timeout, stdin=subprocess.DEVNULL)
        return p.stdout
    finally:
        os.unlink(path)


def split_output(out):
    res = {}
    cur = None
    buf = []
    for line in out.splitlines():
        if line.startswith(MARK):
            if cur is not None:
                res[cur] = '\n'.join(buf).strip()
            cur = int(line[len(MARK):], 16)
            buf = []
        elif cur is not None:
            buf.append(line)
    if cur is not None:
        res[cur] = '\n'.join(buf).strip()
    return res


class Rodata:
    """Read-only data of the exe, to show `*0x869e20` as the float constant it is."""

    def __init__(self):
        import pefile
        pe = pefile.PE(EXE, fast_load=True)
        self.secs = []
        base = pe.OPTIONAL_HEADER.ImageBase
        for sec in pe.sections:
            writable = sec.Characteristics & 0x80000000
            if not writable and not (sec.Characteristics & 0x20000000):  # not writable, not code
                self.secs.append((base + sec.VirtualAddress, sec.get_data()))

    def float_at(self, a):
        for va, data in self.secs:
            if va <= a and a + 4 <= va + len(data):
                v = struct.unpack_from('<f', data, a - va)[0]
                if math.isfinite(v) and (v == 0 or 1e-6 <= abs(v) <= 1e7):
                    t = ('%.7g' % v)
                    if len(t.replace('-', '').replace('.', '').rstrip('0')) <= 6:  # a "nice" literal
                        return t if ('.' in t or 'e' in t) else t + '.0'
                return None
        return None


def load_fields():
    fields = collections.defaultdict(dict)
    if os.path.exists(FIELDS):
        for r in csv.DictReader(open(FIELDS, newline='')):
            fields[r['class']][int(r['offset'], 16)] = r['name']
    return fields


FIELD_MAP = None


def file_classes(funcs):
    """source file -> class, when >= 80% of the file's named methods belong to that class
    (harrymove.cpp -> EIHarry): unnamed functions there are almost always methods of it too."""
    per = collections.defaultdict(collections.Counter)
    for r in funcs:
        if r['source_file'] and '::' in r['name']:
            per[r['source_file']][r['name'].split('::')[0]] += 1
    out = {}
    for sf, c in per.items():
        cls, n = c.most_common(1)[0]
        if n >= 3 and n >= 0.8 * sum(c.values()):
            out[sf] = cls
    return out


def polish(code, name, ro, cls_hint=None):
    """Readability passes over r2ghidra's output."""
    global FIELD_MAP
    if FIELD_MAP is None:
        FIELD_MAP = load_fields()
    cls = name.split('::')[0] if '::' in (name or '') else cls_hint
    if cls and 'in_ECX' in code:  # MSVC __thiscall: ECX is `this`
        code = re.sub(r'\bin_ECX\b', 'this', code)
        if '::' not in (name or ''):
            code = '// class %s inferred from the source file\n' % cls + code
        fm = FIELD_MAP.get(cls)
        if fm:  # *(this + 0x344) -> this->speed (known members, symbols/ptle_pc_fields.csv)
            # r2ghidra declares `this` either as a plain integer (byte offsets) or as a typed pointer
            # (`int *this`: this[0x53] and *(this + 0x53) count in 4-byte elements)
            scale = 1
            d = re.search(r'^\s*([A-Za-z_][\w ]*?)\s*(\*+)\s*this;', code, re.M)
            if d:
                base = d.group(1).split()[-1]
                scale = {'char': 1, 'uchar': 1, 'int8_t': 1, 'uint8_t': 1, 'bool': 1, 'byte': 1,
                         'short': 2, 'ushort': 2, 'int16_t': 2, 'uint16_t': 2,
                         'double': 8, 'longlong': 8, 'int64_t': 8, 'uint64_t': 8}.get(base, 4)
            def num(t):
                return int(t, 16) if t.startswith('0x') else int(t)
            def fld(m):
                off = num(m.group(1)) * scale
                return 'this->%s' % fm[off] if off in fm else m.group(0)
            code = re.sub(r'\*\(this \+ (0x[0-9a-f]+|\d+)\)', fld, code)
            if d:
                code = re.sub(r'\bthis\[(0x[0-9a-f]+|\d+)\]', fld, code)
    if ro:
        def lit(m):
            v = ro.float_at(int(m.group(1), 16))
            return '%sf/*@%s*/' % (v, m.group(1)[2:]) if v else m.group(0)
        code = re.sub(r'\*(0x[0-9a-f]{6})\b(?!\s*=[^=])', lit, code)
    return code


def header(title, rows):
    named = sum(1 for r in rows if r['name'])
    out = ['/*', ' * %s' % title,
           ' * Decompiled from PITFALL The Lost Expedition (PC, 2004) by tools/re/export_decomp.py.',
           ' * Pseudo-C for reading: types are the decompiler\'s guesses. %d functions, %d named.' % (len(rows), named),
           ' *', ' *   address    name (provenance, confidence)']
    for r in rows:
        out.append(' *   %s %s (%s, %s)' % (r['address'], r['name'] or '-', r['provenance'] or '-', r['confidence'] or '-'))
    out.append(' */\n')
    return '\n'.join(out)


def write_group(path, title, rows, code):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w') as f:
        f.write(header(title, rows))
        for r in rows:
            a = int(r['address'], 16)
            f.write('\n// ---- 0x%08x %s\n' % (a, r['name'] or ''))
            f.write(code.get(a, '// (decompilation failed)') + '\n')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--file', action='append', default=[], help='source file name (repeatable)')
    ap.add_argument('--match', help='regex on source file names')
    ap.add_argument('--all', action='store_true')
    ap.add_argument('--addr', nargs='*', help='decompile these addresses to stdout')
    ap.add_argument('--out', default=os.path.join(ROOT, 'decomp'))
    ap.add_argument('--batch', type=int, default=400, help='functions per r2 run')
    ap.add_argument('--timeout', type=int, default=3600)
    a = ap.parse_args()
    if not os.path.exists(EXE):
        sys.exit('missing %s: run tools/unpack/unpack.py first' % EXE)
    funcs, data = load_symbols()

    if a.addr:
        want = {int(x, 16) for x in a.addr}
        targets = [r for r in funcs if int(r['address'], 16) in want]
        code = split_output(run_r2(build_script(funcs, data, targets), a.timeout))
        ro = Rodata()
        for r in targets:
            ad = int(r['address'], 16)
            print('// ---- 0x%08x %s\n%s\n' % (ad, r['name'], polish(code.get(ad, '// (failed)'), r['name'], ro)))
        return

    groups = collections.OrderedDict()
    unsorted = []
    for r in funcs:
        sf = r['source_file']
        if sf:
            if a.all or sf in a.file or (a.match and re.search(a.match, sf, re.I)):
                groups.setdefault(sf, []).append(r)
        elif a.all:
            unsorted.append(r)
    for i in range(0, len(unsorted), 256):
        chunk = unsorted[i:i + 256]
        groups['_unsorted/%s-%s' % (chunk[0]['address'], chunk[-1]['address'])] = chunk
    if not groups:
        sys.exit('nothing selected (see --help)')

    targets = [r for rows in groups.values() for r in rows]
    print('decompiling %d functions in %d files' % (len(targets), len(groups)), file=sys.stderr)
    code = {}
    for i in range(0, len(targets), a.batch):
        part = targets[i:i + a.batch]
        code.update(split_output(run_r2(build_script(funcs, data, part), a.timeout)))
        print('  %d/%d' % (min(i + a.batch, len(targets)), len(targets)), file=sys.stderr)
    ro = Rodata()
    hints = file_classes(funcs)
    for r in targets:
        ad = int(r['address'], 16)
        if ad in code:
            code[ad] = polish(code[ad], r['name'], ro, hints.get(r['source_file']))
    for sf, rows in groups.items():
        name = sf.replace('\\', '/')
        if not name.startswith('_unsorted/'):
            name = os.path.splitext(name)[0] + '.c'
        else:
            name += '.c'
        write_group(os.path.join(a.out, name), sf, rows, code)
    print('wrote %s' % a.out, file=sys.stderr)


if __name__ == '__main__':
    main()
