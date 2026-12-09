import json, sys
levels = json.load(open(sys.argv[1])); out = sys.argv[2]
# known original group numbers (step 9976 output): records -> group index
known = {'5511c46c': {0: [32,4], 2: [137,4], 3: [390,4294967295], 4: [90,4,91,4,86,4,80,4,75,4], 5: [114,4,114,4,114,4], 6: [157,16], 8: [190,28], 9: [49,4]*5, 10: [116,4,116,4], 11: [48,4,48,4], 12: [157,4294967295,157,28], 13: [16,4294967295]},
         '5511c46c-proto': {0: [32,4], 2: [137,4], 3: [411,4294967295], 4: [90,4,91,4,86,4,80,4,75,4], 5: [114,4,114,4,114,4], 6: [157,4], 8: [190,28], 9: [49,4]*5, 10: [48,4,48,4], 11: [157,4294967295,157,28], 12: [16,4294967295]}}
lines = ['// Exact record sizes of the game instances of every level file (tools/re/instindex.py: the',
         "// game's own readers run in an emulator over a memory snapshot). Generated: do not edit.", '#pragma once',
         '#include <cstdint>', 'namespace studio {',
         'struct IdxGroup { const char* cls; uint16_t ver; uint32_t count; const uint32_t* rec; };',
         '// rec: count pairs (size, position offset or 0xFFFFFFFF); groups the readers could not run are left out',
         'struct IdxLevel { uint32_t hash; bool proto; uint32_t groups; const IdxGroup* g; };']
lv = []
for h, proto, gs in levels:
    key = h + ('-proto' if proto else ''); ident = key.replace('-', '_')
    kn = known.get(key, {}); inv = {tuple(v): k for k, v in kn.items()}
    names = []; nxt = 0
    for name, ver, cnt, rec in gs:
        gi = inv.get(tuple(rec), nxt)
        if gi < nxt: gi = nxt
        nxt = gi + 1
        arr = 'kR_%s_%d' % (ident, gi)
        lines.append('inline const uint32_t %s[] = {%s};' % (arr, ','.join(str(x) for x in rec)))
        names.append('{"%s",%d,%d,%s}' % (name, ver, cnt, arr))
    lines.append('inline const IdxGroup kG_%s[] = {%s};' % (ident, ','.join(names)))
    lv.append('{0x%s,%s,%d,kG_%s}' % (h, 'true' if proto else 'false', len(gs), ident))
lines.append('inline const IdxLevel kIndex[] = {%s};' % ','.join(lv))
lines.append('inline const uint32_t kIndexCount = %d;' % len(lv))
lines += ['}  // namespace studio', '']
open(out, 'w').write('\n'.join(lines))
