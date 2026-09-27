#!/usr/bin/env python3
"""
One-shot unpacker for "PITFALL The Lost Expedition.exe" (PC, PECompact 2.x wrapped).

    python tools/unpack/unpack.py "X:/Pitfall/Game/PITFALL The Lost Expedition.exe" [out_dir]

Produces <out_dir>/PITFALL_unpacked.exe: original code/data at the original addresses,
real OEP (0x824B53), the original import directory restored (168 imports), and the
MSVC section layout (.text/.rdata/.data/.rsrc). It runs as-is and loads cleanly in
Ghidra / IDA / x32dbg. Needs: pip install pefile unicorn   (~1-2 min, pure emulation,
nothing from the game is executed natively).
"""
import hashlib
import subprocess
import sys
from pathlib import Path

KNOWN = {
    "f25ae8d4c8e77089ffa0fc229e28bdad42ad026d": "US retail 2004-09-08 (PECompact 2.x)",
}
UNPACKED_SHA1 = "see docs/binary.md"

here = Path(__file__).resolve().parent


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    exe = Path(sys.argv[1])
    out = Path(sys.argv[2]) if len(sys.argv) > 2 else Path.cwd() / "work"
    out.mkdir(parents=True, exist_ok=True)
    sha1 = hashlib.sha1(exe.read_bytes()).hexdigest()
    print(f"input  {exe.name}  sha1={sha1}  ({KNOWN.get(sha1, 'UNKNOWN build - continuing anyway')})")
    subprocess.check_call([sys.executable, str(here / "emu_unpack.py"), str(exe), str(out)])
    target = out / "PITFALL_unpacked.exe"
    subprocess.check_call([sys.executable, str(here / "rebuild_pe.py"), str(out), str(exe), str(target)])
    print(f"output {target}  sha1={hashlib.sha1(target.read_bytes()).hexdigest()}")


if __name__ == "__main__":
    main()
