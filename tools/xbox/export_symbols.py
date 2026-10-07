#!/usr/bin/env python3
"""Merge hand-made symbols (symbols/ptle_pc.csv, from src/game/addresses.h) with the Xbox-derived
names (pc_names.csv / pc_classes.csv) into the repo's symbol files.

  symbols/ptle_pc_full.csv   address,name,kind,source_file,provenance,confidence,xbox_addr
  symbols/ptle_pc_classes.csv vtable,class,slots,sizeof
  symbols/ptle_pc_full.r2    r2 -i symbols/ptle_pc_full.r2 PITFALL_unpacked.exe

Hand-made names always win. Usage: export_symbols.py <match_dir>
"""
import csv
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
mdir = Path(sys.argv[1])

rows = {}
for r in csv.DictReader(open(mdir / "pc_names.csv")):
    a = int(r["pc_addr"], 16)
    rows[a] = {"name": r["name"], "kind": "func", "source_file": r["source_file"], "provenance": r["provenance"],
               "confidence": r["confidence"], "xbox_addr": r["xbox_addr"]}
extra = 0
extra_path = ROOT / "symbols/ptle_pc_extra.csv"  # tools/re/extra_symbols.py
if extra_path.exists():
    for r in csv.DictReader(open(extra_path)):
        a = int(r["address"], 16)
        old = rows.get(a, {})
        rows[a] = {"name": r["name"], "kind": r["kind"], "source_file": old.get("source_file", ""),
                   "provenance": "table (" + r["comment"] + ")" if r["comment"] else "table", "confidence": "verified",
                   "xbox_addr": old.get("xbox_addr", "")}
        extra += 1
hand = 0
for r in csv.DictReader(open(ROOT / "symbols/ptle_pc.csv")):
    a = int(r["address"], 16)
    old = rows.get(a, {})
    rows[a] = {"name": r["name"], "kind": r["kind"], "source_file": old.get("source_file", ""),
               "provenance": "hand (" + r["comment"] + ")" if r["comment"] else "hand", "confidence": "verified",
               "xbox_addr": old.get("xbox_addr", "")}
    hand += 1

out = ROOT / "symbols"
with open(out / "ptle_pc_full.csv", "w", newline="") as f:
    w = csv.writer(f)
    w.writerow(["address", "name", "kind", "source_file", "provenance", "confidence", "xbox_addr"])
    for a in sorted(rows):
        r = rows[a]
        w.writerow([f"0x{a:08X}", r["name"], r["kind"], r["source_file"], r["provenance"], r["confidence"], r["xbox_addr"]])
shutil.copy(mdir / "pc_classes.csv", out / "ptle_pc_classes.csv")

with open(out / "ptle_pc_full.r2", "w") as f:
    for a in sorted(rows):
        r = rows[a]
        nm = r["name"].replace("::", "__").replace("~", "dtor_") if r["name"] else ""
        if nm:
            f.write(f"af {nm} @ 0x{a:08X}\nafn {nm} @ 0x{a:08X}\n" if r["kind"] == "func" else f"f {nm} @ 0x{a:08X}\n")
        if r["source_file"]:
            f.write(f"CCu src: {r['source_file']} [{r['provenance']}] @ 0x{a:08X}\n")
    for r in csv.DictReader(open(mdir / "pc_classes.csv")):
        f.write(f"f vtbl.{r['class']}_{r['vtable'][2:]} @ {r['vtable']}\n")

named = sum(1 for r in rows.values() if r["name"])
print(f"{len(rows)} symbols ({named} named, {hand} hand-made, {extra} from exe tables) -> {out}")
