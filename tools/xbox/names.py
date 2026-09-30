#!/usr/bin/env python3
"""
Build the PC symbol table from:
  - PC's own "Class::Method" strings (functions naming themselves in asserts/logs)
  - Xbox debug matches (tools/xbox/match.py -> pc_from_xbox.csv) and Xbox names
  - source-file attribution: Xbox __FILE__ strings, filled across link-order runs on the Xbox
    side, carried over by matches, then filled across link-order runs on the PC side
  - vtables: arrays of .text pointers in .rdata; a vtable whose methods are mostly named
    Class::... names its class; its other (unshared) slots become Class::vfNN, and functions
    that store the vtable pointer become Class::ctor_or_dtor

Usage: names.py <dbg.xbe> <dbg_funcs.json> <pc.exe> <pc_funcs.json> <match_dir> <out_dir>
Outputs: pc_names.csv (addr,name,source_file,provenance,confidence), stats on stdout.
"""
import collections
import json
import re
import struct
import sys

sys.path.insert(0, __file__.rsplit("/", 1)[0])
import match as M  # noqa: E402

IDENT = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")


def fill_runs(order, known):
    """order: sorted addrs; known: addr->file. Fill gaps bounded by the same file on both sides."""
    out = dict(known)
    last_i, last_f = None, None
    for i, a in enumerate(order):
        f = known.get(a)
        if f is None:
            continue
        if last_f == f and last_i is not None and i - last_i > 1:
            for j in range(last_i + 1, i):
                out.setdefault(order[j], f)
        last_i, last_f = i, f
    return out


def scan_vtables(img, funcset, min_len=3):
    """Arrays of >= min_len consecutive pointers to known function starts, in non-code sections."""
    vts = {}
    for lo, hi, data, nm in img.segs:
        if nm in (".text",):
            continue
        n = len(data) // 4
        i = 0
        while i < n:
            j = i
            while j < n and struct.unpack_from("<I", data, j * 4)[0] in funcset:
                j += 1
            if j - i >= min_len:
                vts[lo + i * 4] = [struct.unpack_from("<I", data, k * 4)[0] for k in range(i, j)]
            i = j + 1 if j > i else i + 1
    return vts


def main():
    dbg_path, dbg_json, pc_path, pc_json, mdir, out = sys.argv[1:7]
    dimg, pimg = M.Image(dbg_path, "xbe"), M.Image(pc_path, "pe")
    dfun = [f for f in json.load(open(dbg_json)) if dimg.text[0] <= f["addr"] < dimg.text[1]]
    pfun = [f for f in json.load(open(pc_json)) if pimg.text[0] <= f["addr"] < pimg.text[1]]
    dfe, pfe = M.features(dimg, dfun), M.features(pimg, pfun)

    # --- Xbox side names + files
    dname, dfile = {}, {}
    for a, f in dfe.items():
        m, src = M.name_from_strings(f["strings"])
        if m:
            dname[a] = m
        if src:
            dfile[a] = src.lower()
    dorder = sorted(dfe)
    dfile_filled = fill_runs(dorder, dfile)
    print(f"xbox: named {len(dname)}, files direct {len(dfile)} -> after link-order fill {len(dfile_filled)}")

    # --- matches
    pairs = {}
    how = {}
    for line in open(f"{mdir}/pc_from_xbox.csv").read().splitlines()[1:]:
        c = line.split(",")
        p, d = int(c[0], 16), int(c[1], 16)
        pairs[p] = d
        how[p] = (c[4], c[6])

    # --- PC names
    names, prov, conf = {}, {}, {}
    for a, f in pfe.items():
        m, _ = M.name_from_strings(f["strings"])
        if m:
            names[a], prov[a], conf[a] = m, "pc-string", "high"
    n_own = len(names)
    for p, d in pairs.items():
        if p not in names and d in dname:
            names[p], prov[p], conf[p] = dname[d], f"xbox:{how[p][0]}", how[p][1]
    n_xbox = len(names) - n_own

    # --- PC files: from matches, then PC link-order fill
    pfile = {p: dfile_filled[d] for p, d in pairs.items() if d in dfile_filled}
    porder = sorted(pfe)
    pfile_filled = fill_runs(porder, pfile)
    # consistency check of the link-order assumption on PC: files of matched funcs form runs?
    runs = sum(1 for i in range(1, len(porder)) if pfile.get(porder[i]) and pfile.get(porder[i - 1])
               and pfile[porder[i]] != pfile[porder[i - 1]])
    print(f"pc: names own-strings {n_own}, from xbox {n_xbox}; files via matches {len(pfile)}, "
          f"after link-order fill {len(pfile_filled)} (file changes between adjacent matched funcs: {runs})")

    # --- vtables on PC
    funcset = set(pfe)
    vts = scan_vtables(pimg, funcset)
    vt_class = {}
    sizes = {}

    # --- type registrations: Register(create, construct, destroy, kind, "Class", &type)
    import capstone
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    regs = []
    # static initialisers ($E functions) live at the end of .text and are only reachable through
    # the CRT __xc_a table, so sweep the tail of .text linearly instead of using r2's list
    lo, hi = pimg.text[0], pimg.text[1]
    sweep_lo = max(lo, hi - 0x30000)
    code = pimg.read(sweep_lo, hi - sweep_lo)
    pushes = []
    for ins in md.disasm(code, sweep_lo):
        if ins.mnemonic == "push" and ins.op_str.startswith("0x"):
            pushes.append(int(ins.op_str, 16))
        elif ins.mnemonic == "push":
            pushes.append(None)
        elif ins.mnemonic in ("call", "ret"):
            if ins.mnemonic == "call":
                args = list(reversed(pushes))
                strs = [pimg.cstring(v) for v in args if v and v > 0x10000]
                cls = [x for x in strs if x and IDENT.match(x) and x[0].isupper()]
                fps = [v for v in args if v in funcset]
                if len(cls) == 1 and len(fps) >= 2:
                    regs.append((cls[0], fps))
            pushes = []
    alloc_counts = collections.Counter()
    for cls, fps in regs:
        for fp in fps:
            for c in pfe[fp]["calls"]:
                alloc_counts[c] += 1
    n_reg = 0
    for cls, fps in regs:
        create = None
        for fp in fps:
            f = pfe[fp]
            # Create: calls the allocator with an immediate size, then the ctor
            if len(f["calls"]) >= 2 and f["imms"]:
                create = fp
                sizes[cls] = f["imms"][0]
        ctor = None
        if create:
            cands = [c for c in pfe[create]["calls"] if alloc_counts[c] < 20]  # skip the shared allocator
            ctor = cands[-1] if cands else None
        for fp in fps:
            if fp in names:
                continue
            f = pfe[fp]
            if fp == create:
                nm = f"{cls}::Create"
            elif ctor and ctor in f["calls"]:
                nm = f"{cls}::ConstructInPlace"
            else:
                nm = f"{cls}::Destroy"
            names[fp], prov[fp], conf[fp] = nm, "type registration", "high"
            n_reg += 1
        if ctor and ctor not in names:
            names[ctor], prov[ctor], conf[ctor] = f"{cls}::{cls}", "type registration ctor", "high"
            n_reg += 1
        if ctor:
            # the class's own vtable is the one stored at [this+0]: mov dword ptr [reg], imm
            fc = pfe[ctor]
            f0 = next((f for f in pfun if f["addr"] == ctor), None)
            own = None
            if f0:
                for ins in md.disasm(pimg.read(ctor, f0["maxaddr"] - ctor) or b"", ctor):
                    if ins.mnemonic == "mov" and ins.op_str.startswith("dword ptr [e") and "+" not in ins.op_str.split(",")[0] \
                            and ins.op_str.split(",")[1].strip().startswith("0x"):
                        v = int(ins.op_str.split(",")[1], 16)
                        if v in vts:
                            own = v  # last store wins (base ctors run first)
            if own:
                vt_class[own] = cls
        for fp in fps:
            if fp != create and fp != ctor:
                calls = [c for c in pfe[fp]["calls"] if c != ctor and alloc_counts[c] < 20]
                if len(calls) == 1 and calls[0] not in names and calls[0] in pfe:
                    names[calls[0]], prov[calls[0]], conf[calls[0]] = f"{cls}::~{cls}", "type registration dtor", "medium"
                    n_reg += 1
    print(f"pc: type registrations {len(regs)} ({len(set(c for c, _ in regs))} classes) -> +{n_reg} names, "
          f"{len(vt_class)} vtables identified")
    slot_users = collections.Counter(fn for v in vts.values() for fn in set(v))
    for va, fns in vts.items():
        if va in vt_class:
            continue
        cls = collections.Counter(names[f].split("::")[0] for f in fns if f in names and slot_users[f] == 1)
        if cls:
            c, n = cls.most_common(1)[0]
            if n >= 1 and n * 2 > sum(cls.values()) - n:
                vt_class[va] = c
    n_vf = 0
    # a slot function shared by several vtables belongs to the smallest (most base) named one
    # ...and only if that smallest vtable (over ALL vtables, named or not) is a named one;
    # otherwise the function is inherited from an unidentified base class and stays unnamed.
    smallest = {}
    for va, fns in vts.items():
        for i, fn in enumerate(fns):
            if fn not in smallest or len(fns) < len(vts[smallest[fn][0]]):
                smallest[fn] = (va, i)
    owner = {fn: (vt_class[va], i, va) for fn, (va, i) in smallest.items() if va in vt_class}
    for fn, (c, i, va) in owner.items():
        if fn not in names:
            names[fn], prov[fn], conf[fn] = f"{c}::vf{i:02d}", f"vtable 0x{va:08X}", "medium"
            n_vf += 1
    # constructors/destructors: functions storing a named vtable address
    vt_addrs = set(vt_class)
    n_ctor = 0
    for a, f in pfe.items():
        if a in names:
            continue
        stored = [v for v in f["refs"] if v in vt_addrs]
        if stored:
            names[a], prov[a], conf[a] = f"{vt_class[stored[0]]}::ctor_or_dtor", "vtable store", "medium"
            n_ctor += 1
    print(f"pc: vtables {len(vts)}, with class {len(vt_class)}; +{n_vf} virtuals, +{n_ctor} ctors/dtors")

    # vtable-derived names whose class disagrees with the function's source file -> low confidence
    def stem(fname):
        return fname.replace("\\", "/").split("/")[-1].split(".")[0].lower().replace("_", "")
    for a in list(names):
        if prov.get(a, "").startswith("vtable") and a in pfile_filled:
            cls = names[a].split("::")[0].lower()
            st = stem(pfile_filled[a])
            if st not in cls and cls.lstrip("ei").lstrip("e") not in st:
                conf[a] = "low"

    # --- write
    rows = []
    for a in sorted(set(names) | set(pfile_filled) | set(pairs)):
        rows.append((a, names.get(a, ""), pfile_filled.get(a, ""), prov.get(a, f"xbox:{how[a][0]}" if a in how else "file-fill"),
                     conf.get(a, how[a][1] if a in how else "low"), f"0x{pairs[a]:08X}" if a in pairs else ""))
    with open(f"{out}/pc_classes.csv", "w") as fo:
        fo.write("vtable,class,slots,sizeof\n")
        for va, c in sorted(vt_class.items()):
            fo.write(f"0x{va:08X},{c},{len(vts[va])},{sizes.get(c, '')}\n")
    with open(f"{out}/pc_names.csv", "w") as fo:
        fo.write("pc_addr,name,source_file,provenance,confidence,xbox_addr\n")
        for r in rows:
            fo.write(f"0x{r[0]:08X},{r[1]},{r[2]},{r[3]},{r[4]},{r[5]}\n")
    files = collections.Counter(r[2] for r in rows if r[2])
    print(f"total rows {len(rows)}: named {sum(1 for r in rows if r[1])}, with source file {sum(1 for r in rows if r[2])}, "
          f"distinct files {len(files)}")
    print("top files:", files.most_common(15))


if __name__ == "__main__":
    main()
