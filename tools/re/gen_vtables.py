#!/usr/bin/env python3
"""Generate src/game/vtables_gen.h (vtable address -> EI* instance class) from symbols/ptle_pc_full.csv.

Every virtual named "<Class>::vfNN" in the symbol table carries "vtable 0x........" in its
comment; the class seen most often for a vtable names it. Entries already in the header that the
symbol table doesn't name (found by scanning constructors for "mov [reg], imm32" vtable stores)
are kept. Only EI* classes (level instances)
are kept: the object editor (src/qol/objedit.cpp) uses the table to name instances.

usage: tools/re/gen_vtables.py [repo root]
"""
import collections, csv, os, re, sys

root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..', '..')
votes = collections.defaultdict(collections.Counter)
with open(os.path.join(root, 'symbols', 'ptle_pc_full.csv'), newline='') as f:
    for row in csv.reader(f):
        if len(row) < 5:
            continue
        m = re.search(r'vtable 0x([0-9A-Fa-f]{8})', row[4])
        c = re.match(r'(EI\w+)::', row[1])
        if m and c:
            votes[int(m.group(1), 16)][c.group(1)] += 1
path = os.path.join(root, 'src', 'game', 'vtables_gen.h')
keep = {}
if os.path.exists(path):
    for vt, name in re.findall(r'\{0x([0-9A-F]+), "(\w+)"\}', open(path).read()):
        keep[int(vt, 16)] = name
names = {vt: c.most_common(1)[0][0] for vt, c in votes.items()}
for vt, name in keep.items():
    names.setdefault(vt, name)
out = ['// Generated from symbols/ptle_pc_full.csv by tools/re/gen_vtables.py: vtable -> class (EI* instances).',
       '#pragma once', '#include <cstddef>', '#include <cstdint>', '', 'namespace vtables {',
       'struct Entry {', '    uint32_t vt;', '    const char* name;', '};', 'inline const Entry kInstanceClasses[] = {']
for vt in sorted(names):
    out.append('    {0x%06X, "%s"},' % (vt, names[vt]))
out += ['};', '', 'inline const char* ClassOf(uint32_t vt) {',
        '    size_t lo = 0, hi = sizeof(kInstanceClasses) / sizeof(kInstanceClasses[0]);',
        '    while (lo < hi) {', '        const size_t mid = (lo + hi) / 2;',
        '        if (kInstanceClasses[mid].vt == vt) return kInstanceClasses[mid].name;',
        '        if (kInstanceClasses[mid].vt < vt) lo = mid + 1;', '        else hi = mid;', '    }',
        '    return nullptr;', '}', '}  // namespace vtables', '']
open(path, 'w', newline='\n').write('\n'.join(out))
print('%s: %d vtables' % (os.path.normpath(path), len(names)))
