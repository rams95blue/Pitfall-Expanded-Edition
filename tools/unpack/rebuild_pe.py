#!/usr/bin/env python3
"""
Rebuild a loadable, analysable PE from the emulator dump (image.bin + unpack_meta.json).

- Restores the ORIGINAL MSVC import directory, which PECompact left in place at the end
  of .rdata: descriptors + hint/name strings are intact, only the INT/IAT slots were
  overwritten with resolved addresses. We map each resolved (fake) API address back to its
  name and re-point both INT and IAT slots to the matching IMAGE_IMPORT_BY_NAME entry.
- Splits the single packed section back into MSVC 7.1's .text/.rdata/.data layout
  (boundaries found by analysis: IAT start = .rdata start; lowest code-written page = .data start).
- Sets the entry point to the real OEP; drops the PECompact stub section contents.

Usage: rebuild_pe.py <work_dir> <packed.exe> <out.exe>
"""
import json
import struct
import sys

import pefile

# Section layout of the original binary (VAs), recovered by analysis
TEXT_VA, RDATA_VA, DATA_VA, RSRC_VA = 0x401000, 0x869000, 0x8E4000, 0x95B000
IMPORT_DIR_VA = 0x8E2814
IAT_VA, IAT_END_VA = 0x869000, 0x8692C0


def main():
    work, packed, out = sys.argv[1:4]
    meta = json.load(open(f"{work}/unpack_meta.json"))
    img = bytearray(open(f"{work}/image.bin", "rb").read())
    base = meta["image_base"]
    apis = {int(k): tuple(v) for k, v in meta["apis"].items()}

    def rva(va):
        return va - base

    def u32(va):
        return struct.unpack_from("<I", img, rva(va))[0]

    def p32(va, v):
        struct.pack_into("<I", img, rva(va), v)

    def cstr(r):
        e = img.index(b"\0", r)
        return img[r:e].decode("latin1")

    # ---- restore imports ----
    d = IMPORT_DIR_VA
    dlls = []
    while True:
        oft, _, _, name_rva, ft = struct.unpack_from("<5I", img, rva(d))
        if name_rva == 0 and ft == 0:
            break
        dll = cstr(name_rva)
        # collect hint/name entries that live in the name area for this descriptor.
        entries = []
        slot = 0
        while True:
            iat_va = base + ft + 4 * slot
            int_va = base + oft + 4 * slot
            v = u32(iat_va)
            if v == 0:
                break
            if v not in apis:
                raise SystemExit(f"IAT slot {iat_va:#x} holds unknown value {v:#x}")
            api_dll, api_name = apis[v]
            entries.append((iat_va, int_va, api_name))
            slot += 1
        dlls.append((dll, oft, ft, entries))
        d += 20

    # index every IMAGE_IMPORT_BY_NAME string in the import name area (after the INTs)
    name_area_lo = rva(IMPORT_DIR_VA)
    name_area_hi = rva(DATA_VA)
    by_name = {}
    r = name_area_lo
    blob = bytes(img[name_area_lo:name_area_hi])
    for i in range(len(blob) - 3):
        # hint(2) + name + NUL, name printable identifier
        pass
    import re
    for m in re.finditer(rb"[\x00-\xff]{2}([A-Za-z_?@][A-Za-z0-9_?@$]{2,})\x00", blob):
        by_name.setdefault(m.group(1).decode(), name_area_lo + m.start())

    fixed = 0
    report = []
    for dll, oft, ft, entries in dlls:
        names = []
        for iat_va, int_va, api_name in entries:
            if api_name.startswith("#"):
                v = 0x80000000 | int(api_name[1:])
            else:
                if api_name not in by_name:
                    raise SystemExit(f"no hint/name entry for {dll}!{api_name}")
                v = by_name[api_name]
            p32(iat_va, v)
            p32(int_va, v)
            names.append(api_name)
            fixed += 1
        report.append((dll, names))

    # ---- build the new PE ----
    pe = pefile.PE(packed)
    hdr = bytearray(pe.header[:0x1000]).ljust(0x1000, b"\0")
    e_lfanew = struct.unpack_from("<I", hdr, 0x3C)[0]
    fh = e_lfanew + 4
    oh = fh + 20
    size_opt = struct.unpack_from("<H", hdr, fh + 16)[0]
    sec_tab = oh + size_opt

    rsrc_sec = pe.sections[1]
    rsrc_rva, rsrc_vsize = rsrc_sec.VirtualAddress, rsrc_sec.Misc_VirtualSize
    # zero the PECompact stub/loader area in .rsrc tail? keep resources, they are read-only data
    sections = [
        (b".text", rva(TEXT_VA), RDATA_VA - TEXT_VA, 0x60000020),
        (b".rdata", rva(RDATA_VA), DATA_VA - RDATA_VA, 0x40000040),
        (b".data", rva(DATA_VA), RSRC_VA - DATA_VA, 0xC0000040),
        (b".rsrc", rsrc_rva, rsrc_vsize, 0x40000040),
    ]
    struct.pack_into("<H", hdr, fh + 2, len(sections))
    # OptionalHeader tweaks
    struct.pack_into("<I", hdr, oh + 16, meta["oep"] - base)            # AddressOfEntryPoint
    struct.pack_into("<I", hdr, oh + 20, rva(TEXT_VA))                  # BaseOfCode
    struct.pack_into("<I", hdr, oh + 24, rva(RDATA_VA))                 # BaseOfData
    struct.pack_into("<I", hdr, oh + 4, RDATA_VA - TEXT_VA)             # SizeOfCode
    dd = oh + 96
    struct.pack_into("<II", hdr, dd + 8 * 1, rva(IMPORT_DIR_VA), 20 * (len(dlls) + 1))
    struct.pack_into("<II", hdr, dd + 8 * 12, rva(IAT_VA), IAT_END_VA - IAT_VA)
    struct.pack_into("<I", hdr, oh + 64, 0)                             # CheckSum

    file_align = 0x200
    raw = 0x1000
    body = bytearray()
    for i, (name, va, vsz, ch) in enumerate(sections):
        data = bytes(img[va: va + vsz])
        rsz = (len(data) + file_align - 1) & ~(file_align - 1)
        off = sec_tab + 40 * i
        struct.pack_into("<8sIIIIIIHHI", hdr, off, name, vsz, va, rsz, raw + len(body), 0, 0, 0, 0, ch)
        body += data + b"\0" * (rsz - len(data))
    open(out, "wb").write(bytes(hdr) + body)

    with open(f"{work}/imports.txt", "w") as f:
        for dll, names in report:
            f.write(f"{dll} ({len(names)})\n")
            for n in names:
                f.write(f"    {n}\n")
    print(f"restored {fixed} imports from {len(dlls)} DLLs -> {out}")
    for dll, names in report:
        print(f"  {dll}: {len(names)}")


if __name__ == "__main__":
    main()
