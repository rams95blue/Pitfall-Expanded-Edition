# ptle-pc — Pitfall: The Lost Expedition (PC) decomp + QoL

A reverse-engineering / decompilation project for the 2004 Windows port of
*Pitfall: The Lost Expedition* (Beenox / Aspyr), plus a drop-in fix DLL built from the
same code.

The approach is **incremental hook-and-replace**, like re3 and the LEGO Island decomp. The game
loads our `dinput8.dll`, which swaps original functions for C++ reimplementations one at a
time (`PTLE_REIMPL`). The exe keeps working at every step, and QoL features are just
reimplementations that behave better than the originals.

## For players: ptlefix 0.1

Copy `dinput8.dll` and `ptlefix.ini` into the **Game** folder, next to
`PITFALL The Lost Expedition.exe`. Settings live in the ini.

| Feature | Default | Notes |
|---|---|---|
| Any resolution | desktop res | The game only knew 5 modes (640x480 to 1600x1200) |
| Hor+ widescreen | on | 3D view keeps the 50° vertical FOV and widens horizontally. Cutscenes: 16:9 without bars on 16:9 screens, still correct on ultrawide |
| MSAA | 4x | 2/4/8, clamped to what the GPU supports (the game's own option was fixed 2x) |
| Anisotropic filtering | 16x | |
| Refresh rate | 60 Hz | The game passed 0 (driver default) |
| Borderless window | off | `WindowMode=1` |
| Desktop-friendly | on | No Kbhook.dll keyboard hook, no global hotkeys, taskbar not disabled, Alt keys work |

Every patch checks the original bytes first. On an unknown exe build, nothing is patched and the
DLL only acts as a dinput8 passthrough. `ptlefix.log` shows what was applied.

**Known issue:** the 2D HUD and menus are still drawn in 4:3 space stretched to the screen.
Pillarboxing the HUD is the next milestone.

## For RE work

```
pip install pefile unicorn capstone
python tools/unpack/unpack.py "X:/Pitfall/Game/PITFALL The Lost Expedition.exe" work
#   -> work/PITFALL_unpacked.exe  (original imports, real OEP, runs as-is)
python tools/gen_symbols.py      # symbols/ from src/game/addresses.h
python tools/verify_sites.py     # every address/signature the DLL uses vs the binary
```

- **Ghidra:** import `PITFALL_unpacked.exe` (x86:LE:32 Visual Studio), analyze, then run
  `ImportSymbolsScript.py` on `symbols/ptle_pc_ghidra.txt`.
- **radare2 + r2ghidra:** `r2 -i symbols/ptle_pc.r2 work/PITFALL_unpacked.exe`, then `pdg @ Settings_Load`.
- `tools/re/xref.py` finds strings, imm32 xrefs and rel32 callers without full analysis.

### Adding a reimplemented function

```cpp
// src/game/renderer.cpp
float __fastcall ERenderer_GetAspectRatio(void* self, void* /*edx*/) {   // thiscall -> fastcall
    return ws::CameraAspect();
}
PTLE_REIMPL(addr::ERenderer_GetAspectRatio, ERenderer_GetAspectRatio,
            "55 8B EC 51 89 4D FC D9 05 28 D9 87 00");               // expected prologue
```

Add the address to `src/game/addresses.h`, then run `verify_sites.py`. Structures go in
`src/game/types.h` with `static_assert` offsets.

## Building

- **Visual Studio 2019/2022:** `cmake -B build -A Win32 && cmake --build build --config Release`
  (static CRT, `/MT`).
- **Linux cross build:** `cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake && cmake --build build`.

## Layout

```
src/core/     patching, reimpl registry, config, log
src/game/     decompiled game code: addresses.h, types.h, camera/renderer/system.cpp
src/qol/      graphics (D3D9 hooks), widescreen, desktop
tools/unpack/ PECompact emulator-unpacker + PE rebuilder
tools/re/     xref / decompile helpers
symbols/      generated symbol maps (CSV, Ghidra, r2)
docs/         binary.md, engine-notes.md, roadmap.md
```

The game's files are not included and never should be. `orig/` and `work/` are git-ignored.
