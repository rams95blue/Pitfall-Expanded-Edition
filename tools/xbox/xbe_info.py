#!/usr/bin/env python3
"""Dump XBE header info: build time, debug PDB path, sections, XDK library versions, entry."""
import datetime, struct, sys

def u32(b, o): return struct.unpack_from("<I", b, o)[0]

def cstr(b, va, base):
    o = va - base
    if o < 0 or o >= len(b): return None
    e = b.index(b"\0", o)
    return b[o:e].decode("latin1")

def wstr(b, va, base):
    o = va - base
    e = o
    while b[e:e+2] != b"\0\0": e += 2
    return b[o:e].decode("utf-16le")

def info(path):
    b = open(path, "rb").read()
    assert b[:4] == b"XBEH", "not an XBE"
    base = u32(b, 0x104)
    ts = u32(b, 0x114)
    ep = u32(b, 0x128)
    kind = "debug-signed" if (ep ^ 0x94859D4B) < 0x10000000 + base * 0 and (ep ^ 0x94859D4B) >> 24 == 0 else "retail"
    ep_dbg, ep_ret = ep ^ 0x94859D4B, ep ^ 0xA8FC57AB
    epv = ep_dbg if base <= ep_dbg < base + u32(b, 0x10C) else ep_ret
    kind = "debug key" if epv == ep_dbg else "retail key"
    print(f"== {path}")
    print(f"  base {base:#x}  image {u32(b,0x10C):#x}  built {datetime.datetime.utcfromtimestamp(ts)} UTC  entry {epv:#x} ({kind})")
    print(f"  PE timestamp {datetime.datetime.utcfromtimestamp(u32(b,0x148))}")
    for name, off, f in (("debug path", 0x14C, cstr), ("debug file", 0x150, cstr), ("debug file (W)", 0x154, wstr)):
        a = u32(b, off)
        if a: print(f"  {name}: {f(b, a, base)}")
    cert = u32(b, 0x118) - base
    title = b[cert+0xC:cert+0xC+80].decode("utf-16le").split("\0")[0]
    print(f"  title: {title}  title id {u32(b, cert+8):08X}")
    n = u32(b, 0x160); lv = u32(b, 0x164) - base
    libs = []
    for i in range(n):
        nm = b[lv+i*16:lv+i*16+8].rstrip(b"\0").decode()
        ma, mi, bu = struct.unpack_from("<HHH", b, lv+i*16+8)
        libs.append(f"{nm} {ma}.{mi}.{bu}")
    print("  XDK libs:", ", ".join(libs))
    ns = u32(b, 0x11C); sh = u32(b, 0x120) - base
    for i in range(ns):
        fl, va, vs, ra, rs, na = struct.unpack_from("<6I", b, sh + i*0x38)
        print(f"  sect {cstr(b, na, base):10} va {va:#010x} vsize {vs:#9x} raw {ra:#9x} rsize {rs:#9x} flags {fl:#x}")

for p in sys.argv[1:]: info(p)
