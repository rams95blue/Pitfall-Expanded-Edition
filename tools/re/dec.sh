#!/bin/sh
# dec.sh <va> [<va>...] : decompile functions with r2ghidra (no global analysis needed)
EXE="$(dirname "$0")/../../work/PITFALL_unpacked.exe"
CMDS="e scr.color=0; e asm.bytes=false; e r2ghidra.sleighhome=/usr/local/lib/radare2/last/r2ghidra_sleigh 2>/dev/null;"
for a in "$@"; do CMDS="$CMDS s $a; af; echo ======== $a; pdg;"; done
r2 -q -e bin.relocs.apply=true -e scr.color=0 -c "$CMDS" "$EXE" 2>/dev/null
