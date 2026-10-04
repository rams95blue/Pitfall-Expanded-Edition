#!/usr/bin/env python3
"""Compare the float constants used by matched functions in the Xbox debug build and the PC exe.

For every PC function with an Xbox match (symbols/ptle_pc_full.csv xbox_addr column), collect the
32-bit floats each function loads from data (fld/fmul/fadd/... dword ptr [abs], mov reg,[abs] of
plausible floats, push imm32 floats) in code order, then report functions whose multiset of
constants differs. That is where the PC port changed tuning (e.g. Harry's jump/fall physics).

usage: constdiff.py [--file substring] [--all]
"""
import csv, struct, sys, json, collections, math
import capstone, pefile
sys.path.insert(0, __file__.rsplit('/tools/', 1)[0] + '/tools/xbox')
import match as M

ROOT = __file__.rsplit('/tools/', 1)[0]
pe = pefile.PE(ROOT + '/work/PITFALL_unpacked.exe')
pimg = pe.get_memory_mapped_image()
xb = M.Image('/home/claude/builds/proto/default_debug.xbe', 'xbe')
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)

pfun = {f['addr']: f for f in json.load(open('/home/claude/builds/pc_funcs.json'))}
xfun = {f['addr']: f for f in json.load(open('/home/claude/builds/dbg_funcs.json'))}

def pread(va, n):
    o = va - 0x400000
    return pimg[o:o + n] if 0 <= o < len(pimg) else None

def xread(va, n):
    return xb.read(va, n)

def plausible(f):
    return math.isfinite(f) and f != 0.0 and 1e-6 < abs(f) < 1e7

def consts(read, start, size):
    code = read(start, size) or b''
    out = []
    for ins in md.disasm(code, start):
        ops = ins.op_str
        if 'dword ptr [0x' in ops:
            a = int(ops.split('dword ptr [0x')[1].split(']')[0], 16)
            if ins.mnemonic.startswith('f') or ins.mnemonic in ('mov', 'movss', 'push'):
                b = read(a, 4)
                if b and len(b) == 4:
                    f = struct.unpack('<f', b)[0]
                    if plausible(f): out.append(round(f, 5))
        elif ins.mnemonic in ('push', 'mov') and ', 0x' in ops or (ins.mnemonic == 'push' and ops.startswith('0x')):
            v = int(ops.split('0x')[-1], 16) & 0xffffffff
            if 0x3a000000 <= v <= 0x4a000000 or 0xba000000 <= v <= 0xca000000:
                f = struct.unpack('<f', struct.pack('<I', v))[0]
                if plausible(f): out.append(round(f, 5))
    return out

args = sys.argv[1:]
filt = args[args.index('--file') + 1] if '--file' in args else ''
rows = []
for r in csv.DictReader(open(ROOT + '/symbols/ptle_pc_full.csv')):
    if not r['xbox_addr'] or filt not in r['source_file']: continue
    p, x = int(r['address'], 16), int(r['xbox_addr'], 16)
    if p not in pfun or x not in xfun: continue
    cp = consts(pread, p, pfun[p]['size'])
    cx = consts(xread, x, xfun[x]['size'])
    a, b = collections.Counter(cp), collections.Counter(cx)
    if a != b or '--all' in args:
        rows.append((r['address'], r['name'], r['source_file'], sorted((a - b).elements()), sorted((b - a).elements())))
for addr, name, src, pc_only, xb_only in rows:
    print(f"{addr} {name or '?':40s} {src:18s} PC {pc_only}  XBOX {xb_only}")
print(f"# {len(rows)} functions differ", file=sys.stderr)
