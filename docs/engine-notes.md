# Engine notes

Addresses are VAs in the (un)packed exe; names are in `src/game/addresses.h` / `symbols/`.

## Startup (`GameMain` 0x60D430)

1. `CreateMutexA` single-instance check.
2. **`Settings_Load(regPath)`** (0x6E99E0) -- see below.
3. Create window `"PITFALL CLASS"` / `"PitFall - The Lost Expedition"` at `width x height`.
4. **Kiosk mode**: 17x `RegisterHotKey` (Tab/Esc with Alt, Ctrl+Esc, Win keys, apps key, Alt keys),
   `SetWindowPos(HWND_TOPMOST)`, `EnableWindow(Shell_TrayWnd, FALSE)` (disables the taskbar),
   `InstallKeyboardHook` (0x60D290): loads `Kbhook.dll`, `SetWindowsHookExA(WH_KEYBOARD_LL, MyKeyboardProc)`.
   The hook eats Alt+Tab, Ctrl/Alt+Esc, both Win keys and **VK_LMENU/VK_RMENU system-wide**.
   If Kbhook is missing it falls back to `SetSystemKeysDisabled` (0x60D370, Win9x SPI tricks).
5. A registry key obfuscated with `~byte` is checked for value `"Gebe__tooWasHere"` (not investigated yet).
6. `Input_Init` (0x6E9F10) -> **`Settings_Load` again** (zeroes + reloads the struct), `DirectInput8Create`.
7. Graphics init -> main loop.

## Window procedure (0x60CF30) -- quits on focus loss

- `WM_ACTIVATE` with `WA_INACTIVE` -> `PostMessage(hwnd, WM_CLOSE)`, and `WM_CLOSE` sets the quit
  flags + `PostQuitMessage`. **Losing focus exits the game.** The kiosk lockdown hid this; once
  Alt+Tab works it has to be suppressed (ptlefix does, in its WndProc subclass).
- `WM_SYSKEYDOWN..WM_SYSCHAR` and `WM_SYSCOMMAND` are swallowed, so Alt+F4 never becomes WM_CLOSE.
- `WM_ACTIVATEAPP`, `WM_NCACTIVATE`, `WM_CHAR` also return 0.

## Settings (`GameSettings` at 0x940D90)

`Settings_Load` reads `config.cfg` from the working directory if it exists (tokens: `fsaa`,
`qualityshadows`, `res=<0..4>`, `dist=<0..100>`, `fog`, `pa=`, `ke=`, `gp=`, `k<n>=<vk>`), otherwise
`Settings_LoadFromRegistry` reads `HKCU\Software\Aspyr Media\PITFALL The Lost Expedition\Settings`
(values `dist`, `options` bitmask, `resolution`, `pad0`, `pad1`, `k%i_%i`), which is what Start.exe writes.

`resolution` is only an **index into two 5-entry tables** (`0x8B0C5C` widths / `0x8B0C48` heights:
640x480 ... 1600x1200). The game never enumerates arbitrary modes.

`options` bits (from Start.exe's dialog, IDs mapped in its save routine 0x4041DA):

| bit | global | launcher checkbox | shown |
|---|---|---|---|
| 0 | 0x940D92 | Enable fog | hidden |
| 1 | 0x940D91 | Detailed Shadows | yes |
| 2 | 0x940D94 | Particles | hidden |
| 3 | 0x940D95 | High quality models | hidden |
| 4 | 0x940D93 | Enable hi-res water | yes |
| 5 | 0x940D90 | full screen anti-aliasing | yes |
| 8 | 0x940D96 | Enable distance clipping (+ Near..Far slider -> `distance`) | hidden |

`distance` (1..100) -> `0x940DA4 = (int)(distance*5 + 95)` units.
Start.exe writes through MFC `WriteProfileInt` (HKCU\Software\Aspyr Media\<app>\Settings) and
checks for the Play Disk. The retail game exe checks for CD 2 too (`FindCD("PTLE CD2")` 0x6E8410,
see binary.md); the no-CD exe ptlefix targets has that removed.

## Input

- `Keyboard_Poll` (0x6E8A80): prev (0x940C90) = cur (0x940EC0); `GetDeviceState(256)`.
- `IsKeyDown(dik)` (0x6E87D0): `keyState[dik] != 0`; DIK 1 (Esc) is edge-triggered.
- Per-player block at `0x940FC0 + p*0xB0`: 20 keyboard slots (DIK codes) then the pad map.
  Launcher defaults (Start.exe 0x424608): W S A D, Up Down Left Right, KP2 KP8 KP4 KP6 KP1 KP3
  KP7 KP9, Esc, Space, KP5, -.
- `PCController_Update` (0x663B80, called from 0x665296/0x6653A5): `Pad_GetState`, `Keyboard_Poll`,
  `PCController_GetButtons` (0x664320) -> mask at `+0x58`; left stick `+0x5C/+0x60` (digital +-1 from
  keys), right stick `+0x64/+0x68`; copies at `+0x6C..+0x7C`.
- Button bits: 0x40 jump, 0x10 crouch, 0x80 strike, 0x20 run, 0x01 look, 0x02 sneak, 0x04/0x08 look
  left/right, 0x200 toggle item, 0x800 pause, 0x100 / 0x400 unlabelled. Item keys set 0x100000..
  (right stick) or, with Toggle Item held, 0x1000.. (item select). **Enter is hard-wired to 0x40 and
  Space to 0x400** (`push 1Ch` @0x664B6C, `push 39h` @0x664C85).
- Input action names (`SKIP_CINEMATIC`, `DISMISS_DIALOG`, ...) are hashed at startup (0x848Cxx);
  their mapping to buttons lives in data.

## Audio

`DirectSoundCreate8` (DSOUND ordinal 11, thunk 0x797C56) from the sound manager (0x6782C7); Bink
gets the same device via `BinkOpenDirectSound`. The sound code is the Xbox engine's
(`xbox\e_xboxsamplestream.cpp` 0x6792A0.., `xbox\e_xboxaudiosampleman.cpp` 0x67A800..) on top of
DirectSound.

| data | format |
|---|---|
| `data/Dee/<hash>.dee` music | Bink, audio only (4x4 dummy video), `binkaudio_dct` 44 kHz stereo, ~250 kb/s |
| `data/Geb/<name>.geb` voices | RIFF WAV, PCM 16-bit, 16 kHz mono |
| `samples.arc` `.smp` effects | u32 data size, u32 ?, WAVEFORMATEX tag 0x69 (Xbox ADPCM, 36-byte blocks, 64 samples), 16 kHz mono; data = last `size` bytes |
| `data/Smo/*.smo` movies | Bink video 640x480, 44.1 kHz audio |

Voices: `0x6CFD70` formats `data\Geb\%s.geb`; `0x6CF830` opens it through the RIFF reader `0x6CF530`
(chunks `RIFF`, `fmt `, `data`, `smpl`), copies the 18-byte `fmt ` chunk (`0x6CF670`) as the
buffer's WAVEFORMATEX and loads the whole `data` chunk (`0x6CFA50`), so any PCM rate works.

## Renderer

- `EGraphics_InitResolutions` (0x6679A0): `Direct3DCreate9(31)`, `GetAdapterModeCount/EnumAdapterModes(X8R8G8B8)`,
  builds mode 0 from the settings width/height, 60 Hz (50 Hz on PAL flag `0x873AB8`).
- `ERenderer_CreateDevice` (0x697DE0): `D3DPRESENT_PARAMETERS` at `this+0xED4` --
  X8R8G8B8, 2 back buffers, DISCARD, fullscreen, D24S8 + DISCARD_DEPTHSTENCIL, refresh 0, interval DEFAULT.
  `fsaa` -> `MultiSampleType = 2`. Flags `HWVP|MULTITHREADED` (0x44), fallback `SWVP|MULTITHREADED` (0x24),
  then walks the resolution table downwards, then 640x480. Also creates a 512x512 D24S8 depth surface
  (shadow/RT pass).
- Renderer object: global `0x920DF0`, vtable `0x8AC0C0` (54 slots). Slot 31 `GetAspectRatio` returns the
  constant **4/3** at `0x87D928`.
- A gameplay frame (trace, jungle): `Clear(TARGET|ZBUFFER)`; sky window (projection c24..c27 with
  near 50, Z writes off); world window (near 1, far 300; c26 = (0, 0, -1.003, -1.003)); ~7,500
  lines of world draws, all into the back buffer, no render-target switches; `Clear(ZBUFFER)` and
  the HUD's 3D window (hearts, item icons, own projection); the 2D layer (DIPUP, FVF 0x144);
  Present. ssao.cpp runs between the world and that depth clear.

## Cameras and projection

- `ECamera` (vtable `0x8A61F8`), params block at `+0x220`: `+0x38 fovDeg, +0x3C aspect, +0x40 near,
  +0x44 far, +0x48 farScale`. Ctor default aspect **4/3** (imm at 0x634719).
- `ECamera::SetPerspective` (slot 9, 0x634AA0) -> `D3DXMatrixPerspectiveFovRH(fov*pi/180, aspect, near, far*scale)`
  (0x710E9C, static D3DX). **FOV is vertical**, so aspect = width/height gives Hor+.
- `EGameCamera` (vtable `0x8A6DE0`) embeds an `ECamera` at `+0x10`; `InitDefaults` (0x646C30) sets
  fov 50, aspect **4/3**, near 1, far 300; `ApplyPerspective` (0x647280) calls
  `camera.SetPerspective(fov + fovOffset, aspect + aspectOffset, near, far)`.
- Cutscenes: `ECinematicCam_BlendAspect` (0x46E7B0) lerps the camera aspect toward **16/9** (`0x8738A4`);
  `ECinematicCam_Letterbox` (0x46E4D0) draws bars sized from `GetAspectRatio()/(16/9)`.
  So cutscenes were authored 16:9 and letterboxed on 4:3.
- A UI "3D window" class also defaults to 4/3 (imm at 0x7F566D).

## Leftovers worth a look

- `d:\tweak.txt`: see "Tweak variables" below.
- `DEBUG_SCREEN_SHOT`, `c:\sstile_%d_%d.tga` (tiled hi-res screenshot), `FB_texture%d.bmp`.
- Input actions include `EMULATOR_*` (the Atari 2600 emulator for the unlockable Pitfall!/Pitfall II),
  `ENABLE_CHEAT`, `SKIP_ALL_INTRO_SCREENS`.
- Autosplitter anchors (LiveSplit ASL for this exe): zone hash `0x917088`, isLoading `0x923735`,
  item flags `0x8EEBA4.. stride 0x1C`, player `[0x9170A0]` (+0x638 health). (The ASL lists them
  module-relative, e.g. `0x517088`.)

## Threads and the message pump

- Main thread (`GameLoop` 0x68EBC0, called from WinMain 0x60E015) owns the window. After start-up it
  sets `g_pumpOff` (0x923AB8) and loops `Sleep(50)`; it only calls PeekMessage/DispatchMessage when
  `!g_pumpOff || g_hKbHook` (0x917690), i.e. **only when Kbhook.dll is loaded** (its WH_KEYBOARD_LL
  hook requires a pumping thread). With the hook it also calls SetFocus/SetForegroundWindow every
  iteration (focus stealing). `g_pumpOff` is cleared by the quit paths (EPauseMain 0x52A75D, WndProc
  0x60D19C). Dispatch skips WM_SYSCOMMAND (except SC_CLOSE), WM_SETFOCUS, WM_ACTIVATEAPP and menu
  messages. Without Kbhook the window therefore receives no posted input at all; keyboard and pads
  come through DirectInput / XInput polling. ptlefix NOPs the gate (0x68EC4B) and shortens the
  sleep to 10 ms (0x68F229).
- Render thread (created through `e_thread.cpp` 0x6FD550, entry 0x699CE4) calls
  `IDirect3DDevice9::Present` (0x69A01B), so overlay code in Present runs on a different thread
  than the WndProc.

## Music

`MusicOpen` (0x6A7A10, called by the streamed-music start in e_xboxaudio.cpp at 0x678680) formats
`Data/Dee/%08x.dee` from a track hash and opens it with Bink (0x6D0840). In the no-CD exe the
drive-letter argument was removed incompletely (`push edx` with edx = 0 left in), so every track
became `00000000.dee`; ptlefix removes the stray push and restores the open-failed check (audio.cpp).

## Follow camera (mouse look)

`EICameraFollow::UpdateStateFollow` (0x450E20, thiscall, 1 arg, ret 4) is vtable slot 109 of the
follow-camera family (0x871050, 0x8715F0 EICameraTethered, 0x871840, 0x871FB0, 0x872AE8) and is
called directly from 0x4483BC / 0x46387C. Orbit state (PC; Xbox debug offsets are 0x50 lower):

| offset | field |
|---|---|
| +0x140 / +0x144 / +0x148 | desired yaw / distance / pitch |
| +0x14C / +0x150 / +0x154 | current distance / pitch / yaw (radians; pitch 0 = level, + = above) |
| +0x3B0 / +0x3D0 | pitch max / min (1.414 / 0 in the jungle) |
| +0xB4..+0xBC / +0xCC..+0xD4 | target / camera position |

0x450C30 eases current towards desired every frame (yaw via an angle lerp, 0x650300); that is the
swing back behind Harry. The right stick of the game's controller is *not* the camera: it drives
Harry's hands / item selection.

## Renderer command list

The game thread records render commands; the render thread (Present at 0x69A01B) executes them
through two handler tables: 0x8FFF94 (5 entries: push/set/pop of a state at +0xF18, 0x69B150 =
set the 3D window viewport incl. cinematic letterbox) and 0x900000 + id*4 (filled by a static
initialiser at 0x866600; e.g. id 1 0x69C2A0 and id 9 0x69C760 = screen quads, id 27 0x69E900 =
textured quads / text, id 32 0x69FB40 = meshes). 2D uses pretransformed FVF 0x144 quads
(XYZRHW|DIFFUSE|TEX1) drawn with DrawIndexedPrimitiveUP, positions = normalised 0..1 times the
screen size table at [0x920ED4] + [0x920EDC]*16. The HUD icons and the menu book are meshes drawn
in a later 3D window with their own projection (c24..c27), not 2D.

## Cheats (cheats.cpp)

`0x42D7B0` runs while the `ENABLE_CHEAT` action (index 44) is held. Pad presses become letters
(d-pad `u d l r`, face buttons `t x s c` = triangle/cross/square/circle; masks 0x1000/0x4000/0x8000/
0x2000 and 0x10/0x40/0x80/0x20), up to 10. On release the string's CRC32 (0x6F8E00, table 0x902418,
over the letters) is compared with the codes below, a match sets a byte flag and plays
`successful_cheat` (0x90DA2D/0x90DA30 feedback timer). The flags are cleared once by 0x42D730, called
from the EMainGame constructor (0x5107DB). The PC build has no binding for ENABLE_CHEAT.
Codes recovered by meet-in-the-middle CRC inversion over the 8-letter alphabet:

| flag | code | effect | read at |
|---|---|---|---|
| 0x90DA18 | luducuu | play as Nicole (`nichole_as_harry` 0x7BBEDDE3) | EIHarry::Init 0x4ADB38 (+ 0x4785AF, 0x47A90D, 0x48070E, 0x5EB778) |
| 0x90DA19 | culrudcrud | Native athlete (`NativeAthleteModel` 0x182A7689) | EIHarry::Init |
| 0x90DA1F | tldscttl | 1982 Harry (`harrymodel_original` 0xBF8D2C68) | EIHarry::Init |
| 0x90DA1A | scudducs | Havok world gravity (0,0,0) | level init 0x50A693 |
| 0x90DA1B | txusruls | clears 1C-1E; Havok world +0x50 = 0.5 | level init 0x50A6D0 |
| 0x90DA1C | txussucs | time scale 0x8F1E98 = 0.5 | level start 0x5096FD |
| 0x90DA1D | usucctuu | time scale 1/3 | level start |
| 0x90DA1E | turdssuc | time scale 1.5 | level start |
| 0x90DA20 | cclrcsxuc | Pitfall II unlocked (front-end EMU1) | 0x5E3837 |
| 0x90DA21 | lrlrttt | Pitfall! unlocked (EMU2) | 0x5E3854 |
| 0x90DA22 | lxcsxux | "grenade" (ITEM_TYPE_SMOKEBOMB) mapped in place of the shield | EUIHudInventoryMapping::Init 0x5C96DC, 0x506ED0/0x506F40, 0x58E4A0 |
| 0x90DA23 | lscdsxsc | bottomless canteen | canteen.cpp 0x42CF26 |
| 0x90DA24 | lrcucrl | skip the attack timing check (+0x3D0 vs 0x8EE0FC[+0x1698]) -- "hyper punch" | harrymove.cpp 0x4D607E |

Valid codes with no effect in this build: xxx, xxt, xxs, xxc, uuddlrlr.
The time scale 0x8F1E98 multiplies the frame dt and SFX pitch; EMainGame resets it to 1.0 at 0x518C33,
script command 0x54117C sets it.

## Tweak variables (tuning.cpp)

0x4CB530 (called once from 0x514A3B unless 0x9106BC) registers 70 globals with a tweak-file reader
(0x6857A0 file name `d:\tweak.txt`, 0x685830 `(address, name, type)`, type 1 bool, 2 float, 4 int).
The retail game never reads the file, so the compiled defaults apply; they are identical to the
Xbox prototypes' (`tools/re/tweaks.py` lists them). 0x4CBB70 re-derives the values that are copied:
follow camera +0x264 = `_camDefaultTilt`, +0x148 = `_camDefaultPitch`; renderer +0x5D68 =
`_clipRatio` (only passed to ECamera 0x634C80, an empty function on PC); Harry's gravity
(Harry +0x5B0 and +0x3A0) = 2 * `_jumpHeight` / (0.5 * `_jumpDuration`)^2; torch radius (0x5961E0);
super-run rate (vcall +0x2AC with 1 / `_superRunDepleteTime`).
`_camFollowRad`, `_camDefaultPitch`, `_camDefaultTilt`, `_camLeadLeftRight` are overwritten per level
(0x509FA0 from level data +0x70..+0x7C), by camera volumes (0x469010, +0x230..+0x23C) and by script
(0x53AAD0).

## Textures (textures.cpp)

All textures are created with `CreateTexture` (D3DPOOL_MANAGED, usually 1 level; DXT1/DXT3/ARGB8
mostly) and filled with `LockRect(0)`/`UnlockRect(0)`. Movies (640x480 XRGB8) and one 512x448 XRGB8
texture are refilled every frame. ptlefix hashes level 0 (CRC32 over the rows) on the first upload.

## Load / save UI

ELoadUi / ESaveUi states are small classes with 8-slot vtables (0x895218..). The "load successful"
state (vtable 0x895258): Enter 0x572920 opens a message box (0x573C00 ctor, 0x5738E0 setup; box
+0xB0 = show buttons, +0xB1 = two buttons), Update 0x572A50 switches to state 3 (0x575C50) once the
box is closed (0x573BE0 == 0). The save counterpart shows `_STRING_XBOX_SAVE_SUCCESSFUL` at 0x571D6B.

## Harry movement (bhop.cpp)

EIHarry fields (PC): state `+0x3DC` int16 (previous `+0x3DE`), time in state `+0x3D0`, state length
`+0x3D4`; velocity `+0x330/+0x334` (ground plane; **world Z is up**, X/Y horizontal), speed `+0x344`;
position `+0x870` (render copy `+0x4A0`); facing `+0x850`; stick `+0xB80` forward / `+0xB84` sideways;
camera axes `+0x440` (A) and `+0x44C` (B), wanted velocity = max * (side*A - forward*B) (`+0x8EC`);
gravity `+0x3A0`; air time `+0xB6C`.

State table `0x8EAB38`, 0x30 bytes per state: `+0` id, `+4` name, `+8` anim, `+0x10` logic,
`+0x14` animation update, `+0x18` exit, `+0x1C` next state, `+0x20` camera. SwitchState is vcall
`+0x198(state, 1)` (EIHarry::SwitchState 0x4B1D60). All 146 states: `docs/harry_states.txt`
(8 walkrun 0x4D7610, 9 jumping 0x4D1390, 10 landing, 11 falling, 26 jumpintro, 27 doublejump,
99 ballroll 0x4E16C0 (Havok ball, crouch while running), 57 vineswing, 21 hanging, 83 grab, ...).

- Ground: DoMoveWalkRun 0x4D2260 eases v toward the wanted velocity with `Ease` 0x650240
  (`ease(target, current, rate, eps)`, ~1-exp(-rate*dt)) at rate 4 (8/20 without input), max speed
  `_maxGroundSpeed`, `_maxSuperRunSpeed` when super-running (`+0x704`), `_maxRollSpeed` with `+0xBBC`.
- Jump: 0x4D0FD0 (first frame) sets gravity from `_jumpHeight`/`_jumpDuration`, adds
  `_speedJumpHeightAdd * speed/run` to the height and `_speedJumpHorizontalAdd` along `-facing`
  (both 0 in retail), keeps v.
- Air: 0x4CF440 (jumping, double jump, falling, strike jumps) eases v toward stick * `_maxAirSpeed`
  (`_maxSuperJumpSpeed` for the double jump) at rate 20, integrates, orients, checks landing: back to
  walkrun if the air time is short or speed is high, else `landing` (10).
- Ball roll: initial speed min(speed, `_maxRollSpeed`), Havok drives it; walkrun restarts at v = 0.
- Ground move details: the wanted velocity is `max * stick` with max = `_maxGroundSpeed` 22,
  `_maxSuperRunSpeed` 50 (`+0x704`), `_maxRollSpeed` 27
  (`+0xBBC`), 7 with `+0xBCC` (walk), 9 in state 16, 14 in shield walk (100), times `1 - 0.75*slope`
  (`+0x1274`). The two easing calls are at 0x4D2EF7 (X) / 0x4D2F4D (Y); slippery ground (`+0x16A0`,
  surface 0x5DE8C684) first eases a separate slide velocity `+0x15F4`.
- Air move details: max speed 22 (`_maxAirSpeed`), `_maxSuperJumpSpeed` in 27, **10 in the double
  jump attack (90)**, 100 in knockback (139); rate 20 in 9 and 103, 5 in 90, else 8 (x time in state
  under 1 s). Easing calls 0x4CF6B1 (X) / 0x4CF700 (Y). Callers: 9, 11, 27, 49 (jump attack), 90,
  104 (shield jump loop), 139.
- The jump: jumpintro (26; 103 with the shield, chosen by 0x4CC660) crouches for its length, then
  jumping (9) calls JumpSetup every frame (first frame only does anything) and MoveInAir until its
  length is up, then casts a ray down (0x6291A0): ground -> walkrun/landing, none -> falling (11,
  or 104 with the shield, 0x4CC620). A Jump press while jumping is the double jump (27).
- Landing (10, 0x4D1860): leaves v alone; with stick input goes straight to walkrun (0x4CC640: 8,
  or 100 with the shield), otherwise plays out and goes idle (0x4CC6D0).
- SwitchState(state, 1) runs the new state's logic at once (RunStateLogic 0x4B1D20: sets `+0x1A15`
  while it runs, then `+0x3D9` = 1, the "not the first frame" flag). So a landing found inside
  MoveInAir or jumping's ray runs the landing state's first frame inside the air state's frame.
- Momentum (bhop.cpp) redirects the four easing calls to the Quake 3 / CPMA formulas (PM_Friction,
  PM_Accelerate, PM_AirMove with CPM_PM_Aircontrol; Source's AirAccelerate as an option), in
  1/125 s substeps, for the air states 9/11/27/49/90/104 and the ground states 8/100.

## Engine heap and string reader

- 0x64FDF3: `malloc(0x5C00000)` (92 MB) at start-up, handed to the engine heap 0x917848 (init 0x6167E0 ->
  0x700660: fills it with 0xCC, one free block; headers keep size << 1 | used, so any size works).
  0x6179B0 thiscall(&total, &largest) gives its free space ("TOTAL FREE::%d LARGEST FREE::%d" at
  0x690736). enginemem.cpp makes it [System] EngineHeapMB and logs it at each level load.
- 0x6EB250 EStream >> char* (thiscall(buffer, max), ret 8): reads a byte at a time (stream virtual
  +8) until NUL; a failed read keeps the previous byte, so a stream out of data loops until the
  counter wraps and writes far outside the buffer (seen as a 14 s loading-screen hang, then a crash at
  0x6EB282 from 0x6F187D, operator>>(EString)). Replaced by enginemem.cpp.

## Render thread: screen table, reflection pass

- The viewport of most passes comes from a screen table at `[0x920ED4]` (16-byte entries: width,
  height, ...; current entry `[0x920EDC]`), applied by 0x69B150 (SetViewport via device `+0x74`).
- The render thread's "set target" command (0x69CF40) fills the entry from the target object
  (vcalls `+0x10` / `+0x14` width / height), or, with no target and the water-reflection flag
  `[0x926428]` set, with a hard-coded 0x200 x 0x200 and the 512 x 512 depth surface `+0x58C`
  (`+0x590`: 0x69A2B0 / 0x69A2E0). 0x69D110 (starts the reflection pass, sets `[0x926428]`) and
  0x699D20 (clear) write the same 0x200 sizes: immediates at 0x699E17/1E, 0x69D064/79, 0x69D360/76.
- EIHarry::SwitchState (0x4B1D60) returns at once for the current state (0x4B1E1C);
  CheckStateChanges (0x4B2210) asks for walkrun (0x4CC640) every frame the stick is held (0x4B28D9).

## Skinned characters (chest.cpp)

Render command 0x69FB40 draws one triangle strip per mesh piece, each with its own vertex buffer
(D3DPOOL_DEFAULT; stride 48 rigid: pos, normal, 2 colours, 2 UV; stride 64 blended: pos, weights
(float4), normal, ...). Positions are in **bind-pose model space** (Z up, feet at 0, front = -Y,
Harry/Nicole ~6 units tall). Before each strip the palette command (0x69B56E) uploads up to 4
skinning matrices to VS constants c44..c55 (3 registers each, transposed):
EAnimController +0x04 holds world * inverse-bind, not plain world matrices (so their translations all
sit near the character's feet). Nicole (`nichole_as_harry`) uses Harry's 76-node skeleton, which has
no chest bones; Mama Monkey has `Bone_Breast`.

## Book menu (UI) and levels

- Menus are data in QuickData `ui.qdp` (891542DA): `UIDDMenuDef` (0x48-byte rows: +38 page
  dataset, +3C child list `{int type; char* row; int platform}` with the count at `[-4]`, +44 text
  blurbs), `UIDDTextIconDef` (0x4C: +00/+08 x/y, +0C message, +14/+18 submenu type/row, +20 label
  `ELocString*`, +2C font size), `UIDDAdjustableIconDef` (0x68: +00 value x, +18 options list,
  +1C default, +20 "changed" message, +24/+2C label x/y, +44 label, +48 font size),
  `UIDDSliderIconDef` (0x4C: +18 default, +1C step, +20 message, +24/+2C x/y, +44 label).
  Child types: 1 menu, 2 text, 3 slider, 4 adjust, 5 icon, 7 dialog, 8 button-remap, 11 audio, 12 text pages.
- Rows by name: `FindRow` 0x63A8D0, thiscall(project, table {name, rows, rowNames, count, rowSize}, name).
- Values: save-game variable store, `"4<row>AdjustableValue"` / `"3<row>SliderValue"`;
  Get/Set Int/Float 0x65FC80 / 0x65FD40 / 0x65FF30 / 0x65FFF0 (ECX = *0x920058, value by pointer).
- `EPauseMain::Message` 0x52C590 applies item messages (0x69 sfx volume, 0x6A music, 0x88 HUD,
  0x97 hints, 0x93 look inversion, 0x94 backswing; 0x65 opens a page, 0x14 back, 0x70 undo, 0x7A defaults).
- `ELocString` = `{ wchar_t* }`; labels can point at any UTF-16 text.
- Current level: `*(0x91F858) + 0x1C`; level `+4` = name ("a03"), `+0xC` = CRC32 of the upper-cased name.

## Instances (objedit.cpp)

- Level +0x59C: instance hash map `{?, ?, buckets*, bucketCount, entries}`; node `+8 next, +0xC key, +0x10 instance`.
  Key = CRC32(upper name). gym: 39 instances, a03: 481.
- Instance: `+0 vtable, +4 name hash, +0xC level, +0x3C/+0x48 bounding box min/max`.
- Virtuals: 0x84 GetVelocity(vec*), 0x88 GetPosition(vec3* out) ret 4, 0x8C GetTransform(matrix*).
  EIHarry position = matrix at +0x4F0 (translation +0x520); EIScorps matrix +0x330; static
  instances answer the bounding-box centre (0x409320). World is Z-up.
- `IsA` 0x6F3930: thiscall(type) ret 4 on the instance, returns the instance or null.
  Types: EICharacter 0x910D30, EIGamePlatform 0x90F5D0.
- Character slot 0x180: SetPosition(vec3*, int 0, float 1.0) (ResetCharacterPosition 0x53DAA0 also clears *(0x917040));
  the character ends up about 1.4 above the point.
- Platform slot 0x11C: MoveTo(vec3* target, float seconds, unused) ret 0xC; +0x1EC current, +0x258 target, +0x264 start.
  0x48F9A0 / 0x5E2F70: find a platform by name hash.
- g_pHarry 0x917034 is Harry's EIHarry instance (also in the map, name "Harry").
- Beasts (enemies, NPCs): `IsA` type 0x90D36C (not EICharacter). Matrix +0x330 (translation +0x360),
  idle animation hash +0x498 (copied into the state table at setup 0x4144xx, so changing it later
  does nothing), type row via QuickData project +0x54C (`EBeastType`, `EBeastStateInfo`, ...;
  setup 0x412AD0 thiscall(typeName, ...) ret 0x14 crashes at 0x412ECA when the row is missing).
  Slot 0x180 on beasts (0x41D3D0) plays an animation, it is not a setter.
- Animation controller of every character: +0xB4. Channels: tree at controller +0x2C (+8 root;
  node +0 left, +4 right, +0x18 handle, +0x1C channel); channel +0x78 animation resource (+0xC hash).
  SetAnim 0x61CAD0 thiscall(handle, animHash) ret 8 (creates the channel if needed), restart
  0x61D8A0(handle), weight 0x61CEC0(handle, float). Animation resources start with their name
  ("scorpionanimfallingloop"); hash = CRC32(upper name). EResourceManager 0x91EBF8, AddRef 0x620BB0.

## Level data (resmod.cpp, leveldata.cpp, tools/level)

- Index `index.ind` kept in place by the resource loader (0x66A500, loader +0x34); per-archive
  section table pointer from 0x66A7C0 (thiscall(name)). Reads: async file class (ReadFile
  0x6CAE9A / 0x6CAF8A, GetOverlappedResult 0x6CAEF5 / 0x6CB008, FILE_FLAG_OVERLAPPED|NO_BUFFERING,
  opened 0x6CB977) and sync class (handle +0x314; ReadFile 0x70DB13, SetFilePointer 0x70DBEF seek /
  0x70DC94 tell). index.ind and the datasets go through the sync class.
- Dataset: 13-byte header (byte 9 = section count), level name\0, sections `name\0 u32 count
  {u32 hash, u32 size, u32 extraLen, data, extra}`; order Scripts, Samples, Sounds, Textures,
  Shaders, ParticleTypes, Animations, Models, Characters, QuickDatas, Levels. The world model has
  the level's hash (Models/e9809967 for the gym, referenced from the level file).
- Level file: world tree etc., then `u32 total` + groups (`class\0 u16 version u32 count u32 size
  records 0x900DBEEF`) to the end of the file (ERLevel::ReadGameInstances 0x625C20). Records:
  hash first; named classes then `name\0` (CRC32 of it = the hash), some then more strings
  (EIMole: model name), then the position. EIGamePlatform v5: 114 bytes (pos, scale, quaternion,
  flags, model hash at +55). EIPlayerStart v1: 48 bytes. EIResetPlane v0: 16 bytes.
- Characters' resources: Characters entry = CRC32(model name in the record), QuickData = CRC32(qdp
  file name without extension); QuickData tables like BNPCBeast are shared by name across levels.

## Harry's upgrades (heroics)

- Six slots on EIHarry: owned flag / save-variable hash pairs at +0x1904/+0x1908 ... +0x192C/+0x1930
  (HarryHasHeroic 0x4EA610). +0x1904 strikecharge, +0x190C sling aim, +0x1914 crouch/roll button
  moves (+0xBE8), +0x191C **Super Run** (+0xBE4), +0x192C air moves (falling / double jump).
- The heroic button is control action 0x14 (`HEROIC_SHIFT`, Run on PC: LShift in the modern
  preset): ReadInputs sets +0xBE4 when Super Run is owned, +0xBE8 in crouch/roll states.
- Super Run (DoMoveWalkRun 0x4D2380): +0x704 running, gauge +0x1618 (1 = full) drains at +0x700/s,
  speed `_maxSuperRunSpeed` (0x8EE018, ~50), turning slowed to 0.15.

## Found for 0.17

| Address / field | What | Used by |
|---|---|---|
| 0x4B1D20 | EIHarry::RunStateLogic (thiscall, no args): +0x1A15 = 1, calls the state entry at +0x3CC (+0x10), +0x3D9 = 1 | dev.cpp (noclip skips it) |
| Harry +0x3CC | pointer to the current state's table entry (0x8EAB38 + id * 0x30) | |
| Harry +0xB88 / +0xB8C | the *right* stick (Harry's hands; item keys on PC): 0x4B0B4A reads 0x6624C0(axis 1, stick 1) and (0, 1); zeroed while the camera locks control (0x46EF20). +0xB80/+0xB84 are the camera-space left stick | vine climbing, bhop.cpp rope keys |
| 0x4E16C0 ballroll | Jump pressed (+0xBB4) while on the ground: +0x1554 = 1e6 and the Havok ball gets an upward speed (z clamped by 0x8EE19C); the state stays 99 until Crouch is let go | bhop.cpp (native ball hop kept) |
| 0x4DA780 vineswing | switches to 73 vineclimb only when the swing amount +0x18A8 is 0, time > 0.1 s and +0xB88 > 0.2 (vine above, vine +0x1AC > 1) or < -0.2 (below 23); Jump (+0xBB4) after 0.5 s dismounts (state 30) | bhop.cpp VineSwing_Hook |
| 0x634D00 | ECamera::UpdateFrustum (fastcall this): culling frustum from camera state fov +0x38, aspect +0x3C, near +0x40, far +0x44 * farScale +0x48 (state at cam+0x220), rebuilt when +0x5C70 is set | widescreen.cpp Frustum_Hook |
| 0x51AF90 | EMainGame::QueueDialog (main game vtable +0x1C, thiscall(char** name, bool, bool, float seconds)): looks the name up in the DialogStrings table (16-byte rows: +0 ELocString* text, +4 hash, +8 type) and queues the hint box | tutorials.cpp |
| 0x5411D0 | script native QueueDialogHint(name): marks the hint seen in the save variables, then QueueDialog(name, 1, 1, -1) | |
| ui.qdp DialogStrings | 284 rows; texts use `<justify align=center>`, `<br>`, `<prompt cmd=JUMP>` (button icons: JUMP, CROUCH, STRIKE, SNEAK, SWIM, HEROIC_SHIFT, LOOK_AROUND, "prompt left analog stick lr"...), `<img shader=... width=.075 height=.075>` | |
| 0x923C28 | the hi-res water's reflection render surface: +4/+8 size, +0x2C its D3D resource, +0x30 clear colour (sky blue) | Post FX tab viewer |
| Level file head | tagged EStorable records: u32 class-name CRC (EStorable F76B628F, EHavokWorld 428B442A), then fields as u32 tag + value, strings as length byte + text, records ended by 0x12ABCDEF; the gym's physics scene is a Havok "RBCollection01" with a PlanarPrimitive floor, read through Havok's own loader (0x7990xx) | map compiler groundwork |

Device vtable: native Direct3D 9 can give the device another vtable after it is created (seen as
"Present hook replaced" in 0.16's watchdog): every vtable hook is lost at once. `patch::DeviceHook`
remembers each hook and `patch::RehookDevice` re-applies them in order to the new table.

## Found for 0.19

| Address / field | What | Used by |
|---|---|---|
| 0x93BD70 | sound channel table, 48 x 0x18: +0 IDirectSoundBuffer*, +4 IDirectSound3DBuffer*, +8 start tick, +0xC in use, +0x14 sample | soundsafe.cpp |
| 0x6D0350 | channel free (cdecl idx): Release +4, Stop+Release +0 (re-reading the entry after Stop), zero. 0x6CFE70 allocates (reuses a slot, Release without Stop), 0x6D0300 stops | soundsafe.cpp replaces it |
| 0x9216D0 | voice manager: play 0x679450 (thiscall, 2 args), stop 0x6799A0 (1), 0x6797A0 (1), streaming update 0x67A2B0 (0). Used by two threads (ptlefix logs both), no lock: the cutscene crash at 0x6D03DF | soundsafe.cpp locks them |
| 0x678410 | 16 ms timeSetEvent callback of the sound manager: posts a tick message to the queue at 0x923D28 | |
| 0x46ADB0 | camera director update: while a skippable cinematic runs (+0x5E14) asks the controller (+0x62F4) for SKIP_CINEMATIC (action 0x22) with the "pressed" query 0x662EA0 (thiscall, 1 arg; 0x662AA0 = held), then 0x646FB0 skips | cutscenes.cpp |
| 0x4B1D60 | EIHarry::SwitchState (thiscall state, run; ret 8): exit of the old state, +0x3DC/+0x3DE, +0x3CC entry, +0x3D0/+0x3D8/+0x3D9 = 0, runs the logic at once when run | dev.cpp (noclip holds idle) |
| EICharacter vt+0x88 | GetPosition returns the *render* position (+0x4A0), about 4 above the feet (+0x870) that SetPosition (vt+0x180) takes | dev.cpp |
| follow camera +0x64C | the target object (Harry); the orbit target +0xB4 (copy +0xC0) comes from Harry's movement code | mousecam.cpp (noclip) |
| 0x4D7760 swim move | stroke speed +0x8F8: x0.25 on entry, -(speed^2*0.05 + 5)/s, cap 25 (0x87F7D0), Swim +0.25/dt; speed +0x344 eases to it at 3/s (8 when 0); velocity = speed along the facing +0x850 plus the water current | bhop.cpp water momentum |
| 0x46D110 | camera occlusion fade (director +0x62CC on): a ray from the camera to Harry fades what it hits with flag 0x200 / 0x1000 to 0.3 (0x46D980) | |

## Found for 0.20

| Address / field | What | Used by |
|---|---|---|
| native d3d9 device table | Windows 10 d3d9.dll gives the device a per-device copy of its vtable on the heap and refills entries shortly after CreateDevice (seen: 10 of 18 hooks back to d3d9.dll, one hook made later on such a slot chained straight to the runtime). DXVK's table is static in its d3d9.dll and keeps the hooks | patch.cpp RehookDevice (checks every slot's chain, overlay Present + watchdog) |
| 0x430A10 | EICinematic::Start (thiscall, int 0), what StartCinematic (0x53EFA0) calls; EICinematic type 0x90DA34, +0x27C times played | cinema.cpp watcher |
| 0x6CB260 | the movie player's Play (vtable 0x8AF198 slot 0, ret 0xC): picks Data/Smo/001b, 001, 001c, 002, 003, 004 by zone hash (0x3B0C800 x3, 0x3297800, 0xD5F800, 0x800) | |
| 0x93BA78 | CinemaViewerAdd's callback (script native 0:181), never set in retail (a developer cinema viewer) | |
| HUD 3D window | projection set up from 0x5D2DD5 (fov 45, far 10000); per frame c24..c27 projection, c32..c35 view*projection, each piece's world matrix at c44 (hearts at x -280 .. -195, view distance 545). Menu books use fov 35 windows, character shadows fov 40 aspect 1 | hud.cpp corners |
| SKIP_CINEMATIC | Space on PC (the game's own binding): the skip query 0x662EA0 already answers it | |

## Found for 0.22

| What | Notes | Used by |
|---|---|---|
| 0x5084A0 | LevelDescription constructor (thiscall, record): from a QuickData "LevelDescription" record (0xD0 bytes, +4 the level hash); the 0xCC object owns a name handle (+0), a container (+0x1C) and an 0x18-byte list (+0x84), freed by 0x5088E0 | mapedit.cpp (byte copies freed those twice: crash 0x50AD2D) |
| 0x508A60 | level controller destructor: clears the +0x30 table, then deletes every description in the +0xC tree (0x50AC40); called from 0x5EB519 / 0x5EC206 / 0x5EC280 | |
| 0x621120 / 0x63A720 / 0x6180B0 | QuickData lookup (0x91EC48, hash 0x6FD2A39F) / table by name / release, as BuildDescs 0x508AF0 uses them | mapedit.cpp |
| EIGamePlatform | record (114 bytes): hash, pos, scale, quaternion, flags, model hash at +55. Its model collides but the class did not draw a new model (nor the gym's own rising stairs) | runway.cpp (drawn by the mod) |
| HUD skinned rods | the item cross's bamboo is skinned too (bones at x +242 in the HUD's space; the hearts' bars at -10 .. -45) | hud.cpp BoneShift |
| PNG encoder | Windows' WIC PNG encoder has no 32bppBGR (Wine's has): 24bppBGR / 32bppBGRA | screenshot.cpp |

## Found for 0.23

| What | Notes | Used by |
|---|---|---|
| 0x615B32 | the frame limiter's `call [Sleep]` (whole ms, after the frame time at [ebp-4] is compared with 0x8A56A0): with the default 15.6 ms timer every limit lands near 64 fps | framerate.cpp (precise wait) |
| 0x46D110 | camera occlusion check (thiscall(point, bool), ret 8): ray from the camera to Harry (0x6293F0); an object hit with flag 0x200 (or its shape flag 0x1000) is faded: type 0x91EB28 to 0 (+0x20), others to 0.3 (0x46D980). 0x91706C set = no new fades. The fade branch is the `je` at 0x46D57D | camera.cpp CameraFade |
| Rig sizes | Harry's bones span about 7 world units (the jiggle table assumed 1.6) | jiggle.cpp scale |
| Gym cast | crash at 0x657619 after the setup of a penguin (needs its nest), at 0x48349D with an Explorer; WackATuco (its minigame) left out too; level e11b11b7 is in the archives but not in the index | testscene.cpp |

## Found for 0.24

| What | Notes | Used by |
|---|---|---|
| 0x64A320 | ECamera::UpdateLodScale (thiscall, no args): s = tan(fov/2) / tan(25 deg) from the projection (+0x184 = 1/tan(fov/2), 2.1445 = 1/tan 25); +0x210 = s^2, +0x214 = 1/s | widescreen.cpp (FovExtra left out, object distance applied) |
| 0x613190 | an instance's distance^2 to the current camera (0x91EEF4, 0x613640) times the camera's +0x210 | |
| vslot +0x108 | distance fade (distance^2): 0x613410 for instances, 0x41ED70 for every beast (~50 vtables); the fade range comes from vslot +0x10C plus +0xAC and the camera's +0x640; sets alpha factor +0x24, total alpha +0x1C = +0x20 * +0x24 * +0x28; returns true when faded out | |
| Sounds archive | entries: name at +6, and the hashes of the Samples they play (names 1381 of the 2084 samples) | launcher exporter |
| binkw32 tracks | BinkOpenTrack / BinkGetTrackData decode a Bink file's audio without playing it (BinkSetSoundTrack(0) + BINKSNDTRACK) | launcher exporter |

## Found for 0.24.1

| What | Notes | Used by |
|---|---|---|
| 0x923894 | the engine's frame timer (vtable 0x8AC580): Start 0x68E0A0 (stores GetTickCount), ElapsedF 0x68E0C0 / ElapsedD 0x68E100 (seconds since). With GetTickCount's 15.6 ms steps every frame came out as 1, 2... ticks: the real cause of the 64 fps ceiling | framerate.cpp (microsecond QPC timer) |
| 0x66C920 | EIWavePatch::AddRipple(pos2*, vel2*, amp, life): a nonzero velocity is a moving ripple (Harry's wake), the case the hi-res fix used to answer with ForceClassic 0x680AA0 (losing the reflection) | water.cpp (moving ripples as splash trails) |
| Dataset entries | `{u32 hash, u32 size, u32 padLen, zero[padLen], data[size]}`: the padding comes *before* the data and puts Samples and Sounds data on 64-byte boundaries of the dataset (the old notes read it as a trailing "extra"); every embedded sample is byte-identical to its samples.arc entry | leveldata.cpp, tools/level/dataset.py |
| Samples in datasets | 709 of the 2084 samples are copied into 133 datasets: 69 level datasets (480 MB in all) and 64 small ones (cutscenes, global, harrysounds, frontend...: 15 MB). The game plays the dataset copy, so a replacement has to go into those too | resmod.cpp (small ones at index build, a level's from World::LoadLevel 0x5EBA90) |
| .smp | u32 data size, u32 rate, WAVEFORMATEX {0x69, ch, rate, rate/64*36*ch, 36*ch, 4, cbSize 2}, u16 64 (samples per block), u8 0, then the data. Blocks: per channel s16 first sample, u8 step index, u8 0, 63 samples in nibbles (low first), channels' 4-byte words interleaved. Rates in the game: 11025-44100, mono and stereo | launcher import (encoder) |
| data\Geb | plain RIFF WAV, mostly 16 kHz mono 16-bit, also 11025/22050/44100, stereo and 8-bit: the format is read from the file | launcher import |

## Found for 0.25

| What | Notes | Used by |
|---|---|---|
| Sound buffers | every effect, ambience and voice: a mono 16-bit DirectSound buffer, flags CTRLVOLUME, CTRLFREQUENCY, LOCDEFER (no 3D, no pan); Bink's stream 0x180E0 (+CTRLPAN, GETCURRENTPOSITION2). Methods used: CreateSoundBuffer, GetCaps, SetCooperativeLevel; Release, GetCurrentPosition, GetStatus, Lock, Play, SetCurrentPosition, SetVolume, SetPan (Bink), SetFrequency, Stop, Unlock | dsmix.cpp, dsprobe.cpp ([Debug] AudioProbe=1 counts them) |
| 0x922468 | voices, 0x47 bytes each (48): +0x04 sample, +0x12 IDirectSoundBuffer*, +0x1A pitch, +0x1E..+0x3D four Xbox mixbin pairs {bin, volume}: +0x22 left, +0x2A right, +0x32/+0x3A the rear sends (left/right - 6 dB), +0x46 flags (bit 2 loop) | dsmix.cpp |
| voice +0x04 (sample stream) | the decoded sample's header inside the resource that loaded it: stream+0 data size, +4 rate, +8 WAVEFORMATEX (0x69 Xbox ADPCM, 36-byte blocks of 64 frames a channel, or PCM). The dword at stream-8 points at the owning resource object: +0x08 vtable 0x8AF3AC, +0x14 (and +0x24) the sample's resource hash, +0x1C back to the stream. A freed owner shows the 0xDDDDDDDD fill and no vtable. Every effect gets a new buffer sized to the whole decoded sample (one Lock fill, then the volume call, then Play) | dsmix.cpp (hi-res effects), hisound.cpp |
| 0x679F50 | cdecl(voice): SetVolume((left + right) / 2) - the port's mono downmix of the Xbox speaker levels | dsmix.cpp (volume = louder side, pan = right - left) |
| 0x678DC0 | audio device SetVoiceParams(handle, params): flags 8 play, 4 pitch (+0xC), 1 left level (+4, 0x679C00), 2 right level (+8, 0x679D00); levels 0..1 through the dB table 0x8AAA60 | |
| 0x8AA9E8 | audio device vtable (+0x48 Release, +0x4C SetSample, +0x50 Stop, +0x54 GetParams, +0x58 SetParams, +0x64 SetMixBins 0x679000) | |
| Xbox reverb | default_debug.xbe loads d:\dsstdfx.bin (I3DL2) at 0x41465A but never calls IDirectSound_SetI3DL2Listener: no reverb on either platform | |
| 0x3FFB68 (Xbox) | pad reader: Start 0x800, Back 0x100, LT 4, RT 8, White 1, Black 2, A 0x40, Y 0x10, X 0x80, B 0x20, LS click 0x200, RS click 0x400, d-pad 0x1000-0x8000 | bindings, xpad |
| States 89 / 92 | submerge (diving) / sinking: the underwater filter | dsmix.cpp |
| Dataset entries | the padding (Samples, Sounds: to 64 bytes) comes before the data | leveldata.cpp |

## Other versions' assets (0.25.1)

| Version | Music | Sound effects | Textures | Movies |
|---|---|---|---|---|
| PC (2004) | 68 Bink audio tracks, 44 kHz, low-passed at ~15 kHz (257 kb/s) | Xbox ADPCM | 1703 | Bink 1, 640x480 / 512x448 |
| Xbox prototype (Nov 2003) | audiostr.xwb: XACT wave bank v2, 66 tracks, Xbox ADPCM 48 kHz stereo, full range; track names in audiostr.xsb ("jungle explore", "scene 19 mx"...) | byte-identical to the PC's | 1682; 7 larger than the PC's | movies.arc |
| Wii, Pitfall: The Big Adventure (2008, RPFE52) | audiostr.arc: the PC's 68 tracks by hash, same lengths, two mono GameCube DSP-ADPCM streams (right, left) at 48 kHz; the 16-20 kHz content agrees with the Xbox encodes (coherence 0.4-0.6 where the PC has nothing) | DSP-ADPCM at the PC's rates, same quality | 1659; 287 smaller, 5 larger (CMPR etc.) | THP (MJPEG + 32 kHz ADPCM), re-cut and rebranded |

The Wii archives use the same index.ind/arc layout, big-endian; resource headers are byte-swapped
("LFXT" for "TXFL"). Read with nodtool (`cargo install nodtool`) or Dolphin's extraction.

### What else the other versions have (0.25.3)

| Section | Wii vs PC | Used |
|---|---|---|
| Scripts | 7 of 3584 changed. 6 add the Wii's control hints ("wii_Monkey_Controls", "wii_Vine_Controls", scorpion / penguin boss hints, sling reload) and call a native the PC lacks (table 6 index 390; the Wii's table 6 has one function more there, so 6:391.. are the PC's 6:390..). "a50-check to open gate" (D72FC287) fixes the Native Jungle ambush: with the gate closed (global int AE5F816B, set by "a50-closegate"), each native still in "native.waiting to fire loop" gets SetInstanceFlags(n,1,1,1) + SetCurrentStateImmediate("native.a50_ambush_hiding") before the all-five-dead test | the gate script (launcher import, ports.cpp) |
| QuickDatas | byte-swapped; real value changes only in the rumble table (Wii profiles) and endian-specific bitfields; size changes are the Wii's credits, legal and save texts | no |
| Textures | 5 larger: jungle_rt_eldorado_face_01, a_ls_grass_runtime, jungle_jj_bamboo, jungle_jj_planta_trans, s_jm_reflect. Header = the PC's fields byte-swapped ("LFXT"); formats 0x81 CMPR, 0x84 C8 (8x4 tiles, palette at the end after the mips; header byte 6: 5 = RGB5A3, 6 = IA8), 0x88 CMPR colour + CMPR alpha in its green | converted (ports.cpp) |

Xbox prototype: 7 textures at twice the size in the PC's own formats (frozen_piranha,
s_jm_fire poola, b_tp_animal_skins_frost, jungle_jj_planta_trans, kh_headstat_dirty,
a_kh_whiterock01_frosted, tp_facedesingblock_frosted): copied as they are.

Script resources are storable graphs: classes 1AFAC8D1 (the script: name, u32 n + commands, u32 m +
m constant slots, u32), 3D002228 / 56CF054E / 4CED2E3C (4-byte resource / int / float constants),
3131E195 (strings). Converting a Wii script is byte-swapping those (tools/script/wii2pc.py); 3490 of
the 3560 shared scripts then match the PC's byte for byte, the other 70 differ only in table-6 call
numbers.

Xbox prototype movies (movies.arc, XMV: "xobX", WMV2 video with little-endian 32-bit words, audio
Xbox ADPCM or PCM): 4F0C862C the title loop ("Pitfall Harry", 640x448, 30 s; the PC's
Data\Smo\004.smo), 82922BAC the intro reel (62 s; the PC's 003.smo, the same edit ending on the
"Pitfall Harry" logo instead of "PITFALL The Lost Expedition"), BE464F2D and DFC2895E the Edge of Reality and
Activision logos. The PC's movies.arc has the same four hashes, empty (its movies are the Bink files
in Data\Smo). src/launcher/xmv.cpp rewrites one as AVI (see FFmpeg's libavformat/xmv.c for the layout;
each packet's video header is 8 bytes, only its first word used). Textures 12D1A370
"opmtitlescreen" in the PC's data is the same "Pitfall Harry" title with a parrot instead of the
monkey (the PlayStation magazine demo's), unused.

PC texture header (20 bytes after the name): u8 format, u8 bpp, u16 w, u16 h, u8 x4 (P8: 2, 32,
u16 256), u32 flags (0x10 DXT, 0x20 mipmaps, low bits wrap), u16 mip levels, u32 (LOD bias).

## Found for 0.25.2

| What | Notes | Used by |
|---|---|---|
| 0x401D60 | `push ebp; mov ebp,esp; pop ebp; ret`: every empty function folded into one, and the target of all 1960 debug prints / asserts (print(fmt, ...) or assert(cond, fmt, ...), cond pushed as a whole register after setne) | enginelog.cpp |
| assert gating | 1891 of those calls sit behind `mov r,1 / test r,r / je print / jmp skip`: the print block is dead code that falls through to skip; clearing the jmp opens it (all 1891 rejoin cleanly) | enginelog.cpp ([Debug] EngineLog=1) |
| 0x6EB03B | storable graph reader: after each object's Read, a byte that must be 0xB7 ("EStream error reading storable type %s") | runway.cpp, tools/level/model.py, storable.py |
| ESfxManager +0x1648 | "listener placed" flag: set by the camera (0x46A95D, 0x46AEC8), cleared by init (0x47226A) and StopAll (0x475224, also on cutscene ends and level changes); PlaySfx (0x47348C, 0x4737EF) refuses 3D sounds while it is clear | soundsafe.cpp (StopAll keeps it) |
| 0x6C0CD0 | script native Print(resource): script debug prints ("onkey.go", ...) arrive through the same stub | enginelog.cpp |
| 0x513380 | EPitfall::LoadingStateDraw: states 30/31 hit the default branch (nothing drawn for those frames; harmless) | |

## Voice manager lock (0x9231BC)

The voice functions (0x6792A0 allocate, 0x679450 play, 0x6797A0, 0x6798xx, 0x679Axx, 0x679Cxx,
0x679Dxx) take a lock at 0x9231BC: an engine semaphore object (vtable 0x8B0F60, handle at +4,
CreateSemaphore with a count of 1, so not recursive), acquired through vtable +4 with an infinite
wait (0x700270 -> WaitForSingleObjectEx). A call that leaves without releasing it (an exception the
engine catches) hangs the next sound played on any thread. Seen once under Wine (0.29.0 testing, not
reproduced in a 1100-sound soak afterwards); ptlefix now logs first-chance faults in the game's code
as FAULT lines to catch the cause if it comes back.

## Sample fingerprints (hisound)

Most voices lead to their sample through voice +4 (the stream inside the sample resource, vtable
0x8AF3AC, hash at +0x14). Some do not (ambience loops among them: the dword before the stream is not
the resource). The engine fills every effect buffer with an exact copy of the PCM in
Data\Geb\<hash>.geb, so hisound fingerprints those files (rate, channels, length, first 4 KB, 1 KB
from the middle) and recognises the buffer's contents.

## Found for 0.32

| Address / field | What | Used by |
|---|---|---|
| 0x912B2C | the pause book's "HUD" option (EPauseMain message 0x88): 1 = HUD widgets slide away when idle, 0 = always shown; 0x912B2D forces them shown | hud.cpp AutoHide |
| 0x86B71C | 5.0, the idle time before a HUD widget slides out; compared at 0x49CBE8, 0x5C7416, 0x5C743B, 0x5CF414, 0x5D0DFE (`fcomp [0x86B71C]`, shared constant, so the five operands are repointed) | hud.cpp HideDelay |
| 0x5C71D0 | a HUD widget's update: state +0xB4 (0 hidden, 1 sliding in, 2 shown, 3 sliding out), idle timer +0xBC | |
| 0x8EEB94 | item table, 9 x 0x1C: +0 item object, +4 name (sling, torch, pickaxe, tnt, shield, raft, gasmask, canteen, grenade), +8 id hash; 0x506ED0 looks an id up, 0x5076F0 is the item's Add (what HarryAddInventoryItem, native 0x4E9E00 -> 0x506170, does) | dev.cpp `give` |
| Harry +0x93C | inventory: +0..+0xC the four item-cross slots, +0x10 the item in hand, +0x14 the queued one (ToggleQuickItem 0x505C60) | sling.cpp Equipped |
| 0x8EF330.. | script native table: {name, argument types, return type, function} | |
| slingaim (19) 0x4CD940 | stick sideways (+0xB84) turns the heading +0x340 at 2 rad/s (smoothed into +0x33C), forward (+0xB80) raises the aim +0x1308 at 1.5 rad/s within -0.9..1.2 (smoothed into +0x1304); the item key "up" (+0xB88) charges and shoots, Strike (+0xBDC) is the sling punch (141); movement mode +0xB64 = 3 (standing) | sling.cpp |
| Harry +0xBC8 / +0xBDC,+0xBE0 / +0xBE8 | Look pressed / Strike / the heroic button in crouch states (CheckStateChanges 0x4B26EC: Look on the ground with an item whose vfunc +0x34 is 0 goes to slingaim, else lookaround 45) | |
| strikespin (41) | from crouch idle 0x4D21D9: +0xBE8 (crouch + heroic) and room overhead (0x4C0480) | input.cpp SpecialMoves |
| strikerisingkick (47) | from strikecharge (39) 0x4D5D26: Jump (+0xBB4) | input.cpp SpecialMoves |
| strikedown (48) | from falling after a double jump (previous state 27) with Strike and the air heroic (+0x192C) | |

## Found for 0.33

| Address / field | What | Used by |
|---|---|---|
| 0x8F1A90 | the PC controller's action table: 12-byte rows {action, button mask, ?}, an action is held when all its mask bits are; e.g. 5 OK = 0x40, 6 Back = 0x20 / 0x100, 0x24..0x27 TOGGLE_QUICK_ITEM0..3 = 0x1000/0x2000/0x4000/0x8000, 0x28..0x2B grid up/down/left/right = 0x1000/0x4000/0x8000/0x2000 | input.cpp SwapDialogKeys |
| 0x517786.. | EMainGame update: holding TOGGLE_QUICK_ITEMn 0.5 s opens the item swap dialog for slot n (+0x150), unless 0x9106A2 (SetDisallowInvRemapping, save variable 0x34) is set | |
| EUIHudInventoryMapping | vtable 0x89FF50, EMainGame +0x13C; +0xB4 state (2 active), +0x114 grid (prev/next repeaters at +0x10C/+0x134 on actions 0x2B/0x2A), +0x13C selected item, OK = SetQuickItem 0x505D40(slot +0xC8, id) | |
| 0x66C8D0 | EIWavePatch::GetRipple(id): the ripple list at +0x11C, id at ripple +0x38 (ripple 0x44 bytes: +4 life, +8 amp, +0xC/+0x10 start, +0x14/+0x18 position, +0x1C/+0x20 velocity, +0x24 age) | water.cpp stand-ins |
| 0x4E3AC2 | the raft (raftwater 109) makes a ripple and keeps its id (+0x138C), then moves it to Harry and resets its age | |
| 0x4B27BE | heroic dive: Jump on the ground with the heroic button (+0xBE4) or super-running (+0x704), heroic +0x1924 owned -> superjumpout (28) | bhop.cpp HeroicHold |
| Levels | 40 hashes in levels.arc match no level name; by CRC32 of short names: a03b 4A3E4058, s01a 1B11EC74, a202b A85A2793, c01a 4B08BBEB, b01a F3B4DC8E, s58b 5511C46C, m01a ABD7CCD8, a02b 53257119, b52a DE524DA6. World::LoadLevel takes the hash, so they load by it ("#47508760") | levels.cpp kUnused |
| EIPitfallCloth | +0xBC rows, +0xC0 columns, but the particle count (+0xD0) comes from the model's mesh (+0xCC -> +0x34 -> +0x24): divisions are fixed by the asset | |
| Harry +0xB64 | movement mode bits: 1/2/4 = apply the animation's root motion on x/y/z (0x4C31FD; 0x10 scales it by +0xB4C); slingaim sets 3, DoMoveWalkRun 0x13 | sling.cpp (0 while walking) |
| 0x4C66D0 | slingwalk's animate: slingwalkslow / slingwalkfast (walk blend table 0x8EC8D0 entry 6 = 0x8EC844) blended by speed +0x344; works unchanged when called from slingaim | sling.cpp |
| 0x6298C0 | world sphere cast: thiscall(world = Harry +0xC, Harry +0x1940, from*, to*, radius, hit info*) ret 0x14, true on a hit | sling.cpp walls / ground |
| 0x509B60 | the level controller's description lookup (thiscall(hash), tree at +0xC): NULL for a level with no LevelDescription; World::LevelChange (0x5ED1E2), its log (0x5ED0B5) and PreFetchLevel (0x5ED324) read the name (+0) unchecked, 0x5090E0 crashes at 0x50917C ("Level not found in Level Description List") | mapedit.cpp adds u01..u08 and box |
| 0x67CEA0 | the world model is looked up by the level object's name (+4, from the level file's world-tree root, hashed by 0x621B60) in the model table 0x91A9B8; no model of that name: crash at 0x67CEB7 | mapc rename_world, mapedit box description name |
| 0x575804 / 0x6478E8 | a level request through a front-end book that is gone (stale EPauseMain) / right after a load finished: crashes | levels.cpp Tick waits |

## Found for 0.34

| Address / field | What | Used by |
|---|---|---|
| LevelDescription record | the level's hash is at +4 (the key) and again at +8 and +0x20 (the level object +0xC: 0x6273A7 looks the world model up by it, 0x6B3F70); a copy under another key still names the original level's resources | protolevels.cpp (prototype levels replace the PC level instead) |
| Xbox prototype datasets | no Levels section: the game then reads the level file from the Levels archive entry; the datasets otherwise load in the PC game as they are (textures, models, shaders, scripts; Samples are Xbox ADPCM, with their own padding) | protolevels.cpp |
| EIFallingLeaf | prototype-only game class (fallingleaf.h; "ELOLeaf" list); its characters fallingleafA/B (41B6DAD4, D8BF8B6E), models and animations objectanim_leaf_a/b in the prototype's global dataset 18FD4C05. Not in the PC exe, placed in no level | |
| Harry states 125-128 | frozenintro (lifts him ~99 units), frozendroped, frozenland ("deprecated"), frozenexit: work when set (dev `state 125`); no code in the PC exe switches to them | |
| 0x5ED030 / 0x509B60 | World::LevelChange reads the level's description name unchecked: a level without a LevelDescription crashes at 0x5ED1F3 (then 0x50917C) | mapedit.cpp adds u01..u08, box |

## Found for 0.44 (ptfextended, the cut content)

| Address / field | What | Used by |
|---|---|---|
| 0x91EBF8 | the animation table: 0x621120(table, hash, 0, 0) looks an animation up (as SetAnim 0x61CAD0 does; Models 0x91A9B8, QuickData 0x91EC48) | |
| 0x4216B0 / 0x421710 | script SetIdleAnim(instance, animation) / (animation): IsA beast 0x90D36C, then +0x498 = the animation | |
| 0x422BB0 / 0x4189B0 | SetBeastTarget: beast +0x37C = the target (IsA 0x917730), its position into +0x380 (target vfunc +0x88) | |
| vtable 0x88A668 | EIMole (only in s58b and 0 - Lonnie). Stood in his bind pose outside s58b (its script "mole_setup" gave his idle); every channel pointed at "themoleanimthrow" (C562E551) animates him | objedit.cpp ReviveCut |
| a level under a new hash | needs its world model under its own hash too (else a null model at 0x6B3FA3 while loading); its cutscenes look their data up by the level's hash (47508760's da919328 crashed at 0x42F2EC); the start point isn't found (Harry at the origin) | studio/extended.cpp, dev.cpp |
| level +0xC | the loaded level's resource hash (its +4 name is the level file's own: "0-justin" for 47508760 and ptfextended) | levels.cpp LoadedHash |

## Found for 0.45 (building into the game's levels)

| What | Notes | Used by |
|---|---|---|
| world collision | only the world model's one EColOctree is tested: a second collision mesh is read but never hit; an emptied octree drops Harry through a04 | mapcore MergeIntoLevel |
| octree shape | a tree rebuilt over a whole story level by our builder overflows the 16-bit node/leaf numbers or (bigger leaves) makes the game quit after loading a04 (its own fullest leaf: 85 polygons); adding the new polygons to the level's own tree (new records at the end, into every leaf their box touches, new leaves in empty corners) works | MergeIntoLevel |
| 0x6AC4E0 | collision read: vertex ranges {last, first, owner (0; 0x622D80 sets it for EIStaticSubModelShader ranges e..f), group, prim}, a lookup table sized by the last range's last+1; surfaces {last, first, shader} with a table sized by the last surface's last offset | |
| prim layout | new prims take the level's own vertex layout (a04: 0x26, no normals) | MergeIntoLevel |
| shader collision byte | byte 11 after the shader's name: 0x0F rock/ground, 0 see-through (a04 a_jj_treeleaves, b_kg_hangingvines), 1 collision-only for Harry (gp_collision_only_harry), 0x22 plant wall | editor build warning |
| EIGamePlatform v5 | 114 bytes: hash, pos +4, scale +16, quaternion +28, flags +44, model hash +55 | |

## Found for 0.47 (campaigns, level exits)

| What | Notes | Used by |
|---|---|---|
| level names | a built level's name must not be a game level's: "c01" is the Scorpion Temple, and a pack's c01 was loaded over it (crash 0x469025); campaign maps are camp01..camp16 (checked against the 90 levels.arc hashes) | studio/campaign.cpp, qol/mapedit.cpp |
| exits | Harry's feet are at harry+0x870; an exit fires only once Harry has been outside every exit since the load (no ping-pong at the arrival point), with a 3 s cooldown; the arrival point is resolved from the target's exits file and set with dev::GoToAfterLoad | qol/exits.cpp |
| 0 - evan's world model | an object (a storable graph: a skeleton) between the bounds and the vertex ranges (u32 at bounds+64 not 0); the vertex ranges are found after it by the collision's start (1, 1, 0xF76B628F) and a count of entries that number the vertices from 0 with no gaps (a shorter count matches by chance); its skinned prims have no vertex range | mapcore ReadLayout |
| game objects | a record of another level, imported (LevelDoc::Import, with its resource closure) at a point entity, renamed BuildObjNN so a rebuild replaces it; the gym's scorpion attacks in a built map | studio/mapbuild.cpp |
