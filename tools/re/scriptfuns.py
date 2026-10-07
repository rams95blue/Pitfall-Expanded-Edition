"""Dump the script function tables of the PC exe: {name, signature, flags, native fn} records.

Usage: scriptfuns.py [exe] > docs/script_functions.txt
"""
import struct, sys

exe = sys.argv[1] if len(sys.argv) > 1 else 'work/PITFALL_unpacked.exe'
d = open(exe, 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]
n = struct.unpack_from('<H', d, pe + 6)[0]
opt = struct.unpack_from('<H', d, pe + 20)[0]
secs = []
for i in range(n):
    o = pe + 24 + opt + i * 40
    vs, va, rs, ra = struct.unpack_from('<IIII', d, o + 8)
    secs.append((0x400000 + va, vs, ra, rs, d[o:o + 8].rstrip(b'\0').decode()))
text = [s for s in secs if s[4] == '.text'][0]

def va2off(a):
    for va, vs, ra, rs, nm in secs:
        if va <= a < va + rs:
            return ra + a - va
    return None

def cstr(a):
    o = va2off(a)
    if o is None:
        return None
    e = d.find(b'\0', o)
    s = d[o:e]
    if not s or len(s) > 120 or any(c < 0x20 or c > 0x7e for c in s):
        return None
    return s.decode()

def is_code(a):
    return text[0] <= a < text[0] + text[1]

# scan .data/.rdata for records
out = []
for va, vs, ra, rs, nm in secs:
    if nm not in ('.data', '.rdata'):
        continue
    i = ra
    while i + 16 <= ra + rs:
        a, b, c, f = struct.unpack_from('<4I', d, i)
        if c < 0x1000 and is_code(f):
            na, sg = cstr(a), cstr(b)
            if na and sg is not None and na[0].isalpha():
                out.append((va + i - ra, na, sg, c, f))
                i += 16
                continue
        i += 4
for rec_va, na, sg, c, f in out:
    print(f'{rec_va:#x}\t{f:#x}\t{c:#x}\t{na}\t{sg}')
