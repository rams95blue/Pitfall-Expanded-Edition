"""Split the game-instance records of level files exactly, with the game's own code (emu.py).

A level's game instances (ERLevel::ReadGameInstances 0x625C20) are groups of records of one class;
the records have no size of their own, so a tool cannot tell where one ends without each class's
reader. This runs them: per record, the class's factory (the class descriptor's first slot) makes
an object, 0x624AC0(object, stream) reads the record, and the stream position afterwards is where
the next record starts. GetPosition (vtable +0x88) then says where the instance stands, and the
record is searched for those three floats (the position's offset inside the record, for editors).

Writes an index (src/studio/instindex_data.h via --header, or JSON):
    per level hash: per group (class, version): per record: size, position offset (-1 = none), x, y, z

usage: instindex.py <out.json> <level.bin>...          (level files: Levels/<hash>.bin, proto .lvl)
       instindex.py --header <in.json> <out.h>
"""
import json, os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

END = 0x900DBEEF


def instances_offset(data):
    """the game-instance section: the last offset where the group headers chain up to the end"""
    best = None
    for p in range(len(data) - 8, 3, -1):
        total = struct.unpack_from('<I', data, p)[0]
        if total == 0 or total > 20000:
            continue
        q, n, ok = p + 4, 0, True
        while n < total:
            e = data.find(b'\0', q, q + 64)
            if e < 0 or e == q:
                ok = False
                break
            name = data[q:e]
            if not all(65 <= c < 123 for c in name) or not name.startswith(b'E'):
                ok = False
                break
            q = e + 1
            if q + 10 > len(data):
                ok = False
                break
            ver, cnt, size = struct.unpack_from('<HII', data, q)
            q += 10 + size
            if q + 4 > len(data) or struct.unpack_from('<I', data, q)[0] != END:
                ok = False
                break
            q += 4
            n += cnt
        if ok and n == total and q == len(data):
            return p
    return best


def groups(data, p):
    total = struct.unpack_from('<I', data, p)[0]
    q, n, out = p + 4, 0, []
    while n < total:
        e = data.find(b'\0', q)
        name = data[q:e].decode('latin1')
        q = e + 1
        ver, cnt, size = struct.unpack_from('<HII', data, q)
        q += 10
        out.append((name, ver, cnt, q, size))
        q += size + 4
        n += cnt
    return out


def main():
    if sys.argv[1] == '--header':
        return header(sys.argv[2], sys.argv[3])
    from emu import Emu
    cls = {c['name']: c for c in json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'classreg.json')))}
    out_path, files = sys.argv[1], sys.argv[2:]
    result = json.load(open(out_path)) if os.path.exists(out_path) else {}
    e = Emu(quiet=True)
    # the same stubs trace_reads.py uses: quickdata lookups, world registration
    for a, pop in {0x621120: 12, 0x6de510: 0, 0x6ddd90: 0, 0x658750: 0, 0x701130: 4}.items():
        e.stub(a, lambda em, pop=pop: (0, pop))
    # Characters' constructors ask the world for things that do not exist at the title screen (the
    # snapshot): a call through a missing object's vtable lands at a small address. Such a page is
    # mapped full of `ret`: the call returns at once (the caller's frame pointer keeps the stack right).
    from unicorn import UC_HOOK_MEM_FETCH_UNMAPPED, UcError
    def low_fetch(uc, access, addr, size, value, ud):
        if addr >= 0x100000:
            return False
        page = addr & ~0xFFF
        try:
            uc.mem_map(page, 0x1000)
        except UcError:
            return False
        uc.mem_write(page, b'\xc3' * 0x1000)
        return True
    e.uc.hook_add(UC_HOOK_MEM_FETCH_UNMAPPED, low_fetch)
    # stubbed threading primitives the water patch makes
    from emu import Emu as _E
    _E.API.update({'CreateSemaphoreA': (4, 1), 'CreateEventA': (4, 1), 'CreateMutexA': (3, 1), 'CloseHandle': (1, 1)})
    from unicorn import UC_PROT_ALL
    # the bump allocator never frees: give it 1 GB more, and start each level where the first
    # level's objects end (classes' lazily made statics stay; later levels' objects reuse the rest)
    e.uc.mem_map(0xB0000000, 0x40000000, UC_PROT_ALL)
    mark = None
    for f in files:
        base = os.path.basename(f)
        if mark is not None:
            e.heap = mark
        key = base.split('.')[0] + ('-proto' if base.endswith('.lvl') else '')
        if key in result:
            continue
        import time
        t0 = time.time()
        data = open(f, 'rb').read()
        p = instances_offset(data)
        if p is None:
            print(base, ': no instance section')
            result[key] = {'error': 'no instance section'}
            continue
        e.data = data
        lv = []
        bad = 0
        for name, ver, cnt, q, size in groups(data, p):
            c = cls.get(name)
            recs = []
            pos = q
            ok = c is not None
            if ok:  # the readers branch on the file's version of their class (ReadGameInstances sets desc +0x16)
                e.uc.mem_write(c['desc'] + 0x16, struct.pack('<H', ver))
            for k in range(cnt):
                if not ok:
                    break
                h = struct.unpack_from('<I', data, pos)[0]
                e.pos = pos + 4
                start_heap = e.heap
                try:
                    obj = e.call(e.u32(c['desc']), 0, (), maxcount=3_000_000)
                    if not obj:
                        raise RuntimeError('factory returned 0')
                    e.uc.mem_write(obj + 4, struct.pack('<I', h))
                    e.call(e.u32(e.u32(obj) + 0x6C), obj, (e.stream, 0), maxcount=3_000_000)  # the read (0x624AC0 without the world's lock)
                except Exception as ex:  # a reader the emulator cannot run: stop this group
                    print('  %s %s record %d: %s' % (base, name, k, str(ex)[:120]))
                    ok = False
                    break
                end = e.pos
                xyz, po = None, -1
                try:
                    v = e.alloc(16)
                    vt = e.u32(obj)
                    e.call(e.u32(vt + 0x88), obj, (v,), maxcount=1_000_000)
                    xyz = struct.unpack('<3f', bytes(e.uc.mem_read(v, 12)))
                    want = struct.pack('<3f', *xyz)
                    i = data.find(want, pos + 4, end)
                    po = i - pos if i >= 0 else -1
                except Exception:
                    pass
                recs.append([end - pos, po] + ([round(x, 4) for x in xyz] if xyz else []))
                pos = end
            if not ok or pos != q + size:
                bad += 1
                lv.append([name, ver, cnt, None])
            else:
                lv.append([name, ver, cnt, recs])
        result[key] = {'groups': lv}
        if mark is None:
            e.heap = mark = 0xB0000000  # the rest of the levels in the big region, each from its start
        n = sum(len(g[3]) for g in lv if g[3])
        print('%s: %d groups, %d records split, %d groups not (%.0f s)' % (base, len(lv), n, bad, time.time() - t0), flush=True)
        json.dump(result, open(out_path, 'w'))


def header(inp, out):
    """the index as a C++ table: per level (and its Xbox prototype version), per group: class,
    version, count, then per record its size and position offset"""
    d = {}
    if os.path.isdir(inp):  # one JSON per level file (idxeach.sh)
        for f in sorted(os.listdir(inp)):
            if f.endswith('.json'):
                try:
                    d.update(json.load(open(os.path.join(inp, f))))
                except ValueError:
                    pass
    else:
        d = json.load(open(inp))
    lines = ['// Exact record sizes of the game instances of every level file (tools/re/instindex.py: the',
             "// game's own readers run in an emulator over a memory snapshot). Generated: do not edit.", '#pragma once',
             '#include <cstdint>', 'namespace studio {',
             'struct IdxGroup { const char* cls; uint16_t ver; uint32_t count; const uint32_t* rec; };',
             '// rec: count pairs (size, position offset or 0xFFFFFFFF); groups the readers could not run are left out',
             'struct IdxLevel { uint32_t hash; bool proto; uint32_t groups; const IdxGroup* g; };']
    levels = []
    for key, v in sorted(d.items()):
        if 'groups' not in v:
            continue
        ident = key.replace('-', '_')
        gs = []
        for gi, (name, ver, cnt, recs) in enumerate(v['groups']):
            if recs is None or len(recs) != cnt:
                continue
            arr = 'kR_%s_%d' % (ident, gi)
            flat = []
            for r in recs:
                flat += [r[0], r[1] if r[1] >= 0 else 0xFFFFFFFF]
            lines.append('inline const uint32_t %s[] = {%s};' % (arr, ','.join(str(x) for x in flat)))
            gs.append('{"%s",%d,%d,%s}' % (name, ver, cnt, arr))
        if gs:
            lines.append('inline const IdxGroup kG_%s[] = {%s};' % (ident, ','.join(gs)))
            levels.append('{0x%s,%s,%d,kG_%s}' % (key.split('-')[0], 'true' if key.endswith('-proto') else 'false', len(gs), ident))
    lines.append('inline const IdxLevel kIndex[] = {%s};' % ','.join(levels))
    lines.append('inline const uint32_t kIndexCount = %d;' % len(levels))
    lines += ['}  // namespace studio', '']
    open(out, 'w').write('\n'.join(lines))
    print('->', out, len(levels), 'levels')


if __name__ == '__main__':
    main()
