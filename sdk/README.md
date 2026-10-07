# ptlefix plugin SDK

Plugins are 32-bit DLLs in `Game\mods\plugins\`. ptlefix loads them (alphabetically) when the game
starts and calls their `PtlePluginInit(const PtleApi*)`. Everything a plugin can use is in
[`ptlefix_sdk.h`](ptlefix_sdk.h): one C header, no libraries to link.

| Area | What you get |
|---|---|
| Code and memory | `MatchesHex`, `Write`, `RedirectCall`, `Detour` (with a trampoline to call the original), `VtableSwap` (D3D9 and other COM objects) |
| Events | `OnTick` (game thread, every update), `OnPresent` (render thread, every frame) |
| UI | `AddMenuTab` plus widgets: text, checkbox, sliders, buttons, separators |
| Game state | `Harry()` (EIHarry*), `Device()` (IDirect3DDevice9*), `DeltaTime()` |
| Settings | `IniGet/Set Int/Float` in `ptlefix.ini` under your own section |
| Logging | `Log(...)` into `ptlefix.log`, prefixed with your DLL's name |

## Quick start

```c
#include "ptlefix_sdk.h"

static const PtleApi* api;
static int moonJump;

static void Tab(void* user) {
    api->Checkbox("Moon jump", &moonJump);
}

PTLE_EXPORT int PtlePluginInit(const PtleApi* a) {
    api = a;
    api->AddMenuTab("My mod", Tab, NULL);
    return 0;
}
```

Build: `i686-w64-mingw32-gcc -O2 -shared -static -I<sdk> mymod.c -o mymod.dll` (MinGW-w64) or
`cl /O2 /LD /MT /I<sdk> mymod.c` (MSVC, x86). Use static runtimes so the DLL needs nothing else.
`examples/harry_info` is a complete plugin (live Harry state, a saved jump-height multiplier,
`OnTick`, `OnPresent`, ini settings).

## Finding things to change

* `symbols/ptle_pc_full.csv`: 11,230 functions, ~3,900 named (address, name, original source file).
* `decomp/` (from `tools/re/export_decomp.py`, or the decomp zip of a release): the whole game as
  readable pseudo-C, one file per original source file, with names applied.
* `docs/engine-notes.md`: Harry's fields and state machine, the renderer, cheats, tweak variables,
  audio, resources.
* `docs/how-it-works.md`: how every technique in ptlefix works, from unpacking to hooking D3D9.
* `docs/modding.md`: data mods (archives, scripts, textures) that need no code at all.

## Rules of thumb

* Check bytes with `MatchesHex` before you patch code, and do nothing if they differ.
* `Detour` needs the exact bytes of the first whole instructions (5 or more) of the function.
  Copy them from the disassembly; don't include relative jumps or calls.
* `OnTick` runs on the game thread, `OnPresent` and menu tabs on the render thread: don't share
  data between them without care (plain floats/ints are fine).
* Settings: read them in `PtlePluginInit`, write them when they change.
* Plugins can be turned off all at once with `[System] Plugins=0`.
