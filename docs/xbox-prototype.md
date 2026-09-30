# Xbox prototype (Nov 16 2003) as a Rosetta stone

The Hidden Palace Xbox prototype disc contains three builds of the game made the same evening:

| XBE | Built (UTC) | PDB path | Notes |
|---|---|---|---|
| `default.xbe` | 2003-11-16 21:44 | `c:\eor\src2\games\pit\pit_xbox_console_release\pitfall.exe` | optimised, 6 source paths |
| `default_test.xbe` | 21:42 | `...\pit_xbox_console_test\pitfall.exe` | optimised, asserts, 411 source refs |
| `default_debug.xbe` | 21:46 | `...\pit_xbox_devsystem_debug\pitfall.exe` | **unoptimised**, `/RTC`, 4342 `__FILE__` refs, 1204 `Class::Method` strings |

XDK 1.0.5659, title ID 027A27D2 ("Pitfall"). No PDBs are on the disc.

## Why the debug build matters

The PC game code is unoptimised MSVC 7.1; the Xbox debug build is unoptimised MSVC 7.0 plus `/RTC`
checks. Apart from the RTC noise (`mov [ebp-4], 0CCCCCCCCh`, `mov esi,esp / cmp esi,esp /
call _RTC_CheckEsp @0x4DDA00`) the same C++ produced the same instructions. Example:
`EGameCamera::InitDefaults` is at 0x3D91F0 on Xbox and 0x646C30 on PC, instruction for instruction.
Struct layouts did not change between Nov 2003 and the Sep 2004 PC port (`+0x5D58` fov, etc.).

`__FILE__` strings name 457 source files (`beast.cpp`, `harrymove.cpp`, `e_rlevel.cpp`,
`xbox\e_xboxrenderer.cpp`, ...), and the linker lays every object file out contiguously.

## Pipeline (`tools/xbox/`)

```
python tools/xbox/xbe_info.py default_debug.xbe                    # header, PDB path, XDK libs, sections
r2 -c 'aaa; Ps xbedbg' default_debug.xbe ; r2 -p xbedbg -c aflj > dbg_funcs.json
r2 -p ptle -c aflj > pc_funcs.json                                  # PC project from README
python tools/xbox/match.py default_debug.xbe dbg_funcs.json PITFALL_unpacked.exe pc_funcs.json out
python tools/xbox/names.py default_debug.xbe dbg_funcs.json PITFALL_unpacked.exe pc_funcs.json out out
python tools/xbox/export_symbols.py out                             # -> symbols/ptle_pc_full.*
```

Matching Xbox debug -> PC (stages, in order): unique shared strings -> identical normalised code ->
constants + struct offsets -> shape hash -> iterated {call-graph alignment, fuzzy neighbours,
link-order alignment between monotonic anchors}.

Naming on PC: own `Class::Method` strings, Xbox names through matches, **type registrations**
(282 static initialisers call `TypeRegistry::Register(create, construct, destroy, kind, "Class",
&type)`; 228 classes -> `Class::Create` / `ConstructInPlace` / `Destroy`, the constructor, `sizeof`,
the vtable written at `this+0`, destructor), then vtable slots (`Class::vfNN`, only when the
smallest vtable containing the function is a named one).

## Results (first pass)

| | count |
|---|---|
| PC functions matched to an Xbox function | 6957 (30% of game code 0x401000-0x710000; the rest of the matches are Havok) |
| PC functions with an original source file | 3141 across 231 files (link-order check: 12 file changes between adjacent matched functions) |
| PC functions named | 2525 + 69 hand-made (1044 high, 1434 medium, 47 low confidence) |
| Classes with vtable (and usually `sizeof`) | 196 vtables / 228 registered classes |

Import into Ghidra with `tools/ghidra/ImportPtleSymbols.py` (namespaces per class, source file and
provenance in the function comment, low-confidence names prefixed `maybe_`), or into r2 with
`r2 -i symbols/ptle_pc_full.r2 work/PITFALL_unpacked.exe`.

Caveats: `vfNN` slot numbers are the slot in that class's vtable, not a real method name; names from
fuzzy/call-graph matches with low similarity can be wrong (see the confidence column); PC-only code
(settings, DirectInput, window, D3D9 device) has no Xbox twin.

## Next

- Same pipeline on `default_test.xbe` (asserts with expression text) to name more functions.
- Xbox data files are the same formats as PC (`index.ind`, `*.arc`); `scripts.arc` should hold the
  level scripts and the action->button input maps (for the 0x100/0x400 question).
- The PC final ReadMe (Aug 9 2004) confirms Enter = Select and hi-res water needs Shader Model 3.0.
