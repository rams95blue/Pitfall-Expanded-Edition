#!/usr/bin/env python3
"""Quick static helpers over the unpacked exe: find string VAs, raw imm32 xrefs, and the
function start containing an address (MSVC prologue / padding heuristic).

    xref.py str  <text>          -> VAs of the (ascii) string
    xref.py ref  <va>            -> code VAs referencing the imm32 va (push/mov/call [..])
    xref.py sref <text>          -> both steps, plus the containing function
    xref.py func <va>            -> guessed function start
"""
import re
import struct
import sys

EXE = __file__.rsplit("/tools/", 1)[0] + "/work/PITFALL_unpacked.exe"
BASE = 0x400000
TEXT_LO, TEXT_HI = 0x401000, 0x869000

_img = None


def img():
    global _img
    if _img is None:
        import pefile
        _img = pefile.PE(EXE).get_memory_mapped_image()
    return _img


def find_str(s):
    b = s.encode("latin1") + b"\0"
    return [m.start() + BASE for m in re.finditer(re.escape(b), img())
            if m.start() == 0 or img()[m.start() - 1] == 0]


def refs(va):
    pat = struct.pack("<I", va)
    out = []
    data = img()
    for m in re.finditer(re.escape(pat), data[TEXT_LO - BASE:TEXT_HI - BASE]):
        out.append(TEXT_LO + m.start())
    return out


def calls(va):
    """E8/E9 rel32 branches whose target is va."""
    data = img()
    lo, hi = TEXT_LO - BASE, TEXT_HI - BASE
    out = []
    import numpy as np
    arr = np.frombuffer(data[lo:hi], dtype=np.uint8)
    for op in (0xE8, 0xE9):
        idx = np.nonzero(arr[:-5] == op)[0]
        rel = arr[idx + 1].astype(np.int64) | (arr[idx + 2].astype(np.int64) << 8) | \
            (arr[idx + 3].astype(np.int64) << 16) | (arr[idx + 4].astype(np.int64) << 24)
        rel = np.where(rel >= 1 << 31, rel - (1 << 32), rel)
        tgt = idx + TEXT_LO + 5 + rel
        for i in idx[tgt == va]:
            out.append((int(i) + TEXT_LO, "call" if op == 0xE8 else "jmp"))
    return sorted(out)


def func_start(va):
    """Walk back to the nearest 0xCC/0x90 padding run followed by code (MSVC aligns funcs)."""
    data = img()
    o = va - BASE
    while o > TEXT_LO - BASE:
        if data[o - 1] in (0xCC, 0x90, 0xC3) and data[o - 2] in (0xCC, 0x90, 0xC3, 0xC2) and o % 16 == 0:
            return o + BASE
        o -= 1
    return None


def main():
    cmd, arg = sys.argv[1], " ".join(sys.argv[2:])
    if cmd == "str":
        print(" ".join(hex(a) for a in find_str(arg)))
    elif cmd == "ref":
        for r in refs(int(arg, 16)):
            print(hex(r - 1), "func~", hex(func_start(r) or 0))
    elif cmd == "sref":
        for s in find_str(arg):
            for r in refs(s):
                print(f"str {s:#x} <- {r - 1:#x}  func~{(func_start(r) or 0):#x}")
    elif cmd == "call":
        for a, k in calls(int(arg, 16)):
            print(hex(a), k)
    elif cmd == "func":
        print(hex(func_start(int(arg, 16)) or 0))


if __name__ == "__main__":
    main()
