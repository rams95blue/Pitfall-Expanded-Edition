![Pitfall: The Lost Expedition — Expanded Edition](.github/art/banner.jpg)

# Pitfall: The Lost Expedition — Expanded Edition

*(ptle-pc: decompilation + the ptlefix engine mod for the 2004 PC port)*

A reverse-engineering / decompilation project for the 2004 Windows port of
*Pitfall: The Lost Expedition* (Beenox / Aspyr), plus a drop-in fix DLL built from the
same code.

The approach is **incremental hook-and-replace**, like re3 and the LEGO Island decomp. The game
loads our `dinput8.dll`, which swaps original functions for C++ reimplementations one at a
time (`PTLE_REIMPL`). The exe keeps working at every step, and QoL features are just
reimplementations that behave better than the originals.

## For players

Copy `dinput8.dll` and `ptlefix.ini` into the **Game** folder, next to
`PITFALL The Lost Expedition.exe`, and start that exe directly. The launcher (`Start.exe`,
which also has a CD check) is no longer needed. Press **F1** in game for the settings menu.

| Area | Feature |
|---|---|
| Display | Any resolution (desktop res by default; the game knew only 5), Hor+ widescreen, live FOV offset, refresh rate (60 Hz default), borderless window, FPS counter |
| Graphics | Screen-space ambient occlusion (with or without MSAA), bloom, sun shafts, per-map colour grading, sharpening, depth of field in cutscenes, SMAA / FXAA, MSAA 2/4/8x, higher-resolution water reflections, anisotropic filtering up to 16x, plus the launcher's options, including 4 it hides (fog, particles, high-quality models, distance clipping) |
| Controls | Mouse look, XInput controllers, rebindable keys **and mouse buttons**, primary + secondary per action, modern preset (WASD / Space / Shift / Ctrl / F / mouse), walk toggle or hold (CapsLock), quick items on 1–4, experimental mouse camera, input monitor |
| Gameplay | Live editing of the developers' 70 tuning values (run/jump/super-run speed, jump height, falling damage, ...), camera distance |
| Movement | Optional momentum / bunnyhopping with Quake 3 / CPMA movement: ground friction and acceleration, strafe jumping, air control, hold-to-hop, and every move (attacks, shield, double jump, roll, Super Run, water) keeps your speed; hold the middle mouse button to steer Harry with the mouse (ledges, vines, grabs) |
| Engine | Frame-rate limit up to 360, VSync switch, Vulkan renderer (DXVK), draw distance |
| Modding | **Plugin DLLs** (`Game\mods\plugins`, C SDK in `sdk/`), mod overlay folder, archive repacker, script disassembler/assembler, script API reference, in-game object editor (F1 > Objects) |
| Cheats | All 12 console cheats as toggles (play as Nicole / the Native / 1982 Harry, slow/fast motion, bottomless canteen, hyper punch, Pitfall! and Pitfall II unlocks, ...) |
| Audio | Stereo effects, a 48 kHz band-limited mixer, environment reverb per map (early reflections + an 8-line FDN tail with real RT60s), underwater muffle, **hi-res sound effect replacement** (any rate, full quality) |
| Textures | Texture dumping and replacement packs (DDS/PNG, any resolution) |
| System | No Kbhook keyboard hook, no global hotkeys, taskbar left alone, **Alt+Tab no longer quits the game**, pause on focus loss, working Alt+F4, master volume, optional background audio |

Every patch checks the original bytes first. On an unknown exe build, nothing is patched and the
DLL only acts as a dinput8 passthrough. `ptlefix.log` shows what was applied.

**PTLE Launcher.exe** (optional) replaces Start.exe: put it next to Start.exe (or in the Game
folder). It has the same settings as the F1 menu plus a Legacy tab with everything the original
launcher stored (resolution preset, all option bits including the hidden ones, clip distance,
original keyboard and gamepad tables, gamepad device), and a Play button.

What changed in each version: [CHANGELOG.md](CHANGELOG.md). The full guide to every feature is the
manual, `Expanded Edition Manual.pdf` (in the release zip).

## For RE work

```
pip install pefile unicorn capstone
python tools/unpack/unpack.py "X:/Pitfall/Game/PITFALL The Lost Expedition.exe" work
#   -> work/PITFALL_unpacked.exe  (original imports, real OEP, runs as-is)
python tools/gen_symbols.py      # symbols/ from src/game/addresses.h
python tools/verify_sites.py     # every address/signature the DLL uses vs the binary
```

- **Ghidra:** import `PITFALL_unpacked.exe` (x86:LE:32 Visual Studio), analyze, then run
  `tools/ghidra/ImportPtleSymbols.py` on `symbols/ptle_pc_full.csv`: about 2,600 names, 196 class
  vtables and original source files for 3,100 functions, recovered from the Xbox debug prototype
  (see `docs/xbox-prototype.md`).
- **radare2 + r2ghidra:** `r2 -i symbols/ptle_pc_full.r2 work/PITFALL_unpacked.exe`, then `pdg @ Settings_Load`.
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
src/qol/      graphics (D3D9 hooks), widescreen, desktop, audio
src/input/    key names, bindings/presets, input layer (poll/controller hooks)
src/ui/       in-game menu (Dear ImGui, vendored in third_party/imgui)
tools/overlay_host/  renders the menu without the game (UI work / screenshots)
tools/unpack/ PECompact emulator-unpacker + PE rebuilder
tools/re/     xref / decompile helpers
symbols/      generated symbol maps (CSV, Ghidra, r2)
tools/xbox/   XBE parser + Xbox-debug -> PC function matcher and namer
tools/ghidra/ Ghidra import script
docs/         binary.md, engine-notes.md, xbox-prototype.md, roadmap.md
```

The game's files are not included and never should be. `orig/` and `work/` are git-ignored.
