#!/usr/bin/env python3
"""
Transfer names from the Xbox devsystem-debug prototype (default_debug.xbe, 2003-11-16) to the
PC retail exe (2004-09-08).

Both are unoptimised MSVC builds of the same Edge of Reality codebase; the Xbox debug build adds
/RTC stack fills and asserts. Pipeline:

  1. features per function (r2 aflj boundaries + capstone): referenced C strings, direct call
     targets, normalised mnemonic sequence (RTC noise removed), float/int immediates
  2. names on the Xbox side: "Class::Method" strings a function references itself
     (asserts/log messages), __FILE__ strings -> source file
  3. matching Xbox -> PC:
       A  shared strings that are unique to one function on each side
       B  identical normalised code hash, unique on both sides
       C  call-graph propagation from matched pairs (callee lists aligned by LCS)
  4. output: CSV of PC functions with Xbox name / source file / match method / confidence

Usage: match.py <dbg.xbe> <dbg_funcs.json> <pc.exe> <pc_funcs.json> <out_dir>
"""
import collections
import difflib
import hashlib
import json
import re
import struct
import sys

import capstone
import pefile

STR_RE = re.compile(rb"[\x20-\x7e\t\n]{4,}")
METHOD_RE = re.compile(r"^(~?[A-Za-z_][A-Za-z0-9_]*::~?[A-Za-z_][A-Za-z0-9_]*)")
FILE_RE = re.compile(r"^\.?\\?[\w\\/.-]*\.(cpp|c|h)$", re.I)


# ----------------------------------------------------------------------------- images
class Image:
    def __init__(self, path, kind):
        self.kind = kind
        if kind == "xbe":
            b = open(path, "rb").read()
            base = struct.unpack_from("<I", b, 0x104)[0]
            ns = struct.unpack_from("<I", b, 0x11C)[0]
            sh = struct.unpack_from("<I", b, 0x120)[0] - base
            self.segs = []
            for i in range(ns):
                fl, va, vs, ra, rs, na = struct.unpack_from("<6I", b, sh + i * 0x38)
                data = bytearray(b[ra:ra + rs]) + bytearray(max(0, vs - rs))
                nm = b[na - base:b.index(b"\0", na - base)].decode()
                self.segs.append((va, va + vs, bytes(data), nm))
        else:
            pe = pefile.PE(path)
            base = pe.OPTIONAL_HEADER.ImageBase
            img = pe.get_memory_mapped_image()
            self.segs = [(base + s.VirtualAddress, base + s.VirtualAddress + s.Misc_VirtualSize,
                          img[s.VirtualAddress:s.VirtualAddress + s.Misc_VirtualSize], s.Name.rstrip(b"\0").decode())
                         for s in pe.sections]
        self.text = [s for s in self.segs if s[3] == ".text"][0]
        self._scache = {}

    def read(self, va, n):
        for lo, hi, data, _ in self.segs:
            if lo <= va < hi:
                return data[va - lo:va - lo + n]
        return None

    def cstring(self, va):
        if va in self._scache:
            return self._scache[va]
        s = None
        for lo, hi, data, nm in self.segs:
            if lo <= va < hi and nm not in (".text",):
                o = va - lo
                e = data.find(b"\0", o, o + 400)
                if e > o + 3:
                    raw = data[o:e]
                    if STR_RE.fullmatch(raw):
                        s = raw.decode("latin1")
                break
        self._scache[va] = s
        return s


# ----------------------------------------------------------------------------- features
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
md.detail = True


NOISE_CALLS = {0x4DDA00, 0x4DDA30}  # _RTC_CheckEsp, _RTC_CheckStackVars (Xbox debug build)
NOISE_OPS = {("mov", "esi, esp"), ("cmp", "esi, esp"), ("cmp", "ebp, esp")}


def features(img, funcs):
    feats = {}
    noise_calls = NOISE_CALLS if img.kind == "xbe" else set()
    for f in funcs:
        a, hi = f["addr"], f["maxaddr"]
        if hi - a > 0x20000 or hi <= a:
            continue
        code = img.read(a, hi - a)
        if not code:
            continue
        strings, calls, mnem, imms, disps, refs = [], [], [], [], [], []
        for ins in md.disasm(code, a):
            m = ins.mnemonic
            ops = ins.op_str
            # RTC / debug noise
            if "0xcccccccc" in ops or m == "rep stosd" or (m, ops) in NOISE_OPS or m in ("nop", "int3"):
                continue
            if m == "call" and ops.startswith("0x") and int(ops, 16) in noise_calls:
                continue
            for op in ins.operands:
                if op.type == capstone.x86.X86_OP_MEM and op.mem.base not in (0, capstone.x86.X86_REG_EBP, capstone.x86.X86_REG_ESP) \
                        and 0x40 <= op.mem.disp < 0x10000:
                    disps.append(op.mem.disp)
                v = None
                if op.type == capstone.x86.X86_OP_IMM:
                    v = op.imm & 0xFFFFFFFF
                elif op.type == capstone.x86.X86_OP_MEM and op.mem.base == 0 and op.mem.index == 0:
                    v = op.mem.disp & 0xFFFFFFFF
                if v is None:
                    continue
                if m == "call" and op.type == capstone.x86.X86_OP_IMM:
                    calls.append(v)
                    continue
                s = img.cstring(v) if v > 0x10000 else None
                if s:
                    strings.append(s)
                elif img.segs[0][0] <= v < img.segs[-1][1]:
                    refs.append(v)
                elif op.type == capstone.x86.X86_OP_IMM and not (img.segs[0][0] <= v < img.segs[-1][1]) \
                        and v >= 0x100 and v not in (0xFFFFFFFF, 0xCCCCCCCC):
                    imms.append(v)
            mnem.append(m)
        loose = [x for x in mnem if x not in ("mov", "push", "pop", "lea", "add", "sub", "movzx", "movsx")]
        feats[a] = {
            "loose": hashlib.sha1(" ".join(loose).encode()).hexdigest() if len(loose) >= 12 else None,
            "sig": (tuple(sorted(set(imms))), tuple(sorted(set(disps))), len(calls))
            if len(set(imms)) + len(set(disps)) >= 3 else None,
            "strings": strings,
            "calls": calls,
            "mnem": mnem,
            "hash": hashlib.sha1(" ".join(mnem).encode()).hexdigest() if len(mnem) >= 6 else None,
            "imms": imms,
            "refs": refs,
            "n": len(mnem),
        }
    return feats


# ----------------------------------------------------------------------------- naming
def name_from_strings(strings):
    method, srcfile = None, None
    for s in strings:
        m = METHOD_RE.match(s)
        if m and not method:
            method = m.group(1)
        if FILE_RE.match(s) and not srcfile and not s.lower().endswith(".h"):
            srcfile = s.lstrip(".\\")
    return method, srcfile


# ----------------------------------------------------------------------------- matching
def unique_string_index(feats):
    owners = collections.defaultdict(set)
    for a, f in feats.items():
        for s in set(f["strings"]):
            if len(s) >= 6:
                owners[s].add(a)
    return {s: next(iter(o)) for s, o in owners.items() if len(o) == 1}


def match(dfe, pfe):
    pairs = {}      # dbg -> pc
    method = {}     # dbg -> how
    rev = {}

    def accept(d, p, how):
        if d in pairs or p in rev:
            return False
        pairs[d], rev[p], method[d] = p, d, how
        return True

    # A: unique shared strings, voted
    du, pu = unique_string_index(dfe), unique_string_index(pfe)
    votes = collections.defaultdict(collections.Counter)
    for s, d in du.items():
        if s in pu:
            votes[d][pu[s]] += 1
    back = collections.defaultdict(collections.Counter)
    for d, c in votes.items():
        for p, n in c.items():
            back[p][d] += n
    for d, c in votes.items():
        (p, n), = c.most_common(1)
        if len(c) > 1 and c.most_common(2)[1][1] * 2 > n:
            continue
        if back[p].most_common(1)[0][0] != d:
            continue
        accept(d, p, f"strings({n})")
    print(f"  A strings: {len(pairs)}", flush=True)

    # B: unique identical normalised code
    def uniq_hash(fe):
        c = collections.defaultdict(list)
        for a, f in fe.items():
            if f["hash"] and f["n"] >= 10:
                c[f["hash"]].append(a)
        return {h: v[0] for h, v in c.items() if len(v) == 1}
    dh, ph = uniq_hash(dfe), uniq_hash(pfe)
    nb = 0
    for h, d in dh.items():
        if h in ph and accept(d, ph[h], "code-hash"):
            nb += 1
    print(f"  B code hash: {nb}", flush=True)

    # B2: constants + field offsets + call count, unique on both sides
    def uniq_key(fe, k):
        c = collections.defaultdict(list)
        for a, f in fe.items():
            if f[k]:
                c[f[k]].append(a)
        return {h: v[0] for h, v in c.items() if len(v) == 1}
    for key, label in (("sig", "consts"), ("loose", "shape")):
        dk, pk = uniq_key(dfe, key), uniq_key(pfe, key)
        n2 = 0
        for h, d in dk.items():
            if h in pk:
                fd, fp = dfe[d], pfe[pk[h]]
                if 0.6 <= (fp["n"] + 1) / (fd["n"] + 1) <= 1.5 and accept(d, pk[h], label):
                    n2 += 1
        print(f"  B {label}: {n2}", flush=True)

    def run_c():
        return _stage_c(dfe, pfe, pairs, rev, accept)

    def run_d():
        return _stage_d(dfe, pfe, pairs, rev, accept)

    def run_e():
        return _stage_e(dfe, pfe, pairs, rev, accept)

    total_c = total_d = total_e = 0
    for it in range(4):
        c, dd, e = run_c(), run_d(), run_e()
        total_c += c
        total_d += dd
        total_e += e
        print(f"  iteration {it}: call graph +{c}, fuzzy +{dd}, link order +{e}", flush=True)
        if not (c or dd or e):
            break
    return pairs, method


def _stage_c(dfe, pfe, pairs, rev, accept):
    def sig(fe, a):
        f = fe.get(a)
        return f["hash"] if f and f["hash"] else f"n{(f or {}).get('n', 0) // 4}"

    changed, rounds, nc = True, 0, 0
    method = None
    while changed and rounds < 20:
        changed, rounds = False, rounds + 1
        for d, p in list(pairs.items()):
            dc = [c for c in dfe.get(d, {}).get("calls", []) if c in dfe]
            pc = [c for c in pfe.get(p, {}).get("calls", []) if c in pfe]
            sm = difflib.SequenceMatcher(None, [sig(dfe, c) for c in dc], [sig(pfe, c) for c in pc], autojunk=False)
            for tag, i1, i2, j1, j2 in sm.get_opcodes():
                if tag == "equal" or (tag == "replace" and i2 - i1 == j2 - j1):
                    for k in range(i2 - i1):
                        dd, pp = dc[i1 + k], pc[j1 + k]
                        if dd in pairs or pp in rev:
                            continue
                        fd, fp = dfe[dd], pfe[pp]
                        # sanity: similar size (debug build is a bit bigger)
                        if not (0.5 <= (fp["n"] + 1) / (fd["n"] + 1) <= 1.6):
                            continue
                        if accept(dd, pp, "callgraph" if tag == "equal" else "callgraph~"):
                            nc += 1
                            changed = True
    return nc


def _stage_d(dfe, pfe, pairs, rev, accept):
    # D: fuzzy -- unmatched callees/callers of matched pairs, best instruction similarity
    callers_d, callers_p = collections.defaultdict(set), collections.defaultdict(set)
    for a, f in dfe.items():
        for c in f["calls"]:
            callers_d[c].add(a)
    for a, f in pfe.items():
        for c in f["calls"]:
            callers_p[c].add(a)
    nd = 0
    for _ in range(4):
        new = 0
        for d, p in list(pairs.items()):
            cand_d = {c for c in dfe[d]["calls"] if c in dfe and c not in pairs} | {c for c in callers_d[d] if c not in pairs}
            cand_p = {c for c in pfe[p]["calls"] if c in pfe and c not in rev} | {c for c in callers_p[p] if c not in rev}
            if not cand_d or not cand_p or len(cand_d) > 25 or len(cand_p) > 25:
                continue
            scored = []
            for dd in cand_d:
                for pp in cand_p:
                    fd, fp = dfe[dd], pfe[pp]
                    if fd["n"] < 8 or fd["n"] > 600 or not (0.6 <= (fp["n"] + 1) / (fd["n"] + 1) <= 1.4):
                        continue
                    r = difflib.SequenceMatcher(None, fd["mnem"], fp["mnem"], autojunk=False).quick_ratio()
                    if r >= 0.85:
                        r = difflib.SequenceMatcher(None, fd["mnem"], fp["mnem"], autojunk=False).ratio()
                        if r >= 0.85:
                            scored.append((r, dd, pp))
            scored.sort(reverse=True)
            for r, dd, pp in scored:
                if accept(dd, pp, f"fuzzy({r:.2f})"):
                    new += 1
        nd += new
        if not new:
            break
    return nd


def _stage_e(dfe, pfe, pairs, rev, accept):
    """Link order: between consecutive anchors of the longest monotonic chain, pair the unmatched
    functions positionally (same object file content in the same order)."""
    import bisect
    ch = sorted(pairs.items())
    seq = [p for d, p in ch]
    tails, tails_i, prev = [], [], [-1] * len(seq)
    for i, x in enumerate(seq):
        j = bisect.bisect_left(tails, x)
        if j == len(tails):
            tails.append(x)
            tails_i.append(i)
        else:
            tails[j] = x
            tails_i[j] = i
        prev[i] = tails_i[j - 1] if j > 0 else -1
    chain, k = [], tails_i[-1] if tails_i else -1
    while k >= 0:
        chain.append(ch[k])
        k = prev[k]
    chain.reverse()
    dord, pord = sorted(dfe), sorted(pfe)
    ne = 0
    for (d1, p1), (d2, p2) in zip(chain, chain[1:]):
        gd = [a for a in dord[bisect.bisect_right(dord, d1):bisect.bisect_left(dord, d2)] if a not in pairs]
        gp = [a for a in pord[bisect.bisect_right(pord, p1):bisect.bisect_left(pord, p2)] if a not in rev]
        if not gd or not gp or len(gd) > 40 or len(gp) > 40:
            continue
        if len(gd) == len(gp):
            cand = list(zip(gd, gp))
        else:
            sm = difflib.SequenceMatcher(None, [dfe[a]["n"] // 8 for a in gd], [pfe[a]["n"] // 8 for a in gp], autojunk=False)
            cand = []
            for tag, i1, i2, j1, j2 in sm.get_opcodes():
                if tag in ("equal", "replace") and i2 - i1 == j2 - j1:
                    cand += list(zip(gd[i1:i2], gp[j1:j2]))
        for dd, pp in cand:
            fd, fp = dfe[dd], pfe[pp]
            if not (0.5 <= (fp["n"] + 1) / (fd["n"] + 1) <= 2.0):
                continue
            if fd["n"] > 1500 or fp["n"] > 1500:
                continue
            r = difflib.SequenceMatcher(None, fd["mnem"], fp["mnem"], autojunk=False).ratio()
            if r >= 0.6 and accept(dd, pp, f"order({r:.2f})"):
                ne += 1
    return ne


def similarity(fd, fp):
    if fd["n"] > 1500 or fp["n"] > 1500:
        return difflib.SequenceMatcher(None, fd["mnem"], fp["mnem"], autojunk=False).quick_ratio()
    return difflib.SequenceMatcher(None, fd["mnem"], fp["mnem"], autojunk=False).ratio()


def main():
    dbg_path, dbg_json, pc_path, pc_json, out = sys.argv[1:6]
    dimg, pimg = Image(dbg_path, "xbe"), Image(pc_path, "pe")
    dfun = [f for f in json.load(open(dbg_json)) if dimg.text[0] <= f["addr"] < dimg.text[1]]
    pfun = [f for f in json.load(open(pc_json)) if pimg.text[0] <= f["addr"] < pimg.text[1]]
    print(f"functions: xbox-debug {len(dfun)}, pc {len(pfun)}")
    dfe = features(dimg, dfun)
    pfe = features(pimg, pfun)
    print(f"features: {len(dfe)} / {len(pfe)}")

    dname = {}
    for a, f in dfe.items():
        m, src = name_from_strings(f["strings"])
        dname[a] = (m, src)
    print(f"xbox functions named by Class::Method string: {sum(1 for v in dname.values() if v[0])}, "
          f"with source file: {sum(1 for v in dname.values() if v[1])}")

    pairs, how = match(dfe, pfe)

    rows = []
    for d, p in pairs.items():
        m, src = dname.get(d, (None, None))
        sim = similarity(dfe[d], pfe[p])
        conf = "high" if (how[d].startswith("strings") or how[d] == "code-hash" or sim >= 0.85) else ("medium" if sim >= 0.6 else "low")
        rows.append((p, d, m or "", src or "", how[d], round(sim, 3), conf))
    rows.sort()
    with open(f"{out}/pc_from_xbox.csv", "w") as fo:
        fo.write("pc_addr,xbox_addr,name,source_file,method,similarity,confidence\n")
        for p, d, m, src, h, sim, conf in rows:
            fo.write(f"0x{p:08X},0x{d:08X},{m},{src},{h},{sim},{conf}\n")
    with open(f"{out}/xbox_debug_names.csv", "w") as fo:
        fo.write("xbox_addr,name,source_file\n")
        for a, (m, src) in sorted(dname.items()):
            if m or src:
                fo.write(f"0x{a:08X},{m or ''},{src or ''}\n")
    named = sum(1 for r in rows if r[2])
    filed = sum(1 for r in rows if r[3])
    confc = collections.Counter(r[6] for r in rows)
    print(f"matched {len(rows)} PC functions ({dict(confc)}); with a Class::Method name: {named}; with source file: {filed}")


if __name__ == "__main__":
    main()
