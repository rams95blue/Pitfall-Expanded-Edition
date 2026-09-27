#!/usr/bin/env python3
"""Generate importable symbol maps from src/game/addresses.h (single source of truth).

Outputs in symbols/:
  ptle_pc.csv            address,name,kind,comment
  ptle_pc_ghidra.txt     "name 0xADDR [f|l]" for Ghidra's ImportSymbolsScript.py
  ptle_pc.r2             radare2 script:  r2 -i symbols/ptle_pc.r2 PITFALL_unpacked.exe
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / "src/game/addresses.h").read_text()
section = "misc"
rows = []
for line in src.splitlines():
    m = re.search(r"-{10,} (\w+)", line)
    if m:
        section = m.group(1)
        continue
    m = re.search(r"constexpr uintptr_t (\w+)\s*=\s*0x([0-9A-Fa-f]+);\s*(?://\s*(.*))?", line)
    if not m:
        continue
    name, addr, comment = m.group(1), int(m.group(2), 16), (m.group(3) or "").strip()
    kind = {"functions": "func", "globals": "data", "constants": "data", "IAT": "data"}.get(section, "label")
    rows.append((addr, name, kind, comment))

out = ROOT / "symbols"
out.mkdir(exist_ok=True)
with open(out / "ptle_pc.csv", "w") as f:
    f.write("address,name,kind,comment\n")
    for a, n, k, c in sorted(rows):
        f.write(f"0x{a:08X},{n},{k},\"{c}\"\n")
with open(out / "ptle_pc_ghidra.txt", "w") as f:
    for a, n, k, _ in sorted(rows):
        f.write(f"{n} 0x{a:08X} {'f' if k == 'func' else 'l'}\n")
with open(out / "ptle_pc.r2", "w") as f:
    for a, n, k, c in sorted(rows):
        if k == "func":
            f.write(f"af {n} @ 0x{a:08X}\nafn {n} @ 0x{a:08X}\n")
        else:
            f.write(f"f {n} @ 0x{a:08X}\n")
        if c:
            f.write(f"CCu base64:{__import__('base64').b64encode(c.encode()).decode()} @ 0x{a:08X}\n")
print(f"{len(rows)} symbols -> {out}")
