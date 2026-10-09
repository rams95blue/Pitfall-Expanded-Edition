# How it works: the techniques behind ptlefix

A guided tour of every technique this project uses, in the order you would need them if you
started from nothing but the game files. Each section says what the problem was, the idea that
solves it, where it lives in this repository, and how to try it yourself. The other documents
(`binary.md`, `engine-notes.md`, `animation.md`, `modding.md`, `xbox-prototype.md`) are the
reference notes; this one explains the *why* and the *how*.

Contents

1. The plan: change a game without changing its exe
2. Getting readable machine code (unpacking)
3. Finding your way in 5 MB of code (names, strings, the Xbox debug build)
4. Reading unoptimised MSVC code
5. The hooking toolbox
6. Decompiling a function and swapping it in
7. Finding variables at runtime
8. Testing on Linux: Wine, Xvfb, scripted input, frame dumps
9. Direct3D 9: tracing a frame and adding features
10. Ambient occlusion and FXAA, step by step
11. Characters: skinning and soft-body jiggle without bones
12. Gameplay: the state machine and bunny hopping
13. Data files, the script VM and the mod overlay
14. Small puzzles: recovering the cheat codes
15. Audio and texture formats, and restoring them
16. Tools used, and how to learn more

---

## 1. The plan: change a game without changing its exe

The game imports `DirectInput8Create` from `dinput8.dll`. Windows looks for DLLs in the exe's folder
before the system folder, so a file called `dinput8.dll` next to the game is loaded instead of the
real one. That file is ptlefix (`src/dllmain.cpp`):

* it forwards the five dinput8 exports to the real `System32\dinput8.dll` (so input still works),
* and in `DllMain` it checks that the exe is the build it knows (image size, a few signature bytes),
  then patches the game's code in memory.

This is a *proxy DLL* (also called DLL hijacking when done maliciously). Advantages: nothing on
disk is modified, uninstalling is deleting one file, and the patches can check every byte they
touch, so a different game version fails safely instead of crashing.

**Timing matters.** The exe is packed (section 2). The unpacker stub resolves imports in a fixed
order (`d3d9, DINPUT8, WINMM, DSOUND, ...`), and it only does so *after* decompressing the code. So
when our `DllMain` runs, the game code is final and patchable, but the import table entries for
USER32/KERNEL32 are still empty. That one observation explains a design choice you will see
everywhere: user32 calls are hooked at their **call sites**, not in the import table.

## 2. Getting readable machine code (unpacking)

`PITFALL The Lost Expedition.exe` is wrapped by PECompact 2. On disk the code is compressed; a stub
decompresses it at startup. Disassemblers see only the stub. `tools/unpack/` produces a normal exe:

1. **Emulate, don't run.** `emu_unpack.py` loads the exe into the Unicorn CPU emulator, provides
   fake versions of the few Windows functions the stub calls (`VirtualAlloc`, `GetModuleHandleA`,
   `LoadLibraryA`, `GetProcAddress`), and lets it run. The stub starts with a deliberate access
   violation handled by its own SEH handler (an anti-debugging trick), so the emulator also has to
   implement structured exception dispatch.
2. **Stop at the original entry point.** When execution reaches `0x824B53` (recognisable as MSVC's
   `WinMainCRTStartup`: `push 60h / push 8C7530h / call __SEH_prolog`), memory holds the original
   program.
3. **Rebuild the PE.** `rebuild_pe.py` dumps that memory into a new exe, recreates the section
   table (`.text/.rdata/.data/.rsrc`, deduced from where the import table and the writable data
   start) and repairs the imports. PECompact left the original import directory in place and only
   overwrote the address slots, so the original 168 imports come back by name.

Try it: `python tools/unpack/unpack.py "path/to/PITFALL The Lost Expedition.exe" work`. Open
`work/PITFALL_unpacked.exe` in Ghidra or `r2`.

Lesson: when a packer stands in the way, emulating it is often easier and safer than debugging it.

## 3. Finding your way in 5 MB of code

An exe has no function names. Ways to recover them, from cheapest to most powerful:

* **Strings.** `r2 -c "izz~geb" exe` finds `data\Geb\%s.geb`; `axt <address>` lists the code using
  it. Error messages, file names and format strings label the code around them.
* **Leaked paths.** Asserts and logging embed `__FILE__`: `.\XBox\e_xboxaudiosampleman.cpp` tells
  you the engine (Edge of Reality's), the subsystem and that the PC port reused Xbox code.
* **Imports.** Everything that touches Windows goes through a handful of imports (Direct3D 9,
  DirectSound, DirectInput, Bink). Following their callers maps the platform layer quickly.
* **Type registration.** The engine registers 282 classes at startup with
  `Register(create, construct, destroy, kind, "ClassName", &type)`. Each call names a constructor,
  its object size and its vtable, and the vtable names its virtual methods by slot.
* **A debug build of the same game.** The big one; see `xbox-prototype.md`. An Xbox prototype from
  November 2003 includes an *unoptimised debug* build with 4,342 `__FILE__` references and 1,204
  `Class::Method` strings. The PC game code is also unoptimised MSVC, so the same C++ compiled to
  nearly the same instructions. `tools/xbox/match.py` pairs functions across the two binaries in
  stages: unique shared strings, identical normalised code (addresses masked out), constants and
  struct offsets, a "shape" hash, then repeated passes over the call graph ("if A matches A' and A
  calls B third, A' probably calls B' third") and over link order (the linker keeps each source
  file's functions together and in order). 6,957 PC functions got a match, 3,141 got their
  source file, ~4,000 got names (`symbols/`).

Import the names: Ghidra `tools/ghidra/ImportPtleSymbols.py`, or `r2 -i symbols/ptle_pc_full.r2`.

## 4. Reading unoptimised MSVC code

Unoptimised Visual C++ 7.1 output is verbose but very regular, which makes it easy to read once you
know the patterns:

```
push ebp / mov ebp, esp / sub esp, N      ; every function has a frame
mov [ebp-4], ecx                          ; thiscall: `this` arrives in ecx and is spilled
mov eax, [ebp-4] / mov ecx, [eax+0x3DC]   ; this->field_3DC
call [edx+0x24]                           ; virtual call: vtable slot 9 (0x24 / 4)
```

* `__thiscall`: `this` in `ecx`, arguments on the stack, the callee pops them (`ret 8`).
* `__cdecl`: caller pops (`add esp, 8` after the call). `__stdcall`: callee pops (Windows APIs).
* Floats go through the x87 stack (`fld`, `fstp`); a `float` return value is left in `st(0)`.
* Struct fields are `[reg + offset]`. Collect the offsets one function uses on the same pointer and
  you have a struct layout (see the Harry field table in `engine-notes.md`).

`r2ghidra`'s `pdg` (or Ghidra's decompiler) turns a function into C-like pseudocode; it is a
reading aid, not compilable code. Example used for the audio work:
`r2 -c "s 0x6cf530; af; pdg" work/PITFALL_unpacked.exe` shows the WAV loader reading the
`RIFF`, `fmt `, `data` and `smpl` chunks.

## 5. The hooking toolbox

All in `src/core/patch.h/.cpp`. Every helper first checks the bytes it expects (`MatchesHex`), so a
patch against the wrong build does nothing and logs why.

| Technique | What it patches | Used for |
|---|---|---|
| `Write` | raw bytes (after `VirtualProtect`) | fixing the music path (audio.cpp), constants |
| `RedirectCall` | the target of one `E8 rel32` call | run our function at one call site only (settings load, cheat reset) |
| `RedirectIndirectCall` | `FF 15 [IAT]` -> `E8 rel32; 90` | Windows API calls whose import slot is still empty at load time |
| `Jmp` / `ReplaceFunction` | `E9 rel32` at a function's entry | replace a whole function (decompiled reimplementations) |
| `Detour` | entry + a trampoline holding the moved instructions | run code *before/after* an original that we still call |
| `VtableSwap` | one slot of a COM object's vtable | Direct3D 9 and DirectSound methods |
| table swap | function pointers in the game's own tables | Harry's state callbacks (`0x8EAB38 + id*0x30 + 0x10`), render command handlers |

Notes from practice:

* **Call-site redirection** is the most surgical: only that caller changes. It also works when the
  callee is shared by code we must not affect.
* **Detours** must copy whole instructions (no relative jumps/calls in the copied bytes, because
  they would point to the wrong place from the trampoline). That's why `Detour` takes the expected
  prologue as hex: it doubles as the check and as the length.
* **Vtable swaps** affect every object of that class, because objects share their class's vtable.
  Hooks chain: `VtableSwap` returns the previous pointer, the new hook calls it. Order matters when
  a hook looks at its caller: `hud.cpp` recognises the 2D layer by `__builtin_return_address(0)`,
  which only works if hud's hook is the one the game calls directly. So `ssao.cpp`, which hooks the
  same method, is installed *before* `hud.cpp` (`graphics.cpp`, `CreateDevice_Hook`).
* **Data-table hooks** (state tables, render command tables) are the cleanest of all: one pointer,
  no code patching, and you can call the original pointer.

## 6. Decompiling a function and swapping it in

`src/core/reimpl.h`: a function rewritten in C++ registers itself with

```cpp
PTLE_REIMPL(addr::EGameCamera_InitDefaults, EGameCamera_InitDefaults, "55 8B EC 51 89 4D FC ...");
```

At startup the original prologue is verified and replaced by a jump to the C++ version, so the game
(even virtual calls) runs the new code. This is the incremental model of re3/reccmp-style decomps:
the game keeps working while more of it moves into source. `src/game/camera.cpp` is an example:
`EGameCamera::InitDefaults` is reimplemented with the aspect ratio fixed for widescreen.

To call conventions right from C++ on a 32-bit MinGW build: `__thiscall` methods are written as
`__fastcall` functions with a dummy `edx` parameter (`void __fastcall F(T* self, void* edx, ...)`),
because fastcall puts the first argument in `ecx` as thiscall does.

## 7. Finding variables at runtime

Static reading tells you what the code *can* do; finding Harry's speed or the camera's yaw is
faster at runtime:

* **Read the game's memory from outside.** On Linux, a Wine process is a normal process, and
  `/proc/<pid>/mem` exposes its address space to a same-user process. `mem.py` in the test
  scripts reads/writes values: `python mem.py ptr 0x<harryptr> 0x344 f` prints Harry's speed.
  (Unbuffered I/O matters: Python's buffered file object reads ahead and returns stale bytes.)
* **Diff memory around an action.** Snapshot a struct, do one thing (jump, turn the camera),
  snapshot again; fields that changed in the expected way are candidates. Repeat with different
  actions to separate e.g. velocity from position. This is how the Harry fields in
  `engine-notes.md` were found (`+0x330/+0x334` velocity, `+0x344` speed, `+0x3DC` state).
* **Let the DLL log.** `LOG(...)` writes to `ptlefix.log`; per-frame values can be logged when a
  request file exists (see below), so a test only logs when asked.
* **Confirm by writing.** Freeze or change the value and watch the game react.

On Windows the equivalent tools are Cheat Engine (scanning + "find out what writes to this
address") and x32dbg.

## 8. Testing on Linux: Wine, Xvfb, scripted input, frame dumps

Development happened on a Linux machine with no screen or GPU:

* **Xvfb** provides a virtual X display (`DISPLAY=:99`); Wine runs the game on it, rendering with
  OpenGL in software (llvmpipe). `Renderer=1` (DXVK, Direct3D 9 on Vulkan) runs on lavapipe, the
  software Vulkan driver, which tests the DXVK path too.
* **xdotool** sends keys and mouse motion to the game window. Shell scripts chain them with
  `sleep`s: `toplay.sh` starts the game, passes the menus, loads the save and stops in the jungle.
* **Frame dumps.** Screenshots of a Wine window under Xvfb are unreliable, so the DLL saves the back
  buffer itself: touching `dump.req` next to the exe makes the next `Present` write
  `ptlefix_frame_NNNNN.bmp` (`GetRenderTargetData` into a system-memory surface). `trace.req` does
  the same for a full log of one frame's Direct3D calls (section 9).
* **Live tuning.** Debug-only ini keys are re-read once a second (`ChestTest`, `AOTest`), so A/B
  screenshots need no restart.
* **A/B images.** Python + Pillow crops the same region from two dumps side by side; for 3D effects
  a debug view (e.g. AO alone) shows what an effect does in isolation.

## 9. Direct3D 9: tracing a frame and adding features

**Getting in.** `Direct3DCreate9` is called through a tiny import thunk (`jmp [IAT]`) at
`0x70F022`; ptlefix overwrites the thunk with a jump to its own function, which calls the real one
(or DXVK's), then swaps `IDirect3D9::CreateDevice` in the vtable. When the device is created every
module gets a chance to hook device methods (`graphics.cpp`).

**Tracing** (`d3dtrace.cpp`): hooks on the draw calls, state changes, shader constants, render
targets and clears log one frame. Reading such a trace is how the renderer was understood:

```
Clear flags 3                                   <- colour + depth
cmd4 ... SetVSConstantF c24 (near 50)           <- sky window
cmd4 ... SetVSConstantF c24 (c26 = -1.003 -1.003)  <- world window: near 1, far 300
   ... ~7,500 lines of world drawing ...
Clear flags 2                                   <- depth only: HUD 3D window (hearts, icons)
DrawIndexedPrimitiveUP fvf 144                  <- 2D layer (text, menus)
Present
```

Things learned that way: everything goes straight into the back buffer (no render targets), the
projection matrix is uploaded to vertex shader constants c24..c27, characters are skinned in the
vertex shader with matrices in c44..c55, the 2D layer is pre-transformed quads.

Feature recipes built on that:

* **Widescreen** (`widescreen.cpp`, `camera.cpp`): the camera aspect was a literal 4/3; using the
  real aspect with a fixed vertical FOV gives Hor+.
* **4:3 HUD** (`hud.cpp`): 2D quads are recognised by the return address of the draw call (three
  known render functions) and squeezed into the centre.
* **MSAA, anisotropic filtering, refresh rate, borderless window**: change the
  `D3DPRESENT_PARAMETERS` at `CreateDevice`/`Reset`, force sampler states in `SetSamplerState`.
* **Texture packs** (`textures.cpp`): each texture is named by a CRC32 of its top mip level, taken
  when the game unlocks it after filling it. Replacements are swapped in at `SetTexture`, so the
  game's own objects never change.
* **DXVK / Vulkan**: load `dxvk\d3d9.dll` and call its `Direct3DCreate9` instead of the system one.

## 10. Ambient occlusion and FXAA, step by step

`src/qol/ssao.cpp`, shaders in `src/qol/ssao_shaders.h`. Ambient occlusion darkens places that
light has trouble reaching: corners, contact points, under leaves. Screen-space AO estimates it
from the depth buffer alone.

1. **Get a readable depth buffer.** Direct3D 9 cannot sample the normal depth buffer. Every GPU
   since ~2008 (and Wine and DXVK) supports a vendor format called `INTZ`: a depth-stencil
   *texture*. ptlefix creates one the size of the back buffer and makes it the depth buffer
   (`SetDepthStencilSurface`); the game never notices.

   **With MSAA** that trick fails: a multisampled back buffer needs a multisampled depth buffer,
   INTZ cannot be multisampled, and D3D9 has no way to resolve depth into a texture. So ptlefix
   keeps the game's own multisampled depth buffer and builds a *copy* of the depth: every draw
   call that goes into the back buffer with depth test and depth write on is issued a second
   time, right after, into the single-sample INTZ texture with colour writes off
   (`D3DRS_COLORWRITEENABLE = 0`). That needs a single-sample colour target of the same size
   bound alongside it (D3D9 requires one; nothing is written to it), and the viewport has to be
   set again after each `SetRenderTarget`, which resets it. Depth clears are mirrored the same
   way. Transparent draws (depth write off) are skipped: they don't belong in the depth copy
   anyway. The cost is one cheap depth-only draw per opaque draw call. AO is then computed per
   pixel and multiplied into the multisampled image; MSAA still smooths the edges.
2. **Know the camera.** To turn a depth value `d` into a distance you need the projection. The game
   uploads it to c24..c27, so a `SetVertexShaderConstantF` hook copies it. For this right-handed
   projection `z_clip = A*z + B`, `w = -z`, so `distance = B / (d + A)`, and a pixel's view-space
   position is `(ndc.x / projX, ndc.y / projY, 1) * distance`.
3. **Pick the moment.** AO must be applied after the world and before the HUD. The trace shows the
   HUD window starts with `Clear(ZBUFFER)`; the first such clear (or the first 2D quad, or Present)
   after a perspective projection triggers the pass. The viewport captured with the projection
   handles letterboxed cutscenes.
4. **Compute occlusion at half resolution.** For each pixel: rebuild the position from depth;
   estimate the surface normal from neighbouring depths (taking the smaller of the left/right and
   up/down differences avoids smearing across silhouettes); take 12 samples on a golden-angle spiral
   within a radius; each sample adds `max(0, cos(angle to normal) - bias)`, fading with distance.
   The spiral is rotated per pixel by a 4x4 Bayer pattern, turning banding into fine noise.
5. **Blur and apply.** A 4x4 blur removes exactly that noise pattern. It is depth-aware (neighbours
   at a different depth don't bleed across edges) and plane-aware (on a surface seen at a grazing
   angle the depth changes quickly, so neighbours are compared to the depth predicted by the slope,
   or the noise survives as vertical streaks). The result is multiplied into the back buffer with
   blending (`SRCBLEND=ZERO, DESTBLEND=SRCCOLOR`), faded out with distance where fog takes over.
6. **Leave no trace.** A state block recorded once with every state the passes touch is captured
   before and applied after, which restores everything (including the vertex stream, without going
   through anyone's `SetStreamSource` hook). Render target and depth buffer are restored by hand.
7. **FXAA** reads a copy of the back buffer (`StretchRect` into a texture), finds edges from luma
   contrast and blends along them. Pixels with low local contrast are left alone so textures stay
   sharp.

**Two fixes found by testing (0.12).** (1) The redraw copy costs one extra draw per opaque draw,
which adds up with a 4x draw distance. Drivers that support the "RESZ" trick (AMD, and DXVK and
Wine, which emulate it) can resolve a multisampled depth buffer into an INTZ texture directly:
bind the texture, draw one dummy point, then set `D3DRS_POINTSIZE` to the magic value
`0x7FA05000`. ptlefix checks for the `RESZ` format and uses it when present. (2) Thin
horizontal lines on ground seen at a grazing angle: the 4x4 blur that removes the sample-rotation
pattern only averaged neighbours "at a similar depth", and on such surfaces the rows above and
below are at very different depths, so the pattern survived row by row. The AO pass now also
writes the surface normal (an `A16B16G16R16F` target: visibility, distance, normal.xy) and the
blur asks whether a neighbour lies on the centre pixel's plane in 3D, which does not depend on
the viewing angle. A "distance stripes" debug view (`[Debug] AOTest=1,2`) showed that the depth
itself was precise, which ruled out the first suspect.

**A bug that hid half the scene (0.13).** Without MSAA, ptlefix replaces the game's depth buffer
with the INTZ texture, and a `SetDepthStencilSurface` hook swaps it back in whenever the game
re-binds its own. That hook checked "not in redraw mode" instead of "no MSAA", so when 0.12 added
the RESZ resolve (MSAA, but no redraw) it paired the single-sample INTZ texture with the
multisampled back buffer for the whole frame. Direct3D 9 does not allow that combination;
drivers either drop the draws or depth-test them against garbage. Under Wine, Harry, rocks and
flowers simply disappeared while his projected shadow stayed (the shadow pass binds no depth
buffer at all). A one-frame `[Debug] TraceFrames` log showed it immediately: the render target
said `ms 4`, the depth surface `ms 0`.

**Making it cheaper (0.13).** Three things cost more than they look. (1) With MSAA the
composite multiplies the result into a multisampled back buffer, and the blend touches every
sample of every pixel, occluded or not; the composite now `clip()`s pixels it would not change.
(2) A wide jungle view is mostly far away, past the distance where AO fades out; both passes now
leave such pixels after one depth read (a real `if`: the shaders are compiled ahead of time, so
dynamic branching is fine). (3) The sample count is a setting (6, 8 or 12 samples; one shader
each, made from the same HLSL with a macro), and the per-sample `sin`/`cos` became a rotation of
constant directions. One bug turned up on the way: the pass ran "once per frame, at the first depth
clear", and when the hi-res water renders its reflection into a small texture first, that clear
came from the reflection pass. ptlefix saw the wrong target, gave up for the frame, and AO
silently switched off whenever water was on screen. It now waits for the main view.

**MSAA or FXAA?** MSAA renders several coverage samples per pixel along triangle edges: real
geometric detail, sharp and stable in motion, but it does nothing for the inside of a triangle, so
alpha-tested cut-outs (leaves, grass, fences: most of this jungle) stay jagged. FXAA works on the
finished image, so it smooths every high-contrast edge including cut-outs, but it only guesses,
softens fine texture detail a little and can shimmer in motion. Hence the FXAA setting: Off, Auto
(only when MSAA is off) or Always (on top of MSAA, for the foliage).

**Shipping shaders without a compiler.** Shaders are HLSL, but the DLL contains compiled bytecode
(`ssao_shaders_bin.h`). `tools/shaders/build.sh` compiles them with Microsoft's `d3dcompiler_47.dll`
running under Wine. Wine's own compiler cannot do shader model 3 loops, branches or `sin`/`cos`
yet, which is also why the HLSL is written with macros instead of loops: it keeps the door open.

## 11. Characters: skinning and soft-body jiggle without bones

See `animation.md` for the animation system. The two tricks:

* **Bone springs** (`jiggle.cpp`): after the game computes the skeleton's matrices
  (`EAnimController::ComputeMatrices`), selected bones (hair, backpack flap) get a damped spring
  that lags behind their animated position.
* **Vertex springs where there are no bones** (`chest.cpp`): Nicole's body uses Harry's 76-bone
  skeleton, which has no chest or glute bones. Each mesh strip has its own vertex buffer of
  *bind-pose* positions; the GPU skins them. So ptlefix:
  1. picks spheres in bind space (measured once from a vertex dump, or derived from the skeleton:
     torso height H = neck - pelvis, chest at 0.74 H above the pelvis, glutes 0.15 H below it,
     0.13 H behind, belly 0.30 H above it and 0.22 H in front; each thigh 40% of the way from its
     hip joint to its knee);
  2. gives each sphere centre a spring in world space, carried by an anchor bone (Spine2 for the
     chest, the pelvis for the glutes, the lower spine for the belly, and each thigh its own thigh
     bone, which is why every area keeps a centre and an anchor per side);
  3. turns the spring's lag back into a bind-space offset through the anchor bone's rotation;
  4. keeps a system-memory copy of each affected vertex buffer, adds the weighted offset to the
     vertices inside the sphere (smooth falloff; front half, back half, or for the thighs only that
     leg's side of the body), and swaps the copy in at
     `SetStreamSource`.

  The GPU then skins the displaced vertices as usual. Which character a strip belongs to is found
  by matching the skinning matrices being uploaded (c44..) against each simulated skeleton's
  matrices from the same frame. Characters are recognised by the model hash their skeleton carries,
  so cutscene Nicole and Micay get it too.

### Branding the main menu with the game's own art

"Expanded Edition" on the main-menu book is not a shipped texture: `branding.cpp` watches textures
as the game uploads them (the texture-pack hook, section 9). When the menu font atlas arrives it
keeps a copy and cuts the glyphs out by their empty columns, checking each row has the expected
number of characters. When the book spread arrives it rebuilds it at 4x (bicubic), washes out
some faint scribbles with a blurred copy of the page, and writes the words with those glyphs in
ink; the title logo gets the same in gold with a dark outline (after decoding its DXT1 blocks).
The result goes to the GPU as a replacement texture. Textures are stored bottom-up, so images are
flipped on the way in and out.

### Hi-res water

The PC port's "hi-res water" is a GPU wave simulation (HLSL source left in the exe) plus a
vertex-texture-fetch surface (shader assembly, also as text). With it on, each wave patch's
original update deletes its ripples at once and stops scrolling its texture, so flowing water and
moving ripples (currents, creature effects) vanish. Each patch has a "classic water" switch the
game already uses for quicksand and the well; ptlefix flips it for patches that use those
features. The improved shader is new assembly text: the instruction that pushes the original
string's address (`68 imm32`) is patched to point at ours, and the game assembles it as usual.

The reflection is rendered from a mirrored camera (0x923C40) into a 64x64 render surface
(0x923C28), the same size as a character shadow. The shadow-resolution setting raises 64x64
surfaces, so it raised this one too; telling them apart needs the call stack: `shadows.cpp` reads
the return address two frames up (MSVC functions keep `EBP` frames, so `[ebp]` is the caller's
frame and `[ebp+4]` its return address) and gives the one created from 0x692DDC its own size.

### Cutscene letterbox on widescreen

Cutscenes blend the camera's aspect from 4:3 toward 16:9 and letterbox the view by
`GetAspectRatio() / (16/9)`, i.e. bars sized for a 4:3 monitor. Hor+ (section 6) widens every
projection to the display, so on a 16:9 monitor a cutscene got a quarter of the screen in bars
around a picture that had been widened to the full width: stretched sideways by a third. The bars
must be `display / target` of the height instead; `GetAspectRatio()` has to stay 4/3 (it is also
the camera aspect restored after the cutscene), so the two `fdiv` instructions that compute the
bars (0x46E55F, 0x46E925) now divide by our own constant `target * (4/3) / display`.

### An overlay that survives any device state

ImGui's Direct3D 9 backend sets most of what it draws with, but not everything. What it skips
(colour write mask, sRGB writes, user clip planes, texture-coordinate transforms, instancing
frequencies, extra render targets, a depth buffer of another size or sample count) is whatever the
game left behind, and a strict driver then drops every overlay draw while Vulkan or Wine still
show it. The overlay saves the whole device state in a `D3DSBT_ALL` state block, binds only the
back buffer, sets those states, draws, and applies the block again.

### Render surfaces need a depth buffer that fits them

The game draws its render surfaces (character shadows, the water reflection, a 512x256 target)
with whatever depth buffer is bound, which is the back buffer's. Direct3D 9 only allows that when
the depth buffer is at least as large as the target and has the same sample count. The original
64x64 surfaces and no MSAA always qualified. With 8x MSAA (a multisampled depth buffer, single-
sample surfaces) or a raised surface (1024 on a 960x540 screen) they no longer do, and drivers
drop or mis-test those draws: the water reflection appeared for a moment and vanished. ssao.cpp's
`SetRenderTarget` hook now checks the pair and, when it does not fit, binds a single-sample D24S8
buffer of its own (grown to the largest target seen), then puts the game's back when it returns to
the back buffer. With that, the reflection can be raised (`WaterReflectionSize`, 512 by default).

### Post-processing: bloom, sun shafts, colour grading

`postfx.cpp` runs at the same moment as the ambient occlusion (the world is drawn, the HUD is
not yet), so menus and the HUD are never graded. The chain copies the 3D window out of the back
buffer once, then: optional SMAA (Jimenez et al., MIT; its area/search lookup textures are
embedded) or FXAA; a soft-threshold bright pass at quarter resolution, blurred, then again at an
eighth for a wider glow; sun shafts; and one final full-resolution pass that sharpens (after AMD's
CAS), adds bloom and shafts, grades (exposure, contrast, saturation, white balance, lift / gamma /
gain), vignettes and, in cutscenes, blends toward a blurred copy by depth.

**Which map is this?** The script native `GetCurLevel` (0x6BC7C0) reads `*(0x91F858) + 0x1C`, the
current level object; its `+4` is the level's name (`a03`, `a100`...) and `+0xC` the CRC32 of
that name, which is also its file name in `levels.arc`. Settings live in `[PostFX]` with
`[PostFX.<map>]` overrides, edited live in F1 > Post FX.

**Where is the sun?** Nowhere the code knows about: the painted sun is part of the sky texture,
the `EISun` class has no instance in the jungle maps, and the directional light every model
shader gets (`c5`) points straight down there. So the sun's direction is a per-map setting. The
world pass uploads the projection (c24..c27) and then the view matrix (c36..c39), and both are
captured, so the sun direction can be projected to the screen; "put the sun where the camera
looks" takes the camera's forward vector (minus the view matrix's third row). The shafts mask is
what is bright **and** far (more than ~40 units) near that point, blurred radially toward it twice
(16 taps, then 16 more at a sixteenth of the step: 256 effective samples at quarter resolution).
"Far" rather than "sky": most maps draw their sky as geometry a few dozen units out, and a copy
of the back buffer taken after the sky window turned out not to be the sky seen through the
canopy either. Debug views (`[Debug] PostView` = 1 shafts, 2 bloom, 3 mask, 4 the mask's terms in
r/g/b) were what showed both.

**A depth resolve that does nothing.** With MSAA, AO and the shafts read the depth through the
RESZ resolve. Under Wine it is accepted and leaves the texture empty, which looks exactly like
"there is nothing near anything": no occlusion, no far pixels. The first resolve on each device is
now checked: a 1x1 pass writes the largest depth at nine points, `GetRenderTargetData` reads it
back, and zero switches to the redraw copy (logged).

**Cutscene or not?** The player's follow camera (`EICameraFollow::UpdateStateFollow`, already
hooked for mouse look) stops updating during cutscenes, so "it has not run for 0.4 s" is the test.

### Our options inside the game's book

The book menus are data, not code. QuickData `ui.qdp` (resource 891542DA) has a table per
kind of thing: `UIDDMenuDef` (a page: position, page art, a child list of `{type, row name,
platform}`, text blurbs), `UIDDTextIconDef` (buttons: label, message, the page they open),
`UIDDAdjustableIconDef` (left/right choices: label, list of option strings, default, "changed"
message) and `UIDDSliderIconDef`. Every row is looked up by name through one function,
`FindRow` (0x63A8D0). Items load and save their value in the save-game variable store under a
name built from their row (`"4<row>AdjustableValue"`, `"3<row>SliderValue"`), and the book
(`EPauseMain::Message`, 0x52C590) applies what it knows from the item's message.

So a new page needs no new code in the game: `bookmenu.cpp` detours `FindRow` and answers a few
extra names with copies of existing rows: `PauseOptions` with an `opt.expanded` button added after
VIDEO, that button (a copy of CONTROLS pointing at `PauseOptionsExpanded`), the page (a copy of
the VIDEO page with blank page art and our child list) and its items (copies of the look-inversion
choice and the music slider with our labels, options and positions). Labels are `ELocString`s,
which are just a pointer to UTF-16 text, so ours are string literals. Each item's "changed"
message is replaced with an id the book ignores, so the copies do not invert the look or change
the music. The four variable accessors (0x65FC80 / 0x65FD40 / 0x65FF30 / 0x65FFF0, the value or
default passed by pointer) answer `ee.*` names from ptlefix's settings, apply changes at once and
save the ini. Page flips, the cursor, Back, Undo Changes and Default Values are the game's own.

### The developers' test map

`levels.arc` holds 90 resources named by CRC32; guessing names (letter + number, a few words)
matched 51 of them, and one is `GYM`: a flat grass field with blocks marked in feet, left in by
the developers to test movement. Loading any map is one call: the script native `LoadLevel` only
files a request on the game object (`RequestLevel` 0x5ED5D0: +0xA0 = pending, +0xA4 = the level's
hash, +0xA8 = flag) that the game's update turns into its normal loading screen. In the front end
there is no game yet, so the book's PLAY TEST MAP sends the book's own NEW GAME message (0x7E)
and swaps the first map it loads: a new game calls `World::LoadLevel` (0x5EBA90) with A02's hash
(0x99885996, at 0x5EB9E5), and ptlefix's detour replaces it once.

### An object editor, phase 1

A level keeps its instances in a hash map at level+0x59C (buckets at +8, their count at +0xC;
a node is `+8 next, +0xC key, +0x10 instance`). The key is the CRC32 of the upper-cased instance
name, the same hash scripts use with `FindInstance` (0x626A20); the names themselves are not kept
anywhere, but the exporter named objects `<Class><nn>` (GamePlatform03, Ladder01), so the editor
recovers most names by hashing guesses. The class comes from the vtable: every virtual in the
symbol table carries its vtable address, and `tools/re/gen_vtables.py` turns those into a sorted
vtable-to-class table.

Three virtuals are enough to edit a level live. Slot 0x88 is `GetPosition(vec3*)` on every
instance: the translation row of the matrix for objects that move, the centre of the bounding box
for static ones. Characters (the RTTI-style `IsA` at 0x6F3930 with EICharacter's type 0x910D30)
have `SetPosition(vec3*, 0, 1.0f)` at slot 0x180, the call the script native
`ResetCharacterPosition` makes; platforms (EIGamePlatform, type 0x90F5D0) have
`MoveTo(vec3*, seconds, unused)` at 0x11C, the one behind `PlatformMoveTo`, which snaps at 0
seconds. Static objects (area boxes, ladders, plants, triggers) have no setter: their collision
is part of the level file, which is phase 2. World labels project positions with the view and
projection matrices the post-processing pass captures anyway. Enemies and NPCs are not
EICharacters to `IsA` but beasts (type 0x90D36C); their slot 0x180 is an animation routine, so
the editor moves them by writing their matrix (+0x330, translation row at +0x360) instead.

### Replacing game data without touching it: the resource overlay

Every resource is found through `index.ind` (per section: hash, offset, size in that section's
`.arc`). The loader reads the whole index into one buffer and keeps using it in place, and every
read goes through one of two file classes: an asynchronous one (overlapped, unbuffered) and a
synchronous one. ptlefix extends each archive virtually: replaced or new resources live past the
end of the real file, the index the game reads (served from memory) points there, and reads that
reach past the real end are answered from memory, the overlapped ones completed on the spot. After
start-up a resource can still be swapped by rewriting its entry in the game's own index buffer, so
reloading a map reads the new bytes. Loose files in `Game\mods\res\<Section>\` are picked up this
way, and other features generate resources at start-up from the player's own archives.

A level is loaded from its **dataset** (`Datasets`, same hash as the level): one blob with every
resource the level needs, section by section (`name, count, {hash, size, extraLen, data, extra}`),
the level file itself last. The level file ends with the game instances, grouped by class:
`class name, u16 version, u32 count, u32 size, records, 0x900DBEEF`; each record starts with the
instance's name hash, and characters follow it with their name. That is enough to:

- **save edits** (phase 2): move a record's position, cut a record, append a copy under a new name;
- **move characters between levels**: a record plus the resources it needs, found by following
  references (any u32 equal to a resource hash of the source dataset, any string whose CRC32 is
  one) through the model, skeleton, animations, textures, sounds and QuickData tables. The test map's
  cast is built this way at every start (`testscene.cpp`). Two traps: records that name other
  instances of their level (a penguin's nest, a bush ninja's bushes) crash when copied alone, and a
  QuickData table that exists in both levels must be the same file;
- **make new maps** (phase 3): the gym's world (ground, sky, lights) with its instances cleared,
  in a copy of the gym's dataset under a new name (`u01`..`u08`, reserved in the index at start-up).

Placed `EIGamePlatform` blocks render but don't collide (scaled or not); solid custom geometry
needs the model/collision formats, the next step.

## 12. Gameplay: the state machine and bunny hopping

Harry is a state machine: a table at `0x8EAB38` (0x30 bytes per state) holds, per state, the logic,
animation, exit and next-state callbacks (`harry_states.txt`). Swapping one callback pointer runs
our code for that state only, before or after the original.

`bhop.cpp` adds momentum movement by hooking the walk/run, jump, double-jump, air and ball-roll
states:

* **Speed retention**: on landing, keep the horizontal velocity above run speed if the next jump
  comes within a short window.
* **Air strafing**: the Source-engine rule. Acceleration is only applied along the wish direction
  up to a small cap, so turning smoothly while holding sideways adds speed.
* **Input buffering**: a jump press slightly before landing still counts; a late press just after
  a double jump is turned into a hop instead of being eaten.
* **Combos**: a hop right after a double jump, or out of a roll, gets an extra boost; the roll keeps
  the speed it was entered with, so roll, hop, roll chains carry momentum.

## 13. Data files, the script VM and the mod overlay

* **Archives** (`tools/arc/`): `index.ind` lists resources (CRC32 of the upper-cased name, archive,
  offset, size); the `.arc` files hold them.
* **Scripts** (`tools/script/ptlescript.py`): level logic is bytecode for a small stack VM (opcode
  in the low 4 bits of each 32-bit word). The native functions it can call are registered in 11
  tables; `funcs` lists all of them with typed signatures read from the exe. The disassembler
  writes labels instead of offsets, so the assembler can relocate code, and all 2,342 scripts
  round-trip byte-exactly (that round trip is the test that the format is fully understood).
* **Datasets** embed copies of their level's scripts, so a script mod must patch both.
* **Mod overlay** (`mods.cpp`): every place the game opens a data file goes through `CreateFileA`;
  redirecting those 9 call sites lets `Game\mods\data\X` replace `Game\data\X` without touching the
  original files.

## 14. Small puzzles: recovering the cheat codes

The console cheats are stored as CRC32 hashes of button letters (u d l r for the d-pad, t x s c for
the face buttons). Brute force over 8 letters for up to 10 presses is 8^10 = 10^9 strings per hash.
**Meet in the middle** makes it instant: CRC32 can be run backwards one byte at a time, so compute
the CRC state after every possible first half (8^5 = 32,768), run every second half backwards from
the target hash, and look for states that meet. The same trick works for any short code hashed with
a CRC.

## 15. Audio and texture formats, and restoring them

What the data is (measured with `ffprobe` and a spectrum, `tools/restore/`):

| Content | Files | Format | Limitation |
|---|---|---|---|
| music | `data/Dee/*.dee` (159 MB) | Bink audio (DCT), 44 kHz stereo, ~250 kb/s | nothing above ~16 kHz, codec smearing |
| voices | `data/Geb/*.geb` (141 MB) | plain WAV, 16-bit PCM, **16 kHz mono** | nothing above 8 kHz: muffled |
| sound effects | `samples.arc` (`.smp`) | Xbox ADPCM (4-bit, format tag 0x69), 16 kHz mono | 8 kHz bandwidth, quantisation hiss |
| movies | `data/Smo/*.smo` | Bink video 640x480, 44.1 kHz audio | low resolution |
| textures | `textures.arc` | DXT1/DXT3/DXT5, mostly 128-256 px | block artefacts, low resolution |

The voice loader (`0x6CF530`) is a generic RIFF reader: it takes the `fmt ` chunk as the
DirectSound buffer format. So a 48 kHz `.geb` plays correctly, and restored voices can simply be
dropped into `Game\mods\data\Geb\`.

Restoration means *inventing plausible missing detail*, which is what generative models are good
at, so the pipeline is: extract to standard files, run a restoration model of your choice, put the
results back where the game (or ptlefix) can load them. See `tools/restore/README.md`.

* **Textures**: dump with `[Textures] Dump=1`, upscale with an image model (Real-ESRGAN and
  similar; OpenModelDB lists models trained on game textures and on DXT artefacts), save as PNG in
  `textures\replace\`. Two details matter: tiling textures are padded with wrapped copies of
  themselves before upscaling (otherwise the model sees a border and the tiles get seams), and
  alpha is upscaled separately (models are trained on RGB). ptlefix compresses PNGs to DXT when
  loading and frees them with the original texture, so large packs fit in the 32-bit process.
* **Voices and effects**: speech/audio super-resolution models restore the missing high band
  (8 kHz -> 24 kHz). Results are written as 48 kHz PCM WAV.
* **Music**: the Bink files can be decoded with ffmpeg; restored tracks need re-encoding to Bink
  at a high bitrate (RAD Video Tools, free) to go back in.

## 16. Tools used, and how to learn more

| Tool | Used for |
|---|---|
| radare2 + r2ghidra | disassembly, string/xref search, quick decompilation, scripted analysis |
| Ghidra | browsing with names imported (`tools/ghidra/`) |
| Python: pefile, unicorn, numpy, Pillow | unpacking, matching, data tools, image comparisons |
| MinGW-w64 (i686) + CMake | building the 32-bit DLL and the launcher on Linux |
| Wine, Xvfb, xdotool, DXVK + lavapipe | running and driving the game headless |
| ffmpeg | identifying and decoding Bink audio |
| Microsoft d3dcompiler_47 (via Wine) | compiling HLSL to bytecode |

**Reading the whole game as C.** `tools/re/export_decomp.py` decompiles every function whose
original source file is known (from the Xbox debug prototype's link order) with r2ghidra, with all
recovered names applied, into `decomp/<file>.c`: `decomp/harrymove.c` holds Harry's movement code,
`decomp/beast.c` the animals, and so on; `--all` adds the rest in link order under
`decomp/_unsorted/`. It is pseudo-C for reading and finding things, not source that compiles. The
step after that is a *matching* decompilation: rewriting a function in C++ until MSVC 7.1 produces
the same bytes, then replacing it in the game (`PTLE_REIMPL`, section 6) so it can be changed freely.

Building radare2 and r2ghidra (Linux): `git clone https://github.com/radareorg/radare2 &&
radare2/sys/install.sh`, then `git clone https://github.com/radareorg/r2ghidra && cd r2ghidra &&
./preconfigure && ./configure && make && make install`.

Suggested path if you want to learn this: start with a small game and Cheat Engine (finding values,
"what writes to this address"); learn x86 calling conventions and how MSVC lays out classes and
vtables; write one proxy DLL that patches one byte; then one call-site hook; then hook a D3D9
`Present` and draw something. Everything in this project is those steps repeated with care.
