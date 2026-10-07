# Modding PTLE (PC)

## Overview

Four layers, from no code at all to full control:

| Layer | What it changes | How |
|---|---|---|
| Settings and tweaks | 70 developer tuning values (speeds, jump height, damage...), cheats, graphics | F1 menu, `ptlefix.ini` |
| Textures | any texture, any resolution | `Game\textures\replace\` (see `tools/restore`) |
| Data overlay | levels' scripts, resources, music, voices | `Game\mods\data\` (below) |
| Plugins | game code itself: hooks, new mechanics, new menu tabs | `Game\mods\plugins\*.dll`, [`sdk/`](../sdk/README.md) |

ptlefix 0.8 can load a **mod overlay**: any file in `Game\mods\data\` is opened instead of the file
with the same name in `Game\data\` (index.ind, *.arc, Dee/Smo/Geb). Nothing in the original data is
changed; delete `Game\mods` (or set `[System] Mods=0`) to play the original game.
`tools/arc/modpack.py` builds the overlay from loose resource files.

```
python tools/arc/extract.py   Game/data  extracted            # every resource, by section
...edit / replace resources...
python tools/arc/modpack.py   Game/data  my_mod  Game/mods/data
```

`my_mod/<Section>/<hash or name>.bin` (e.g. `my_mod/Scripts/a03.bin`, `my_mod/Textures/1a2b3c4d.bin`).
Names hash with CRC32 of the upper-cased name. modpack copies each changed `.arc` once and appends the
new data (2 KB aligned), then writes a new index. Level datasets (`Datasets`) carry their own copies of
the level's scripts; modpack patches those too (this copies `datasets.arc`, ~490 MB, once).

## Scripts

Level logic, cinematics, triggers, platforms, enemies' setup... are compiled scripts (`Scripts` section,
`ERScript`). `tools/script/ptlescript.py` lists the native API and disassembles/assembles scripts:

```
python tools/script/ptlescript.py funcs                         > docs/script_functions.txt
python tools/script/ptlescript.py disasm extracted/Scripts/ee8f6900.bin a03 > a03.txt
...edit a03.txt...
python tools/script/ptlescript.py asm a03.txt extracted/Scripts/ee8f6900.bin my_mod/Scripts/ee8f6900.bin a03
```

All 2,342 named scripts round-trip byte-exactly through disasm -> asm.

### File layout

`[u32 ?][serialised object header, type 0x20FBD33F ...][name\0][u32 n][n x u32 commands][tables...]`.
The tables after the commands (event / entry points and strings) are kept as they are by the assembler.
Jump targets are written as labels, so code can be inserted; entry points stored in the trailing table
are command indices, so for event scripts prefer appending code and jumping to it.

### The VM

Each command is a 32-bit word: opcode = low 4 bits, operand = the upper 28 bits.

| op | mnemonic | meaning |
|---|---|---|
| 0 | `END` | end / return |
| 1 | `PUSH n` | push a copy of stack[top - n] (locals, arguments, the constant pool) |
| 2 | `DECL t` | push a new value of type t (return slot / local) |
| 3 | `LIT t, v` | literal; the next word (op 4) carries the high 16 bits of the value |
| 5 | `POP n` | drop n values |
| 6 | `TEST n` | condition = truth of stack[top - n] |
| 7 | `JZ / JNZ / JMP L` | operand >> 20 = 0 (if false), 1 (if true), 2 (always); low 20 bits = target |
| 8 | `CALL t:i` | native function i of table t (operand >> 20, & 0xFFFFF); the callee pops its parameters, the return value goes into the slot DECL'd before the arguments |
| 9 | `LINE n` | debug line / label |
| 10 | `TRACE` | debug print (next word is op 11) |
| 12 | `BREAK n` | debugger breakpoint |

Types (chars in DECL/LIT and in the function signatures): `i` int, `f` float, `v` vector, `m` matrix,
`s` string, `r` resource (anything by hash: markers, splines, levels), `p` instance (Show/Hide,
platforms), `o` sound, `e` script, `a` animation, `h` shader, `w` model, `t` particle type.

The script engine object lives at `0x91F918` (11 native tables at +0x404, counts at +0x484). Opcode
handlers (Xbox debug build, with asserts): 0x45E230..0x45EE50, table at 0x71500C; the native call
handler 0x45E750 checks the parameter types against the signature string.

### Example: rain in the jungle

Insert at the start of `a03` (the jungle level, after the constant pool):

```
        LIT    float 1
        CALL   6:12      ; StartRain(float)
        LIT    float 1
        CALL   6:16      ; SetRainIntensity(float)
```

## Symbols

`symbols/ptle_pc_full.csv` / `.r2` / `ptle_pc_ghidra.txt` (Ghidra: `tools/ghidra/ImportPtleSymbols.py`)
name ~4,000 functions and globals: Xbox debug-build matches, every script native (`Script_*`), every
Harry state callback (`EIHarry::St_<state>_Logic/Anim/Exit`), the tweak variables (`g_tweak*`) and the
hand-made names. Regenerate with `tools/re/extra_symbols.py` then `tools/xbox/export_symbols.py`.
