"""Rebuild tools/re/classreg.json (the game's class registry, 0x9410D8) statically from the unpacked exe.

The original was read from the running game's memory (step 3774) and given vtable/Read by step 3775;
here the same records come from the static initialisers that fill the registry: each one is
    push parentDesc; push name; push version; push f8; push f4; push factory; mov ecx, desc; call 0x6F2E50
usage: build_classreg.py <PITFALL_unpacked.exe> <out.json>
"""
import json, struct, sys, zlib
import capstone, pefile

pe = pefile.PE(sys.argv[1]); base = pe.OPTIONAL_HEADER.ImageBase; img = pe.get_memory_mapped_image()
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
def rd(a, n): return img[a - base:a - base + n]
def u32(a): return struct.unpack_from('<I', img, a - base)[0]
def cstr(a):
    b = rd(a, 128); return b[:b.index(b'\0')].decode('latin-1')
REG = 0x6F2E50
text = [s for s in pe.sections if s.Name.startswith(b'.text')][0]
lo, hi = base + text.VirtualAddress, base + text.VirtualAddress + text.Misc_VirtualSize
out = {}
i = img.find(b'\xe8', lo - base)
while 0 <= i < hi - base:
    a = i + base
    if (a + 5 + struct.unpack_from('<i', img, i + 1)[0]) & 0xffffffff == REG and img[i - 5] == 0xB9:
        desc = struct.unpack_from('<I', img, i - 4)[0]
        # the six pushes before the mov ecx
        st = a - 1
        while st > a - 80 and rd(st, 3) != b'\x55\x8b\xec': st -= 1  # the initialiser's start (push ebp; mov ebp, esp)
        ins = list(md.disasm(rd(st, a - st), st))
        word = [int(x.op_str.split('[')[1].rstrip(']'), 16) for x in ins if x.mnemonic == 'mov' and x.op_str.startswith('ax, word ptr [0x')]
        pushes = []
        for x in ins:
            if x.mnemonic != 'push': continue
            if x.op_str.startswith('0x') or x.op_str.isdigit(): pushes.append(int(x.op_str, 0))
            elif x.op_str == 'ecx' and word: pushes.append(struct.unpack_from('<H', img, word[-1] - base)[0])  # the version, from a constant
        if len(pushes) >= 6:
            parent, name, ver, f8, f4, fac = pushes[-6:]
            nm = cstr(name)
            out[desc] = dict(desc=desc, crc=zlib.crc32(nm.encode()) & 0xffffffff, name=nm, factory=fac, f4=f4, f8=f8,
                             ver=0xFFFF0000 | ver, parent=parent)
    i = img.find(b'\xe8', i + 1)
cls = sorted(out.values(), key=lambda c: c['crc'])
for c in cls:
    c['parentName'] = out.get(c['parent'], {}).get('name')
# vtable and Read, as step 3775 found them: the last vtable store of a function the factory calls
def calls(a, n=0x200):
    r = []
    for x in md.disasm(rd(a, n), a):
        if x.mnemonic == 'call' and x.op_str.startswith('0x'): r.append(int(x.op_str, 16))
        if x.mnemonic == 'ret': break
    return r
def vtwrites(a, n=0x400):
    r = []
    for x in md.disasm(rd(a, n), a):
        if x.mnemonic == 'ret': break
        if x.mnemonic == 'mov' and x.op_str.startswith('dword ptr [e') and '+' not in x.op_str.split(',')[0] and '-' not in x.op_str.split(',')[0]:
            try: v = int(x.op_str.split(',')[1], 16)
            except Exception: continue
            if 0x860000 <= v < 0x8c0000: r.append(v)
    return r
for c in cls:
    vt = None
    for t in calls(c['factory']):
        w = vtwrites(t)
        if w: vt = w[-1]
    c['vtable'] = vt
    c['read'] = u32(vt + 0x20) if vt else None
json.dump(cls, open(sys.argv[2], 'w'), indent=0)
print(len(cls), 'classes')
