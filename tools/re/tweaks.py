"""List the d:\\tweak.txt variables registered by 0x4CB530 (name, address, type, default)."""
import re, struct, subprocess, sys

exe = sys.argv[1] if len(sys.argv) > 1 else 'work/PITFALL_unpacked.exe'
d = open(exe, 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]
n = struct.unpack_from('<H', d, pe + 6)[0]
opt = struct.unpack_from('<H', d, pe + 20)[0]
secs = []
for i in range(n):
    o = pe + 24 + opt + i * 40
    vs, va, rs, ra = struct.unpack_from('<IIII', d, o + 8)
    secs.append((0x400000 + va, vs, ra, rs))

def rd(a, k):
    for va, vs, ra, rs in secs:
        if va <= a < va + max(vs, rs):
            off = a - va
            return d[ra + off:ra + off + k] if off < rs else b'\0' * k

def cstr(a):
    return rd(a, 80).split(b'\0')[0].decode('latin1')

out = subprocess.run(['r2', '-q', '-e', 'scr.color=0', '-c', 's 0x4cb530; af; pdg', exe], capture_output=True, text=True).stdout
for addr, name, typ in re.findall(r'fcn\.00685830\((0x[0-9a-f]+),(0x[0-9a-f]+),(\d)\)', out):
    a = int(addr, 16)
    t = int(typ)
    v = struct.unpack('<f', rd(a, 4))[0] if t == 2 else (rd(a, 1)[0] if t == 1 else struct.unpack('<i', rd(a, 4))[0])
    print(f'{a:#x}\t{t}\t{cstr(int(name, 16))}\t{v:.4g}' if t == 2 else f'{a:#x}\t{t}\t{cstr(int(name, 16))}\t{v}')
